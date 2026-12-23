// MiniOS host services for Kairote programs. Syscalls use MiniOS numbers
// and the compiler emits `int $0x80` when --platform minios-x64 is set.
// Signatures match HostLinux so language bindings stay the same.
namespace;
int32 __KrtHostProtocol() {
    return 1;
}
int64 __KrtHostAllocate(int64 size) {
    if (size <= 0) {
        return 0;
    }
    int64 aligned = size + 4095;
    aligned = aligned - aligned % 4096;
    int64 result = syscall(49, 0, aligned, 3, 9, -1, 0);
    return result < 0 ? 0 : result;
}
void __KrtHostUnmap(int64 data, int64 size) {
    if (data == 0 || size <= 0) {
        return;
    }
    int64 aligned = size + 4095;
    aligned = aligned - aligned % 4096;
    syscall(50, data, aligned, 0, 0, 0, 0);
}
int64 __KrtHostOpen(int64 path, int32 flags, int32 mode) {
    return syscall(18, path, flags, 0, 0, 0, 0);
}
int64 __KrtHostRead(int64 handle, int64 data, int64 size) {
    return syscall(2, handle, data, size, 0, 0, 0);
}
int64 __KrtHostWrite(int64 handle, int64 data, int64 size) {
    return syscall(1, handle, data, size, 0, 0, 0);
}
int32 __KrtHostClose(int64 handle) {
    return (int32)syscall(16, handle, 0, 0, 0, 0, 0);
}
int32 __KrtHostFileMode(int64 path, bool follow) {
    unsafe(using krt.mem;) {
        int64 handle = syscall(18, path, 0, 0, 0, 0, 0);
        if (handle < 0) {
            return 0;
        }
        byte* info = stackalloc byte[16];
        int64 result = syscall(28, handle, (int64)info, 0, 0, 0, 0);
        syscall(16, handle, 0, 0, 0, 0, 0);
        if (result != 0) {
            return 0;
        }
        int32 is_dir = ((int32*)(info + 12))[0];
        int32 readonly = ((int32*)(info + 8))[0];
        if (is_dir != 0) {
            return 16877;
        }
        return readonly != 0 ? 33060 : 33188;
    }
}
int64 __KrtHostCurrentDirectory(int64 buffer, int64 capacity) {
    return syscall(38, buffer, capacity, 0, 0, 0, 0);
}
int64 __KrtHostReadLink(int64 path, int64 buffer, int64 capacity) {
    return -38;
}
int32 __KrtHostMkdir(int64 path, int32 mode) {
    return (int32)syscall(35, path, 0, 0, 0, 0, 0);
}
int32 __KrtHostRemoveFile(int64 path) {
    return (int32)syscall(19, path, 0, 0, 0, 0, 0);
}
int32 __KrtHostRemoveDirectory(int64 path) {
    return (int32)syscall(36, path, 0, 0, 0, 0, 0);
}
int32 __KrtHostChmod(int64 path, int32 mode) {
    return -38;
}
int32 __KrtHostRename(int64 first, int64 second, bool replace) {
    if (!replace) {
        int32 result = (int32)syscall(81, first, second, 0, 0, 0, 0);
        if (result != -38) {
            return result;
        }
        if (__KrtHostFileMode(second, false) != 0) {
            return -17;
        }
    }
    return (int32)syscall(30, first, second, 0, 0, 0, 0);
}
int64 __KrtHostProcessId() {
    return syscall(3, 0, 0, 0, 0, 0, 0);
}
int64 __KrtHostDirectoryOpen(int64 directory) {
    return syscall(18, directory, 0, 0, 0, 0, 0);
}
int64 __KrtHostDirectoryRead(int64 handle, int64 buffer, int64 capacity) {
    unsafe(using krt.mem;) {
        byte* entry = stackalloc byte[56];
        int64 result = syscall(20, handle, (int64)entry, 56, 0, 0, 0);
        if (result < 0) {
            return result == -2 ? 0 : result;
        }
        int32 name_length = 0;
        while (name_length < 44 && entry[12 + name_length] != 0) {
            name_length++;
        }
        int64 rec = 19 + name_length + 1;
        rec = (rec + 7) - ((rec + 7) % 8);
        if (rec > capacity) {
            return -34;
        }
        byte* out = (byte*)buffer;
        int64 i = 0;
        while (i < rec) {
            out[i] = 0;
            i++;
        }
        out[16] = (byte)(rec & 255);
        out[17] = (byte)((rec >> 8) & 255);
        out[18] = entry[8] != 0 || entry[9] != 0 || entry[10] != 0 || entry[11] != 0 ? (byte)4 : (byte)8;
        i = 0;
        while (i < name_length) {
            out[19 + i] = entry[12 + i];
            i++;
        }
        return rec;
    }
}
int32 __KrtHostDirectoryClose(int64 handle) {
    return __KrtHostClose(handle);
}
int64 __KrtHostMapFile(int64 path, ref int64 length) {
    length = 0;
    int64 handle = __KrtHostOpen(path, 0, 0);
    if (handle < 0) {
        return 0;
    }
    int64 size = syscall(27, handle, 0, 2, 0, 0, 0);
    if (size <= 0 || size > 4294967295) {
        __KrtHostClose(handle);
        return 0;
    }
    int64 data = syscall(49, 0, size, 1, 1, handle, 0);
    __KrtHostClose(handle);
    if (data < 0 && data >= -4095) {
        return 0;
    }
    length = size;
    return data;
}
void __KrtHostUnmapFile(int64 data, int64 length) {
    __KrtHostUnmap(data, length);
}
int64 __KrtHostArguments() {
    return __KrtPlatformArguments();
}
int64 __KrtHostEnvironment() {
    return __KrtPlatformEnvironment();
}
int64 __KrtHostExecutable() {
    int64 state = __KrtPlatformArguments();
    if (state == 0) {
        return (int64)"/bin/krtc";
    }
    unsafe(using krt.mem;) {
        int64 count = ((int64*)state)[0];
        int64* values = (int64*)((int64*)state)[1];
        if (count > 0 && values[0] != 0) {
            return values[0];
        }
    }
    return (int64)"/bin/krtc";
}
int64 __KrtHostCanonical(int64 path, bool follow) {
    return 0;
}
int64 __KrtHostTemporaryDirectory() {
    return (int64)"/home";
}
int64 __KrtHostFindExecutable(int64 name) {
    return 0;
}
int64 __KrtHostProcessStart(int64 executable, int64 arguments, int64 log, bool inherit) {
    unsafe(using krt.mem;) {
        // Packed SYS_EXEC_ARGS (75): 512 arguments, 65536 bytes, preserves empty tokens.
        // Heap-map the block; a 66 KiB stackalloc is too large and can emit a Linux stack probe.
        int64 raw = __KrtHostAllocate(66568);
        if (raw == 0) {
            return -12;
        }
        byte* packed = (byte*)raw;
        int32 i = 0;
        while (i < 66568) {
            packed[i] = 0;
            i++;
        }
        uint32* header = (uint32*)packed;
        header[0] = 0x41524731;
        header[1] = 0;
        uint16* offsets = (uint16*)(packed + 8);
        byte* bytes = packed + 1032;
        int32 used = 0;
        int32 count = 0;
        int64* values = (int64*)arguments;
        while (arguments != 0 && values[count] != 0) {
            if (count >= 512) {
                __KrtHostUnmap(raw, 66568);
                return -7;
            }
            byte* s = (byte*)values[count];
            int32 n = 0;
            while (s[n] != 0) {
                n++;
            }
            if (used + n + 1 > 65536) {
                __KrtHostUnmap(raw, 66568);
                return -7;
            }
            offsets[count] = (uint16)used;
            int32 c = 0;
            while (c <= n) {
                bytes[used + c] = s[c];
                c++;
            }
            used = used + n + 1;
            count = count + 1;
        }
        header[1] = (uint32)count;
        // MiniOS fork copies the parent environment and exec preserves it, so
        // inherit=true matches native exec; inherit=false cannot clear it here.
        int64 process = syscall(33, 0, 0, 0, 0, 0, 0);
        if (process != 0) {
            __KrtHostUnmap(raw, 66568);
            return process;
        }
        if (log != 0) {
            int64 handle = __KrtHostOpen(log, 577, 384);
            if (handle < 0 || syscall(17, handle, 1, 0, 0, 0, 0) < 0 || syscall(17, handle, 2, 0, 0, 0, 0) < 0) {
                __krt_platform_exit(127);
            }
            if (handle != 1 && handle != 2) {
                __KrtHostClose(handle);
            }
        }
        syscall(75, executable, raw, 0, 0, 0, 0);
        __krt_platform_exit(127);
        return 0;
    }
}
int32 __KrtHostProcessWait(int64 process, bool block, ref int32 result) {
    unsafe(using krt.mem;) {
        int32 status = 0;
        int64 waited = syscall(8, process, (int64) & status, block ? 0 : 1, 0, 0, 0);
        if (waited < 0) {
            return (int32)waited;
        }
        if (waited == 0) {
            return 0;
        }
        result = status & 255;
        return 1;
    }
}
void __KrtHostProcessClose(int64 process) {
}
void __KrtHostProcessPause() {
    syscall(4, 1, 0, 0, 0, 0, 0);
}
int64 __KrtHostThreadIdentity() {
    return syscall(71, 0, 0, 0, 0, 0, 0);
}
void __KrtHostWaitAddress(int64 address, int64 expected) {
    syscall(54, address, 0, expected, 0, 0, 0);
}
void __KrtHostWakeAddress(int64 address) {
    syscall(54, address, 1, 2147483647, 0, 0, 0);
}
int32 __KrtHostConfigureHeap(int64 path) {
    return -1;
}
