// clang-format off
namespace;
int64 __KrtPlatformThreadId() {
    return syscall(71, 0, 0, 0, 0, 0, 0);
}
void __KrtPlatformExit(int32 status) {
    syscall(0, status, 0, 0, 0, 0, 0);
}
int64 __KrtPlatformMap(int64 size) {
    if (size <= 0) {
        return 0;
    }
    int64 aligned = size + 4095;
    aligned = aligned - aligned % 4096;
    int64 result = syscall(49, 0, aligned, 3, 9, -1, 0);
    return result < 0 ? 0 : result;
}
void __KrtPlatformUnmap(int64 address, int64 size) {
    if (address != 0) {
        int64 aligned = size <= 0 ? 4096 : size + 4095;
        aligned = aligned - aligned % 4096;
        syscall(50, address, aligned, 0, 0, 0, 0);
    }
}
int32 __KrtPlatformExecutable(int64 address, int64 size) {
    if (address == 0 || size < 0) {
        return 0;
    }
    return 0;
}
void __KrtPlatformWait(int64 address, int64 expected) {
    syscall(54, address, 0, expected, 0, 0, 0);
}
void __KrtPlatformWake(int64 address) {
    syscall(54, address, 1, 2147483647, 0, 0, 0);
}
int64 __KrtPlatformWrite(int64 descriptor, int64 bytes, int64 length) {
    int64 total = 0;
    while (total < length) {
        int64 count = syscall(1, descriptor, bytes + total, length - total, 0, 0, 0);
        if (count == -4) {
            continue;
        }
        if (count <= 0) {
            return total == 0 ? -1 : total;
        }
        total += count;
    }
    return total;
}
int64 __KrtPlatformReadMemory(int64 address, int64 buffer, int64 size) {
    return 0;
}
int32 __KrtPlatformTryUnmap(int64 address, int64 size) {
    if (address == 0) {
        return 0;
    }
    int64 aligned = size <= 0 ? 4096 : size + 4095;
    aligned = aligned - aligned % 4096;
    return (int32)syscall(50, address, aligned, 0, 0, 0, 0);
}

static int64 __KrtMiniOSArgState;
static int64 __KrtMiniOSEnvBlock;
static int64 __KrtMiniOSStackTop;
int64 __KrtPlatformArguments() {
    return __KrtMiniOSArgState;
}
bool __KrtPlatformCurrentStackLimits(ref int64 lower, ref int64 upper) {
    if (__KrtMiniOSStackTop <= 0) {
        return false;
    }
    lower = 0;
    upper = __KrtMiniOSStackTop;
    return true;
}
int64 __KrtPlatformEnvironment() {
    return __KrtMiniOSEnvBlock;
}
// rdi/rsi/rdx at ELF entry are MiniOS cmdline, env block, and packed-args magic.
// Capture them before main so both HostArguments and a two-parameter main work.
void __KrtMiniOSCaptureArguments(int64 cmdline, int64 env, int64 format) {
    __KrtMiniOSEnvBlock = env;
    int64 stack_top = __krt_gc_caller_stack();
    // The single-threaded GC fallback scans only the current task stack.
    if (stack_top > __KrtMiniOSStackTop) {
        __KrtMiniOSStackTop = stack_top;
    }
    if (cmdline == 0) {
        return;
    }
    unsafe(using krt.mem;) {
        int64* names = stackalloc int64[512];
        int32 count = 0;
        if (format == 0x41524731) {
            uint32* header = (uint32*)cmdline;
            if (header[0] == 0x41524731) {
                int32 packed = (int32)header[1];
                if (packed < 0 || packed > 512) {
                    return;
                }
                uint16* offsets = (uint16*)(cmdline + 8);
                byte* bytes = (byte*)(cmdline + 8 + 1024);
                int32 index = 0;
                while (index < packed) {
                    names[index] = (int64)(bytes + offsets[index]);
                    index++;
                }
                count = packed;
            }
        } else {
            // The raw entry signature still exposes the original command.
            // Only tokenize a private copy, whose lifetime matches argv.
            byte* source = (byte*)cmdline;
            int64 length = 0;
            while (source[length] != 0) {
                length++;
            }
            if (length == 0) {
                return;
            }
            byte* p = (byte*)__KrtPlatformMap(length + 1);
            if ((int64)p == 0) {
                return;
            }
            int64 i = 0;
            while (i <= length) {
                p[i] = source[i];
                i++;
            }
            while (*p != 0 && count < 512) {
                while (*p == 32) {
                    *p = 0;
                    p++;
                }
                if (*p == 0) {
                    break;
                }
                names[count] = (int64)p;
                count++;
                while (*p != 0 && *p != 32) {
                    p++;
                }
            }
        }
        if (count == 0) {
            return;
        }
        int64 total = 16 + ((int64)(count + 1)) * 8;
        int64 result = __KrtPlatformMap(total);
        if (result == 0) {
            return;
        }
        int64* state = (int64*)result;
        state[0] = count;
        state[1] = result + 16;
        int64* output = (int64*)(result + 16);
        int32 index = 0;
        while (index < count) {
            output[index] = names[index];
            index++;
        }
        output[count] = 0;
        __KrtMiniOSArgState = result;
    }
}
int64 __KrtPlatformMapSlab() {
    return __KrtPlatformMap(65536);
}
// clang-format on
