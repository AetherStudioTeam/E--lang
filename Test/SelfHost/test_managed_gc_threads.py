"""Real pthreads retain Kairote values while another thread collects the heap."""
import shutil
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


HOST = r'''
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

enum { WORKERS = 4, STRIDE = 4, ROUNDS = 16 };
static _Atomic int64_t control[1 + WORKERS * STRIDE];
typedef int64_t (*worker_fn)(int64_t, int32_t);
typedef int64_t (*collect_fn)(void);
typedef void (*enable_fn)(int32_t);
static worker_fn worker;
struct job { int32_t ordinal; int64_t result; };

static void *run_worker(void *argument) {
    struct job *job = argument;
    job->result = worker((int64_t)(uintptr_t)control, job->ordinal);
    return NULL;
}
static int64_t milliseconds(void) {
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (int64_t)value.tv_sec * 1000 + value.tv_nsec / 1000000;
}
int main(int argc, char **argv) {
    if (argc != 2) return 90;
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 91; }
    worker = (worker_fn)dlsym(library, "Worker");
    collect_fn collect = (collect_fn)dlsym(library, "Collect");
    collect_fn collections = (collect_fn)dlsym(library, "Collections");
    collect_fn finalizers = (collect_fn)dlsym(library, "Finalizers");
    collect_fn live_objects = (collect_fn)dlsym(library, "LiveObjects");
    collect_fn errors = (collect_fn)dlsym(library, "Errors");
    collect_fn failures = (collect_fn)dlsym(library, "Failures");
    enable_fn enable = (enable_fn)dlsym(library, "Enable");
    if (!worker || !collect || !collections || !finalizers || !live_objects || !errors || !failures || !enable) return 92;
    enable(0);
    int64_t baseline = live_objects();
    pthread_t threads[WORKERS]; struct job jobs[WORKERS];
    for (int index = 0; index < WORKERS; ++index) {
        jobs[index] = (struct job){ index, -1 };
        if (pthread_create(&threads[index], NULL, run_worker, &jobs[index])) return 93;
    }
    int64_t deadline = milliseconds() + 10000;
    for (;;) {
        int ready = 0;
        for (int index = 0; index < WORKERS; ++index)
            ready += atomic_load_explicit(&control[1 + index * STRIDE], memory_order_acquire) != 0;
        if (ready == WORKERS) break;
        if (milliseconds() >= deadline) return 94;
        struct timespec delay = {0, 1000000}; nanosleep(&delay, NULL);
    }
    enable(1);
    int64_t before = collections();
    for (int round = 0; round < ROUNDS; ++round) {
        for (int index = 0; index < WORKERS; ++index)
            atomic_store_explicit(&control[3 + index * STRIDE], round + 1, memory_order_release);
        collect();
        deadline = milliseconds() + 10000;
        for (;;) {
            int completed = 0;
            for (int index = 0; index < WORKERS; ++index)
                completed += atomic_load_explicit(&control[4 + index * STRIDE], memory_order_acquire) == round + 1;
            if (completed == WORKERS) break;
            if (milliseconds() >= deadline) return 98;
            struct timespec delay = {0, 1000000}; nanosleep(&delay, NULL);
        }
    }
    atomic_store_explicit(&control[0], 1, memory_order_release);
    for (int index = 0; index < WORKERS; ++index) {
        pthread_join(threads[index], NULL);
        if (jobs[index].result != 0) {
            fprintf(stderr, "worker %d returned %lld\n", index, (long long)jobs[index].result); return 95;
        }
        if (atomic_load(&control[2 + index * STRIDE]) < 2) return 96;
    }
    collect(); collect(); collect();
    if (collections() < before + ROUNDS || finalizers() != WORKERS * ROUNDS * 16 || live_objects() != baseline || errors() != 0 || failures() != 0) {
        fprintf(stderr, "collections=%lld finalizers=%lld live=%lld baseline=%lld errors=%lld snapshots=%lld\n",
                (long long)collections(), (long long)finalizers(), (long long)live_objects(), (long long)baseline,
                (long long)errors(), (long long)failures());
        return 97;
    }
    return 0;
}
'''


ATOMIC = r'''
#include <stdatomic.h>
#include <stdint.h>
int64_t AtomicCas(int64_t address, int64_t expected, int64_t desired) {
    atomic_compare_exchange_strong_explicit((_Atomic int64_t *)(uintptr_t)address,
                                           &expected, desired,
                                           memory_order_seq_cst, memory_order_seq_cst);
    return expected;
}
'''


PROGRAM = r'''using System.GC;
extern "C" int64 AtomicCas(int64 address,int64 expected,int64 desired);
class Node{public Node next;public int32 value;}
struct Failure{public uint128 wide;public int32 marks[2];public Node node;public byte[] bytes;}
static int64 finalized;
void Finalize(int64 pointer){unsafe(using krt.mem;){
int64 address=(int64)&finalized;while(true){int64 previous=finalized;
if(AtomicCas(address,previous,previous+1)==previous){return;}}}}
void Garbage(){Node first=new Node();Node second=new Node();first.next=second;second.next=first;
byte[] bytes=new byte[64];bytes[3]=42;__krt_register_finalizer((int64)bytes,Finalize);}
Failure MakeFailure(int32 ordinal){Failure value=default(Failure);
value.wide=((uint128)1<<100)+(uint128)ordinal;value.marks[1]=42;
value.node=new Node();value.node.value=ordinal+77;value.bytes=new byte[32];value.bytes[5]=42;return value;}
int64 MakeInterior(){byte[] bytes=new byte[48];bytes[17]=42;return (int64)bytes+17;}
fn()->int32 MakeCaptured(int32 ordinal){Node owned=new Node();owned.value=ordinal+100;
byte[] bytes=new byte[32];bytes[17]=42;return function(){return owned.value+bytes[17];};}
extern "C" void Enable(int32 enabled){GC.Enable(enabled!=0);}
extern "C" int64 Collect(){return GC.Collect();}
extern "C" int64 Collections(){return GC.CollectionCount();}
extern "C" int64 Finalizers(){return finalized;}
extern "C" int64 LiveObjects(){return GC.LiveObjects();}
extern "C" int64 Errors(){return GC.FinalizerErrors();}
extern "C" int64 Failures(){return GC.SnapshotFailures();}
extern "C" int64 Worker(int64 control,int32 ordinal){
Node live=new Node();live.value=ordinal+100;live.next=new Node();live.next.value=42;
byte[] bytes=new byte[128];bytes[17]=42;
fn()->int32 captured=MakeCaptured(ordinal);
unsafe(using krt.mem;){byte* interior=(byte*)MakeInterior();
try{throw MakeFailure(ordinal);}catch(Failure packet){
int64 offset=1+(int64)ordinal*4;AtomicCas(control+offset*8,0,1);
int64 iterations=0;int64 completed_phase=0;
while(AtomicCas(control,0,0)==0){
if(live.value!=ordinal+100||live.next.value!=42||bytes[17]!=42||interior[0]!=42||captured()!=ordinal+142||
packet.wide!=((uint128)1<<100)+(uint128)ordinal||packet.marks[1]!=42||packet.node.value!=ordinal+77||packet.bytes[5]!=42){return ordinal+1;}
iterations++;((int64*)control)[offset+1]=iterations;
// Every collection phase requests a bounded allocation batch, so later
// rounds also overlap active workers instead of exhausting production early.
int64 phase=AtomicCas(control+(offset+2)*8,0,0);
if(phase>completed_phase){for(int32 batch=0;batch<16;batch++){Garbage();}
AtomicCas(control+(offset+3)*8,completed_phase,phase);completed_phase=phase;}}
}}
delete captured;delete bytes;delete live.next;delete live;return 0;}
'''


class ManagedGcThreadTests(NativeCompilerFixture):
    def test_native_threads_keep_graphs_interiors_closures_and_exception_packets_live(self):
        cc = shutil.which("cc")
        if cc is None:
            self.skipTest("C compiler is required for the pthread host fixture")
        host_source = self.work / "host.c"
        host_source.write_text(HOST)
        host = self.work / "host"
        result = self.run_process([cc, "-std=c11", "-O2", "-pthread", str(host_source), "-ldl", "-o", str(host)],
                                  capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        atomic_source = self.work / "atomic.c"
        atomic_source.write_text(ATOMIC)
        atomic_object = self.work / "atomic.o"
        result = self.run_process([cc, "-std=c11", "-O2", "-fPIC", "-c", str(atomic_source), "-o", str(atomic_object)],
                                  capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for level in (0, 2, 3):
            with self.subTest(optimization=level):
                source = self.work / f"threads-{level}.krt"
                source.write_text(PROGRAM)
                library = self.work / f"threads-{level}.so"
                self.command(source, atomic_object, f"-O{level}", "--shared", "-o", library)
                result = self.run_process([str(host), str(library)], cwd=self.work, env=self.env,
                                          metadata={"target": "native", "optimization": level},
                                          capture_output=True, text=True, timeout=45)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
