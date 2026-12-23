namespace __KrtPlatformImports;
extern "C" [library="kernel32.dll"] uint32 GetCurrentThreadId();
extern "C" [library="kernel32.dll"] int64 GetCommandLineW();
extern "C" [library="shell32.dll"] int64 CommandLineToArgvW(int64 command, ref int32 count);
extern "C" [library="kernel32.dll"] int64 LocalFree(int64 allocation);
extern "C" [library="kernel32.dll"] int32 WideCharToMultiByte(uint32 page, uint32 flags, int64 text, int32 length,
    int64 output, int32 capacity, int64 default_character, int64 used_default);
extern "C" [library="kernel32.dll"] uint32 GetCurrentProcessId();
extern "C" [library="kernel32.dll"] int64 GetCurrentProcess();
extern "C" [library="kernel32.dll"] int64 GetCurrentThread();
extern "C" [library="kernel32.dll"] void ExitProcess(uint32 status);
extern "C" [library="kernel32.dll"] int64 VirtualAlloc(int64 address, uint64 size, uint32 allocation,
    uint32 protection);
extern "C" [library="kernel32.dll"] int32 VirtualFree(int64 address, uint64 size, uint32 release);
extern "C" [library="kernel32.dll"] int32 VirtualProtect(int64 address, uint64 size, uint32 protection,
    ref uint32 previous);
extern "C" [library="kernel32.dll"] int32 FlushInstructionCache(int64 process, int64 address, uint64 size);
extern "C" [library="kernel32.dll"] void Sleep(uint32 milliseconds);
extern "C" [library="api-ms-win-core-synch-l1-2-0.dll"] int32 WaitOnAddress(int64 address, int64 comparison,
    uint64 size, uint32 milliseconds);
extern "C" [library="api-ms-win-core-synch-l1-2-0.dll"] void WakeByAddressAll(int64 address);
extern "C" [library="kernel32.dll"] int64 GetStdHandle(uint32 descriptor);
extern "C" [library="kernel32.dll"] int32 ReadProcessMemory(int64 process, int64 address, int64 buffer, uint64 size,
    ref uint64 read);
extern "C" [library="kernel32.dll"] int32 WriteFile(int64 handle, int64 bytes, uint32 length, ref uint32 written,
    int64 overlapped);
extern "C" [library="kernel32.dll"] int64 CreateToolhelp32Snapshot(uint32 flags, uint32 process);
extern "C" [library="kernel32.dll"] int32 Thread32First(int64 snapshot, int64 entry);
extern "C" [library="kernel32.dll"] int32 Thread32Next(int64 snapshot, int64 entry);
extern "C" [library="kernel32.dll"] int64 OpenThread(uint32 access, int32 inherit, uint32 thread);
extern "C" [library="kernel32.dll"] uint32 SuspendThread(int64 thread);
extern "C" [library="kernel32.dll"] uint32 ResumeThread(int64 thread);
extern "C" [library="kernel32.dll"] int32 GetThreadContext(int64 thread, int64 context);
extern "C" [library="kernel32.dll"] int32 CloseHandle(int64 handle);
extern "C" [library="ntdll.dll"] int32 NtGetNextThread(int64 process, int64 previous, uint32 access, uint32 attributes,
    uint32 flags, ref int64 next);
extern "C" [library="ntdll.dll"] int32 NtQueryInformationThread(int64 thread, int32 information, int64 buffer,
    uint32 size, ref uint32 returned);
namespace;
using __KrtPlatformImports;
int64 __KrtPlatformThreadId() {
    return (int64)GetCurrentThreadId();
}
int64 __KrtPlatformProcessId() {
    return (int64)GetCurrentProcessId();
}
void __KrtPlatformExit(int32 status) {
    ExitProcess((uint32)status);
}
int64 __KrtPlatformMap(int64 size) {
    if (size <= 0) {
        return 0;
    }
    return VirtualAlloc(0, (uint64)size, 12288, 4);
}
void __KrtPlatformUnmap(int64 address, int64 size) {
    if (address != 0) {
        VirtualFree(address, 0, 32768);
    }
}
int32 __KrtPlatformExecutable(int64 address, int64 size) {
    uint32 previous = 0;
    if (VirtualProtect(address, (uint64)size, 32, ref previous) == 0) {
        return -1;
    }
    return FlushInstructionCache(GetCurrentProcess(), address, (uint64)size) != 0 ? 0 : -1;
}
void __KrtPlatformWait(int64 address, int64 expected) {
    WaitOnAddress(address, (int64) & expected, 8, (uint32)4294967295);
}
void __KrtPlatformWake(int64 address) {
    WakeByAddressAll(address);
}
int64 __KrtPlatformWrite(int64 descriptor, int64 bytes, int64 length) {
    if (length < 0 || (descriptor != 1 && descriptor != 2)) {
        return -1;
    }
    int64 handle = GetStdHandle((uint32)(descriptor == 1 ? -11 : -12));
    if (handle == 0 || handle == -1) {
        return -1;
    }
    int64 total = 0;
    while (total < length) {
        uint32 count = (uint32)(length - total > 2147483647 ? 2147483647 : length - total);
        uint32 written = 0;
        if (WriteFile(handle, bytes + total, count, ref written, 0) == 0 || written == 0) {
            return total == 0 ? -1 : total;
        }
        total += (int64)written;
    }
    return total;
}
// THREADENTRY32 uses 28 bytes; CONTEXT is 1232 bytes aligned to 16. Roots
// include its GPRs at 120..248 and committed stack [StackLimit,StackBase).
int64 __KrtPlatformReadMemory(int64 address, int64 buffer, int64 size) {
    if (size <= 0) {
        return 0;
    }
    uint64 read = 0;
    ReadProcessMemory(GetCurrentProcess(), address, buffer, (uint64)size, ref read);
    return read > (uint64)size ? 0 : (int64)read;
}
int64 __KrtPlatformThreadsSnapshot() {
    int64 handle = CreateToolhelp32Snapshot(4, 0);
    return handle == -1 ? 0 : handle;
}
bool __KrtPlatformThreadFirst(int64 handle, int64 entry) {
    unsafe(using krt.mem;) {
        ((uint32*)entry)[0] = 28;
    }
    return Thread32First(handle, entry) != 0;
}
bool __KrtPlatformThreadNext(int64 handle, int64 entry) {
    return Thread32Next(handle, entry) != 0;
}
int64 __KrtPlatformThreadEntryId(int64 entry) {
    unsafe(using krt.mem;) {
        return (int64)((uint32*)entry)[2];
    }
}
int64 __KrtPlatformThreadEntryOwner(int64 entry) {
    unsafe(using krt.mem;) {
        return (int64)((uint32*)entry)[3];
    }
}
int64 __KrtPlatformSuspend(int64 id, int64 context) {
    if (id == __KrtPlatformThreadId() || (context & 15) != 0) {
        return 0;
    }
    int64 handle = OpenThread(74, 0, (uint32)id);
    if (handle == 0) {
        return 0;
    }
    if (SuspendThread(handle) == (uint32)4294967295) {
        CloseHandle(handle);
        return 0;
    }
    unsafe(using krt.mem;) {
        ((uint32*)context)[12] = 1048583;
    }
    if (GetThreadContext(handle, context) == 0) {
        ResumeThread(handle);
        CloseHandle(handle);
        return 0;
    }
    return handle;
}
void __KrtPlatformResume(int64 handle) {
    if (handle != 0) {
        ResumeThread(handle);
        CloseHandle(handle);
    }
}
void __KrtPlatformClose(int64 handle) {
    if (handle != 0) {
        CloseHandle(handle);
    }
}
bool __KrtPlatformStackLimits(int64 handle, ref int64 lower, ref int64 upper) {
    int64 information[6];
    uint32 returned = 0;
    if (NtQueryInformationThread(handle, 0, (int64) & information[0], 48, ref returned) < 0) {
        return false;
    }
    unsafe(using krt.mem;) {
        int64 tib = information[1];
        if (tib == 0) {
            return false;
        }
        upper = ((int64*)tib)[1];
        lower = ((int64*)tib)[2];
    }
    return lower > 0 && upper > lower;
}
bool __KrtPlatformCurrentStackLimits(ref int64 lower, ref int64 upper) {
    return __KrtPlatformStackLimits(GetCurrentThread(), ref lower, ref upper);
}
int32 __KrtPlatformNextThread(int64 previous, ref int64 next) {
    return NtGetNextThread(GetCurrentProcess(), previous, 74, 0, 0, ref next);
}
int64 __KrtPlatformThreadIdentity(int64 handle) {
    int64 information[6];
    uint32 returned = 0;
    if (NtQueryInformationThread(handle, 0, (int64) & information[0], 48, ref returned) < 0) {
        return 0;
    }
    return information[3];
}
int64 __KrtPlatformArguments() {
    int32 count = 0;
    int64 wide = CommandLineToArgvW(GetCommandLineW(), ref count);
    if (wide == 0 || count <= 0) {
        return 0;
    }
    int64 total = 16 + ((int64)count + 1) * 8;
    unsafe(using krt.mem;) {
        int64* values = (int64*)wide;
        int32 index = 0;
        while (index < count) {
            int32 length = WideCharToMultiByte(65001, 128, values[index], -1, 0, 0, 0, 0);
            if (length <= 0 || total > 9223372036854775807 - length) {
                LocalFree(wide);
                return 0;
            }
            total += length;
            index++;
        }
        int64 result = __KrtPlatformMap(total);
        if (result == 0) {
            LocalFree(wide);
            return 0;
        }
        int64* state = (int64*)result;
        state[0] = count;
        state[1] = result + 16;
        int64* output = (int64*)(result + 16);
        int64 position = result + 16 + ((int64)count + 1) * 8;
        index = 0;
        while (index < count) {
            int32 length = WideCharToMultiByte(65001, 128, values[index], -1, 0, 0, 0, 0);
            output[index] = position;
            if (WideCharToMultiByte(65001, 128, values[index], -1, position, length, 0, 0) != length) {
                __KrtPlatformUnmap(result, total);
                LocalFree(wide);
                return 0;
            }
            position += length;
            index++;
        }
        output[count] = 0;
        LocalFree(wide);
        return result;
    }
}
int32 __KrtPlatformTryUnmap(int64 address, int64 size) {
    if (address == 0) {
        return 0;
    }
    return VirtualFree(address, 0, 32768) != 0 ? 0 : -1;
}
int64 __KrtPlatformMapSlab() {
    return __KrtPlatformMap(65536);
}
