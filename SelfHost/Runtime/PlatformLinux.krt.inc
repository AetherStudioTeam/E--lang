// clang-format off
int64 __KrtPlatformThreadId() {
    return syscall(186, 0, 0, 0, 0, 0, 0);
}
void __KrtPlatformExit(int32 status) {
    syscall(60, status, 0, 0, 0, 0, 0);
}
int64 __KrtPlatformMap(int64 size) {
    if (size <= 0) {
        return 0;
    }
    int64 result = syscall(9, 0, size, 3, 34, -1, 0);
    return result < 0 ? 0 : result;
}
void __KrtPlatformUnmap(int64 address, int64 size) {
    if (address != 0) {
        syscall(11, address, size, 0, 0, 0, 0);
    }
}
int32 __KrtPlatformExecutable(int64 address, int64 size) {
    return (int32)syscall(10, address, size, 5, 0, 0, 0);
}
void __KrtPlatformWait(int64 address, int64 expected) {
    syscall(202, address, 128, expected, 0, 0, 0);
}
void __KrtPlatformWake(int64 address) {
    syscall(202, address, 129, 2147483647, 0, 0, 0);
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
bool __KrtPlatformCurrentStackLimits(ref int64 lower, ref int64 upper) {
    lower = 0;
    upper = 0;
    return false;
}
int32 __KrtPlatformTryUnmap(int64 address, int64 size) {
    if (address == 0) {
        return 0;
    }
    return (int32)syscall(11, address, size, 0, 0, 0, 0);
}

// Only long-lived slabs can be backed by a private bootstrap file. Ordinary
// maps, including executable pages, remain anonymous. Callers hold the
// registry gate or run the single-threaded seed allocator.
static int64 __KrtSlabFile;
static int64 __KrtSlabOffset;
static int64 __KrtSlabCursor;
static int64 __KrtSlabRemaining;
static int64 __KrtSlabZeroes;

int64 __KrtPlatformMapSlab() {
    unsafe(using krt.mem;) {
        if (__KrtSlabFile == 0) {
            return __KrtPlatformMap(65536);
        }
        if (__KrtSlabRemaining == 0) {
            int64 file = __KrtSlabFile - 1;
            int64 chunk = 4194304;
            // Write the extent before mapping it so a full disk is diagnosed
            // here instead of causing a fault on the first dirty page.
            if (__KrtSlabZeroes == 0) {
                __KrtSlabZeroes = __KrtPlatformMap(chunk);
            }
            if (__KrtSlabZeroes == 0 || __KrtPlatformWrite(file, __KrtSlabZeroes, chunk) != chunk) {
                __KrtPlatformWrite(2, (int64)"E_HEAP: cannot extend scratch file\n", 35);
                __KrtPlatformExit(1);
                return 0;
            }
            int64 address = syscall(9, 0, chunk, 3, 1, file, __KrtSlabOffset);
            if (address < 0) {
                __KrtPlatformWrite(2, (int64)"E_HEAP: cannot map scratch file\n", 32);
                __KrtPlatformExit(1);
                return 0;
            }
            __KrtSlabCursor = address;
            __KrtSlabRemaining = chunk;
            __KrtSlabOffset += chunk;
        }
        int64 slab = __KrtSlabCursor;
        __KrtSlabCursor += 65536;
        __KrtSlabRemaining -= 65536;
        return slab;
    }
}
// clang-format on
