int32 __KrtHostProtocol() {
    return 1;
}
int64 __KrtHostAllocate(int64 size) {
    int64 result = syscall(9, 0, size, 3, 34, -1, 0);
    return result < 0 ? 0 : result;
}
void __KrtHostUnmap(int64 data, int64 size) {
    syscall(11, data, size, 0, 0, 0, 0);
}
int64 __KrtHostOpen(int64 path, int32 flags, int32 mode) {
    return syscall(2, path, flags, mode, 0, 0, 0);
}
int64 __KrtHostRead(int64 handle, int64 data, int64 size) {
    return syscall(0, handle, data, size, 0, 0, 0);
}
int64 __KrtHostWrite(int64 handle, int64 data, int64 size) {
    return syscall(1, handle, data, size, 0, 0, 0);
}
int32 __KrtHostClose(int64 handle) {
    return (int32)syscall(3, handle, 0, 0, 0, 0, 0);
}
int32 __KrtHostFileMode(int64 path, bool follow) {
    unsafe(using krt.mem;) {
        byte* info = stackalloc byte[144];
        int64 result = follow ? syscall(4, path, (int64)info, 0, 0, 0, 0) : syscall(6, path, (int64)info, 0, 0, 0, 0);
        return result == 0 ? (int32)((uint32*)(info + 24))[0] : 0;
    }
}
int64 __KrtHostCurrentDirectory(int64 buffer, int64 capacity) {
    return syscall(79, buffer, capacity, 0, 0, 0, 0);
}
int64 __KrtHostReadLink(int64 path, int64 buffer, int64 capacity) {
    return syscall(89, path, buffer, capacity, 0, 0, 0);
}
int32 __KrtHostMkdir(int64 path, int32 mode) {
    return (int32)syscall(83, path, mode, 0, 0, 0, 0);
}
int32 __KrtHostRemoveFile(int64 path) {
    return (int32)syscall(87, path, 0, 0, 0, 0, 0);
}
int32 __KrtHostRemoveDirectory(int64 path) {
    return (int32)syscall(84, path, 0, 0, 0, 0, 0);
}
int32 __KrtHostChmod(int64 path, int32 mode) {
    return (int32)syscall(90, path, mode, 0, 0, 0, 0);
}
int32 __KrtHostRename(int64 first, int64 second, bool replace) {
    if (!replace) {
        return (int32)syscall(316, -100, first, -100, second, 1, 0);
    }
    return (int32)syscall(82, first, second, 0, 0, 0, 0);
}
int64 __KrtHostProcessId() {
    return syscall(39, 0, 0, 0, 0, 0, 0);
}
int64 __KrtHostDirectoryOpen(int64 directory) {
    return syscall(2, directory, 65536, 0, 0, 0, 0);
}
int64 __KrtHostDirectoryRead(int64 handle, int64 buffer, int64 capacity) {
    return syscall(217, handle, buffer, capacity, 0, 0, 0);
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
    int64 size = syscall(8, handle, 0, 2, 0, 0, 0);
    if (size <= 0 || size > 4294967295) {
        __KrtHostClose(handle);
        return 0;
    }
    int64 data = syscall(9, 0, size, 1, 2, handle, 0);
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
// Windows implementations return UTF8 blocks; Linux retains its checked /proc
// readers. All functions still exist so binding is independent of folding.
int64 __KrtHostArguments() {
    return 0;
}
int64 __KrtHostEnvironment() {
    return 0;
}
int64 __KrtHostExecutable() {
    return 0;
}
int64 __KrtHostCanonical(int64 path, bool follow) {
    return 0;
}
int64 __KrtHostTemporaryDirectory() {
    return (int64)"/tmp";
}
int64 __KrtHostFindExecutable(int64 name) {
    return 0;
}
int64 __KrtHostProcessStart(int64 executable, int64 arguments, int64 log, bool inherit) {
    int64 environment = 0;
    int64 environment_bytes = 0;
    int64 block = 0;
    int64 capacity = 4096;
    unsafe(using krt.mem;) {
        if (inherit) {
            int64 file = __KrtHostOpen((int64)"/proc/self/environ", 0, 0);
            if (file < 0) {
                return file;
            }
            block = __KrtHostAllocate(capacity);
            if (block == 0) {
                __KrtHostClose(file);
                return -12;
            }
            int64 length = 0;
            int64 error = 0;
            while (true) {
                if (length == capacity) {
                    if (capacity > 4611686018427385856) {
                        error = -12;
                        break;
                    }
                    int64 next = __KrtHostAllocate(capacity * 2);
                    if (next == 0) {
                        error = -12;
                        break;
                    }
                    int64 i = 0;
                    while (i < length) {
                        ((byte*)next)[i] = ((byte*)block)[i];
                        i++;
                    }
                    __KrtHostUnmap(block, capacity);
                    block = next;
                    capacity *= 2;
                }
                int64 got = __KrtHostRead(file, block + length, capacity - length);
                if (got == -4) {
                    continue;
                }
                if (got < 0) {
                    error = got;
                    break;
                }
                if (got == 0) {
                    break;
                }
                length += got;
            }
            __KrtHostClose(file);
            if (error != 0) {
                __KrtHostUnmap(block, capacity);
                return error;
            }
            if (length > 0 && ((byte*)block)[length - 1] != 0) {
                __KrtHostUnmap(block, capacity);
                return -5;
            }
            int64 count = 0;
            int64 i = 0;
            while (i < length) {
                if (((byte*)block)[i] == 0) {
                    count++;
                }
                i++;
            }
            if (count > 1152921504606846974) {
                __KrtHostUnmap(block, capacity);
                return -12;
            }
            environment_bytes = (count + 1) * 8;
            environment = __KrtHostAllocate(environment_bytes);
            if (environment == 0) {
                __KrtHostUnmap(block, capacity);
                return -12;
            }
            int64 start = 0;
            int64 index = 0;
            i = 0;
            while (i < length) {
                if (((byte*)block)[i] == 0) {
                    ((int64*)environment)[index] = block + start;
                    index++;
                    start = i + 1;
                }
                i++;
            }
            ((int64*)environment)[index] = 0;
        }
        int64* empty = stackalloc int64[1];
        empty[0] = 0;
        int64 process = syscall(57, 0, 0, 0, 0, 0, 0);
        if (process != 0) {
            if (environment != 0) {
                __KrtHostUnmap(environment, environment_bytes);
            }
            if (block != 0) {
                __KrtHostUnmap(block, capacity);
            }
            return process;
        }
        if (log != 0) {
            int64 handle = __KrtHostOpen(log, 577, 384);
            if (handle < 0 || syscall(33, handle, 1, 0, 0, 0, 0) < 0 || syscall(33, handle, 2, 0, 0, 0, 0) < 0) {
                __krt_platform_exit(127);
            }
            if (handle != 1 && handle != 2) {
                __KrtHostClose(handle);
            }
        }
        syscall(59, executable, arguments, environment != 0 ? environment : (int64)empty, 0, 0, 0);
        __krt_platform_exit(127);
        return 0;
    }
}
int32 __KrtHostProcessWait(int64 process, bool block, ref int32 result) {
    unsafe(using krt.mem;) {
        int32 status = 0;
        int64 waited = syscall(61, process, (int64) & status, block ? 0 : 1, 0, 0, 0);
        while (waited == -4) {
            waited = syscall(61, process, (int64) & status, block ? 0 : 1, 0, 0, 0);
        }
        if (waited < 0) {
            return (int32)waited;
        }
        if (waited == 0) {
            return 0;
        }
        result = (status & 127) != 0 ? 128 + (status & 127) : (status >> 8) & 255;
        return 1;
    }
}
void __KrtHostProcessClose(int64 process) {
}
void __KrtHostProcessPause() {
    unsafe(using krt.mem;) {
        int64* interval = stackalloc int64[2];
        interval[0] = 0;
        interval[1] = 1000000;
        syscall(35, (int64)interval, 0, 0, 0, 0, 0);
    }
}

int64 __KrtHostThreadIdentity() {
    return syscall(186, 0, 0, 0, 0, 0, 0);
}
void __KrtHostWaitAddress(int64 address, int64 expected) {
    syscall(202, address, 128, expected, 0, 0, 0);
}
void __KrtHostWakeAddress(int64 address) {
    syscall(202, address, 129, 2147483647, 0, 0, 0);
}
int32 __KrtHostConfigureHeap(int64 path) {
    // O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600. Never reuse an existing
    // path. Unlink before writing so process exit always frees the backing.
    int64 handle = __KrtHostOpen(path, 524482, 384);
    if (handle < 0) {
        return -1;
    }
    if (syscall(87, path, 0, 0, 0, 0, 0) != 0) {
        __KrtHostClose(handle);
        return -1;
    }
    __KrtSlabFile = handle + 1;
    return 0;
}
