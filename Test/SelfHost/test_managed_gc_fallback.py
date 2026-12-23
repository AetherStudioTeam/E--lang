"""Single-thread snapshot fallback when process_vm_readv is unavailable."""
import shutil
import sys
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


HOST = r'''
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <time.h>

static _Atomic int worker_stop;
static _Atomic int worker_ready;

static void *run_worker(void *argument) {
    (void)argument;
    atomic_store(&worker_ready, 1);
    while (!atomic_load(&worker_stop)) {
        struct timespec delay = {0, 2000000};
        nanosleep(&delay, NULL);
    }
    return NULL;
}

static int block_process_vm_readv(void) {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;
    struct sock_filter filter[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (uint32_t)offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_process_vm_readv, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA)),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog program = {
        .len = (unsigned short)(sizeof filter / sizeof filter[0]),
        .filter = filter,
    };
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program);
}

static void wait_ready(void) {
    while (!atomic_load(&worker_ready)) {
        struct timespec delay = {0, 1000000};
        nanosleep(&delay, NULL);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 90;
    if (block_process_vm_readv() != 0) return 77;
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 91; }
    typedef void (*void_fn)(void);
    typedef int64_t (*stat_fn)(void);
    void_fn setup = (void_fn)dlsym(library, "Setup");
    void_fn churn = (void_fn)dlsym(library, "Churn");
    stat_fn collect = (stat_fn)dlsym(library, "Collect");
    stat_fn collections = (stat_fn)dlsym(library, "Collections");
    stat_fn reclaimed = (stat_fn)dlsym(library, "Reclaimed");
    stat_fn failures = (stat_fn)dlsym(library, "Failures");
    stat_fn live_bytes = (stat_fn)dlsym(library, "LiveBytes");
    stat_fn live_objects = (stat_fn)dlsym(library, "LiveObjects");
    stat_fn verify = (stat_fn)dlsym(library, "Verify");
    if (!setup || !churn || !collect || !collections || !reclaimed || !failures ||
        !live_bytes || !live_objects || !verify) return 92;
    setup();
    int64_t base_collections = collections();
    int64_t base_failures = failures();
    int64_t base_objects = live_objects();
    churn();
    int64_t garbage_live = live_bytes();
    int64_t got = collect();
    if (got <= 0 || collections() != base_collections + 1 || reclaimed() <= 0 ||
        failures() != base_failures || live_objects() != base_objects ||
        live_bytes() >= garbage_live / 2 || verify() != 1) {
        fprintf(stderr, "single got=%lld collections=%lld base=%lld reclaimed=%lld failures=%lld basefail=%lld objects=%lld baseobj=%lld live=%lld garbage=%lld verify=%lld\n",
                (long long)got, (long long)collections(), (long long)base_collections,
                (long long)reclaimed(), (long long)failures(), (long long)base_failures,
                (long long)live_objects(), (long long)base_objects, (long long)live_bytes(),
                (long long)garbage_live, (long long)verify());
        return 93;
    }
    churn();
    pthread_t worker;
    atomic_store(&worker_stop, 0);
    atomic_store(&worker_ready, 0);
    if (pthread_create(&worker, NULL, run_worker, NULL) != 0) return 94;
    wait_ready();
    int64_t threaded_collections = collections();
    int64_t threaded_failures = failures();
    int64_t refused = collect();
    if (refused != 0 || collections() != threaded_collections || failures() != threaded_failures + 1) {
        fprintf(stderr, "threaded refused=%lld collections=%lld base=%lld failures=%lld basefail=%lld\n",
                (long long)refused, (long long)collections(), (long long)threaded_collections,
                (long long)failures(), (long long)threaded_failures);
        return 95;
    }
    atomic_store(&worker_stop, 1);
    pthread_join(worker, NULL);
    int64_t after_threads = collections();
    int64_t after_failures = failures();
    int64_t recovered = collect();
    if (collections() != after_threads + 1 || failures() != after_failures ||
        recovered <= 0 || live_objects() != base_objects || verify() != 1) {
        fprintf(stderr, "recovered=%lld collections=%lld base=%lld failures=%lld basefail=%lld objects=%lld baseobj=%lld verify=%lld\n",
                (long long)recovered, (long long)collections(), (long long)after_threads,
                (long long)failures(), (long long)after_failures,
                (long long)live_objects(), (long long)base_objects, (long long)verify());
        return 96;
    }
    printf("fallback_ok collections=%lld reclaimed=%lld\n",
           (long long)collections(), (long long)reclaimed());
    return 0;
}
'''

PROGRAM = r'''using System.GC;
class Node{public Node next;public byte[] payload;}
static Node anchor;
extern "C" void Setup(){anchor=new Node();anchor.next=new Node();anchor.payload=new byte[64];anchor.payload[7]=42;}
extern "C" int64 Verify(){return anchor!=null&&anchor.next!=null&&anchor.payload!=null&&anchor.payload[7]==42?1:0;}
extern "C" void Churn(){for(int32 i=0;i<256;i++){Node a=new Node();Node b=new Node();a.next=b;b.next=a;a.payload=new byte[512];}}
extern "C" int64 Collect(){return GC.Collect();}
extern "C" int64 Collections(){return GC.CollectionCount();}
extern "C" int64 Reclaimed(){return GC.ReclaimedBytes();}
extern "C" int64 Failures(){return GC.SnapshotFailures();}
extern "C" int64 LiveBytes(){return GC.LiveBytes();}
extern "C" int64 LiveObjects(){return GC.LiveObjects();}
'''


class ManagedGcFallbackTests(NativeCompilerFixture):
    def test_unavailable_native_stack_copy_falls_back_only_when_single_threaded(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("seccomp fallback fixture requires Linux")
        cc = shutil.which("cc")
        if cc is None:
            self.skipTest("C compiler is required for the seccomp host fixture")
        host_source = self.work / "host.c"
        host_source.write_text(HOST)
        host = self.work / "host"
        result = self.run_process([cc, "-std=c11", "-O2", "-pthread", str(host_source), "-ldl", "-o", str(host)],
                                  capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for level in (0, 2, 3):
            with self.subTest(optimization=level):
                source = self.work / f"fallback-{level}.krt"
                source.write_text(PROGRAM)
                library = self.work / f"fallback-{level}.so"
                self.command(source, f"-O{level}", "--shared", "-o", library)
                result = self.run_process([str(host), str(library)], cwd=self.work, env=self.env,
                                          metadata={"target": "native", "optimization": level},
                                          capture_output=True, text=True, timeout=45)
                if result.returncode == 77:
                    self.skipTest("seccomp filter installation is unavailable")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("fallback_ok", result.stdout)
