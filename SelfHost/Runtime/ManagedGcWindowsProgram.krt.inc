namespace __KrtGcWindowsImports;
extern "C" [library="kernel32.dll"] uint32 WaitForSingleObject(int64 handle, uint32 milliseconds);
namespace;
using __KrtGcWindowsImports;
using __KrtPlatformImports;
void __KrtGcThreadCloseWindows(int64 identity) {
    __KrtPlatformClose(identity);
}
int64 __KrtGcThreadOpenWindows(int64 tid) {
    return OpenThread(1048640, 0, (uint32)tid);
}
int32 __KrtGcThreadStateWindows(int64 identity) {
    uint32 status = WaitForSingleObject(identity, 0);
    return status == 258 ? 1 : (status == 0 ? 0 : -1);
}
// NtGetNextThread and NtQueryInformationThread use kernel services without
// acquiring a suspended thread's process heap or loader lock. No user callback
// or managed allocation occurs while the other threads are suspended.
bool __KrtGcEnumerateWindows(bool paused) {
    int64 previous = 0;
    bool ok = true;
    try {
        while (ok) {
            int64 next = 0;
            int32 status = __KrtPlatformNextThread(previous, ref next);
            if (previous != 0) {
                __KrtPlatformClose(previous);
            }
            previous = 0;
            if (status == (int32) - 2147483622) {
                break;
            }
            if (status != 0 || next == 0) {
                if (next != 0) {
                    __KrtPlatformClose(next);
                }
                ok = false;
                break;
            }
            previous = next;
            int64 tid = __KrtPlatformThreadIdentity(previous);
            if (tid == 0) {
                ok = false;
                break;
            }
            int64 record = paused ? __KrtGcThread(tid) : __KrtGcAddThread(tid);
            if (record == 0) {
                ok = false;
                break;
            }
            unsafe(using krt.mem;) {
                int64* data = (int64*)record;
                if (paused) {
                    if (data[4] != 2 || __KrtGcLifetimeState(data[34]) != 1) {
                        ok = false;
                        break;
                    }
                } else {
                    data[4] = 0;
                    data[36] = 1;
                }
            }
        }
        return ok;
    } finally {
        if (previous != 0) {
            __KrtPlatformClose(previous);
        }
    }
}
void __KrtGcResumeWindows() {
    int64 record = __KrtGcThreads;
    unsafe(using krt.mem;) {
        while (record != 0) {
            int64* data = (int64*)record;
            if (data[2] != 0) {
                __KrtPlatformResume(data[2]);
                data[2] = 0;
            }
            if (data[4] == 1 || data[4] == 2) {
                data[4] = 0;
            }
            record = data[0];
        }
    }
}
bool __KrtGcPauseWindows(int64 owner, int64 stack) {
    __KrtGcResumeWindows();
    int64 context = __KrtPlatformMap(4096);
    if (context == 0) {
        return false;
    }
    int64 record = __KrtGcThreads;
    unsafe(using krt.mem;) {
        while (record != 0) {
            int64* data = (int64*)record;
            data[36] = 0;
            record = data[0];
        }
    }
    bool ok = false;
    bool completed = false;
    try {
        ok = __KrtGcEnumerateWindows(false);
        if (ok) {
            record = __KrtGcThreads;
            unsafe(using krt.mem;) {
                while (record != 0 && ok) {
                    int64* data = (int64*)record;
                    int32 lifetime = __KrtGcLifetimeState(data[34]);
                    if (lifetime < 0 || (lifetime == 1 && data[36] == 0)) {
                        ok = false;
                        break;
                    }
                    if (lifetime == 0) {
                        data[4] = 3;
                        record = data[0];
                        continue;
                    }
                    if (data[4] == 0) {
                        int64 lower = 0;
                        int64 upper = 0;
                        if (data[1] == owner) {
                            data[5] = stack;
                            ok = __KrtPlatformCurrentStackLimits(ref lower, ref upper);
                        } else {
                            data[2] = __KrtPlatformSuspend(data[1], context);
                            if (data[2] == 0) {
                                ok = false;
                                break;
                            }
                            ok = __KrtPlatformStackLimits(data[2], ref lower, ref upper);
                            int32 index = 0;
                            while (index < 23) {
                                data[6 + index] = index < 17 ? ((int64*)(context + 120))[index] : 0;
                                index++;
                            }
                            data[5] = ((int64*)(context + 152))[0];
                        }
                        if (!ok || data[5] < lower || data[5] >= upper) {
                            ok = false;
                            break;
                        }
                        data[3] = upper;
                        data[4] = 2;
                    }
                    record = data[0];
                }
            }
            if (ok) {
                ok = __KrtGcEnumerateWindows(true);
            }
        }
        completed = ok;
        return ok;
    } finally {
        __KrtPlatformUnmap(context, 4096);
        if (!completed) {
            __KrtGcResumeWindows();
        }
    }
}
