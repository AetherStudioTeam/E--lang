"""Repeated native thread lifetimes must retain live values and bounded metadata."""
import shutil
import sys
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture
from Test.SelfHost.test_managed_gc_threads import ATOMIC

HOST = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { WORKERS=4, BATCHES=128, WARMUP=16 };
static _Atomic int64_t control[1+WORKERS];
typedef int64_t (*worker_fn)(int64_t,int32_t);
typedef int64_t (*stat_fn)(void);
typedef void (*void_fn)(void);
static worker_fn worker;
static void_fn leave_error;
struct job { int32_t ordinal; int64_t result; };
static void *run_worker(void *argument) {
    struct job *job=argument;
    job->result=worker((int64_t)(uintptr_t)control,job->ordinal);
    if(job->result==0)leave_error();
    return NULL;
}
static int64_t milliseconds(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static long virtual_bytes(void) {
    FILE *file=fopen("/proc/self/maps","r");if(!file)return -1;
    char line[1024];unsigned long first,last;long bytes=0;
    while(fgets(line,sizeof line,file))if(sscanf(line,"%lx-%lx",&first,&last)==2)bytes+=(long)(last-first);
    fclose(file);return bytes;
}
static int entries(const char *path) {
    DIR *dir=opendir(path);if(!dir)return -1;int count=0;struct dirent *entry;
    while((entry=readdir(dir)))if(entry->d_name[0]!='.')count++;
    closedir(dir);return count;
}
int main(int argc,char **argv) {
    if(argc!=2)return 90;
    void *library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);if(!library){fprintf(stderr,"%s\n",dlerror());return 91;}
    worker=(worker_fn)dlsym(library,"Worker");leave_error=(void_fn)dlsym(library,"LeaveError");
    void_fn setup=(void_fn)dlsym(library,"Setup");
    stat_fn collect=(stat_fn)dlsym(library,"Collect"),collections=(stat_fn)dlsym(library,"Collections");
    stat_fn live=(stat_fn)dlsym(library,"LiveObjects"),errors=(stat_fn)dlsym(library,"Errors"),finalizers=(stat_fn)dlsym(library,"Finalizers");
    if(!worker||!leave_error||!setup||!collect||!collections||!live||!errors||!finalizers)return 92;
    setup();long baseline_bytes=0;int baseline_fds=0;int64_t baseline_objects=0;
    int64_t before=collections();pthread_attr_t attr;pthread_attr_init(&attr);pthread_attr_setstacksize(&attr,262144);
    for(int batch=0;batch<BATCHES;batch++) {
        atomic_store(&control[0],0);for(int index=0;index<WORKERS;index++)atomic_store(&control[index+1],0);
        pthread_t threads[WORKERS];struct job jobs[WORKERS];
        for(int index=0;index<WORKERS;index++) {
            jobs[index]=(struct job){index,-1};
            if(pthread_create(&threads[index],&attr,run_worker,&jobs[index]))return 93;
        }
        int64_t deadline=milliseconds()+10000;
        for(;;) {
            int ready=0;for(int index=0;index<WORKERS;index++)ready+=atomic_load(&control[index+1])!=0;
            if(ready==WORKERS)break;if(milliseconds()>=deadline)return 94;
            struct timespec delay={0,100000};nanosleep(&delay,NULL);
        }
        collect();atomic_store(&control[0],1);
        // This collection races thread exit. A failed snapshot must leave
        // every worker runnable and permit the next stable collection.
        collect();
        for(int index=0;index<WORKERS;index++) {
            pthread_join(threads[index],NULL);
            if(jobs[index].result!=0){fprintf(stderr,"batch=%d worker=%d result=%lld\n",batch,index,(long long)jobs[index].result);return 95;}
        }
        collect();collect();
        if(batch==WARMUP-1){baseline_bytes=virtual_bytes();baseline_fds=entries("/proc/self/fd");baseline_objects=live();}
        if(batch==WARMUP-1||batch%16==15) {
            printf("batch=%d threads_created=%d mapped=%ld fds=%d threads=%d objects=%lld collections=%lld errors=%lld finalizers=%lld\n",
                batch+1,(batch+1)*WORKERS,virtual_bytes(),entries("/proc/self/fd"),entries("/proc/self/task"),
                (long long)live(),(long long)collections(),(long long)errors(),(long long)finalizers());fflush(stdout);
        }
    }
    pthread_attr_destroy(&attr);
    long growth=virtual_bytes()-baseline_bytes;int fds=entries("/proc/self/fd");
    if(growth>262144||fds>baseline_fds+4||entries("/proc/self/task")!=1||live()!=baseline_objects||errors()!=0||finalizers()!=BATCHES*WORKERS||collections()<before+BATCHES) {
        fprintf(stderr,"unbounded lifecycle: mapped_growth=%ld fds=%d baseline_fds=%d objects=%lld baseline_objects=%lld collections=%lld\n",
            growth,fds,baseline_fds,(long long)live(),(long long)baseline_objects,(long long)collections());return 96;
    }
    return 0;
}
'''

PROGRAM = r'''using System.GC;
using System.Runtime.InteropServices;
extern "C" int64 AtomicCas(int64 address,int64 expected,int64 desired);
class Node{public int32 value;public byte[] bytes;}
struct Failure{public uint128 wide;public byte[] bytes;}
static Node anchor;
static int64 finalized;
void Finalize(int64 pointer){unsafe(using krt.mem;){int64 address=(int64)&finalized;while(true){int64 previous=finalized;if(AtomicCas(address,previous,previous+1)==previous){return;}}}}
extern "C" void Setup(){anchor=new Node();anchor.value=42;}
extern "C" int64 Collect(){if(anchor.value!=42){return -1;}return GC.Collect();}
extern "C" int64 Collections(){return GC.CollectionCount();}
extern "C" int64 LiveObjects(){return GC.LiveObjects();}
extern "C" int64 Errors(){return GC.FinalizerErrors();}
extern "C" int64 Finalizers(){return finalized;}
extern "C" void LeaveError(){Failure failure=default(Failure);failure.wide=(uint128)1<<100;failure.bytes=new byte[64];failure.bytes[17]=42;__krt_register_finalizer((int64)failure.bytes,Finalize);throw failure;}
extern "C" int64 Worker(int64 control,int32 ordinal){
if(NativeInterop.GetExportError()!=0){return -1;}
Node live=new Node();live.value=ordinal+42;live.bytes=new byte[64];live.bytes[17]=42;
AtomicCas(control+((int64)ordinal+1)*8,0,1);
while(AtomicCas(control,0,0)==0){if(live.value!=ordinal+42||live.bytes[17]!=42){return ordinal+1;}}
delete live.bytes;delete live;return 0;}
'''


RECOVERY_HOST = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
static _Atomic int64_t control[3];
typedef int64_t (*worker_fn)(int64_t,int32_t);typedef int64_t (*stat_fn)(void);
static worker_fn worker;struct job{int32_t ordinal;int64_t result;};
static void *run_worker(void *argument){struct job *job=argument;
if(job->ordinal==0){sigset_t signals;sigemptyset(&signals);for(int number=SIGRTMIN;number<=SIGRTMAX;number++)sigaddset(&signals,number);
if(pthread_sigmask(SIG_BLOCK,&signals,NULL))return (void*)1;}
job->result=worker((int64_t)(uintptr_t)control,job->ordinal);return NULL;}
static int64_t milliseconds(void){struct timespec time;clock_gettime(CLOCK_MONOTONIC,&time);return (int64_t)time.tv_sec*1000+time.tv_nsec/1000000;}
int main(int argc,char **argv){if(argc!=2)return 90;
void *library=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);if(!library)return 91;
worker=(worker_fn)dlsym(library,"Worker");void(*setup)(void)=(void(*)(void))dlsym(library,"Setup");
stat_fn collect=(stat_fn)dlsym(library,"Collect"),collections=(stat_fn)dlsym(library,"Collections"),failures=(stat_fn)dlsym(library,"Failures");
if(!worker||!setup||!collect||!collections||!failures)return 92;setup();
pthread_t threads[2];struct job jobs[2];
for(int index=0;index<2;index++){jobs[index]=(struct job){index,-1};if(pthread_create(&threads[index],NULL,run_worker,&jobs[index]))return 93;}
int64_t deadline=milliseconds()+10000;
while(atomic_load(&control[1])==0||atomic_load(&control[2])==0){if(milliseconds()>=deadline)return 94;struct timespec delay={0,100000};nanosleep(&delay,NULL);}
int64_t before=collections(),failed_before=failures();int64_t started=milliseconds();
if(collect()!=0||collections()!=before||failures()!=failed_before+1)return 95;
atomic_store(&control[0],1);
for(int index=0;index<2;index++){void *result=NULL;pthread_join(threads[index],&result);if(result||jobs[index].result)return 96;}
collect();collect();if(collections()<before+2||failures()!=failed_before+1)return 97;
printf("cancelled_snapshot_recovered elapsed_ms=%lld collections=%lld snapshot_failures=%lld\n",
(long long)(milliseconds()-started),(long long)collections(),(long long)failures());return 0;}
'''



class ManagedGcChurnTests(NativeCompilerFixture):
    def test_native_thread_churn_has_bounded_metadata_and_recovers_exit_races(self):
        cc=shutil.which("cc")
        if cc is None:self.skipTest("C compiler is required for the pthread host fixture")
        if not sys.platform.startswith("linux"):self.skipTest("Linux /proc and SIGRTMIN/SIGRTMAX are required for the pthread host fixture")
        host_source=self.work/"host.c";host_source.write_text(HOST)
        host=self.work/"host"
        result=self.run_process([cc,"-std=c11","-O2","-pthread",str(host_source),"-ldl","-o",str(host)],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        atomic_source=self.work/"atomic.c";atomic_source.write_text(ATOMIC)
        atomic_object=self.work/"atomic.o"
        result=self.run_process([cc,"-std=c11","-O2","-fPIC","-c",str(atomic_source),"-o",str(atomic_object)],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        for level in (0,2,3):
            with self.subTest(optimization=level):
                source=self.work/f"churn-{level}.krt";source.write_text(PROGRAM)
                library=self.work/f"churn-{level}.so"
                self.command(source,atomic_object,f"-O{level}","--shared","-o",library)
                result=self.run_process([str(host),str(library)],cwd=self.work,env=self.env,
                    metadata={"target":"native","optimization":level},capture_output=True,text=True,timeout=180)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def test_blocked_signal_snapshot_resumes_other_threads_and_allows_later_collection(self):
        cc=shutil.which("cc")
        if cc is None:self.skipTest("C compiler is required for the pthread host fixture")
        if not sys.platform.startswith("linux"):self.skipTest("Linux /proc and SIGRTMIN/SIGRTMAX are required for the pthread host fixture")
        host_source=self.work/"recovery.c";host_source.write_text(RECOVERY_HOST)
        host=self.work/"recovery"
        result=self.run_process([cc,"-std=c11","-O2","-pthread",str(host_source),"-ldl","-o",str(host)],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        atomic_source=self.work/"atomic.c";atomic_source.write_text(ATOMIC)
        atomic_object=self.work/"atomic.o"
        result=self.run_process([cc,"-std=c11","-O2","-fPIC","-c",str(atomic_source),"-o",str(atomic_object)],capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        for level in (0,2,3):
            with self.subTest(optimization=level):
                source=self.work/f"recovery-{level}.krt"
                source.write_text(PROGRAM+'\nextern "C" int64 Failures(){return GC.SnapshotFailures();}\n')
                library=self.work/f"recovery-{level}.so"
                self.command(source,atomic_object,f"-O{level}","--shared","-o",library)
                result=self.run_process([str(host),str(library)],cwd=self.work,env=self.env,
                    metadata={"target":"native","optimization":level},capture_output=True,text=True,timeout=15)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)
