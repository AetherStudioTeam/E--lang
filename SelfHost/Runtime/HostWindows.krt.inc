namespace __KrtHostImports;
extern "C" [library="kernel32.dll"] uint32 GetLastError();
extern "C" [library="kernel32.dll"] void Sleep(uint32 milliseconds);
extern "C" [library="kernel32.dll"] int64 VirtualAlloc(int64 address, uint64 size, uint32 allocation,
    uint32 protection);
extern "C" [library="kernel32.dll"] void AcquireSRWLockExclusive(int64 lock);
extern "C" [library="kernel32.dll"] void ReleaseSRWLockExclusive(int64 lock);
extern "C" [library="kernel32.dll"] int64 GetCommandLineW();
extern "C" [library="shell32.dll"] int64 CommandLineToArgvW(int64 command, ref int32 count);
extern "C" [library="kernel32.dll"] int64 LocalFree(int64 allocation);
extern "C" [library="kernel32.dll"] int32 MultiByteToWideChar(uint32 page, uint32 flags, int64 text, int32 length,
    int64 output, int32 capacity);
extern "C" [library="kernel32.dll"] int32 WideCharToMultiByte(uint32 page, uint32 flags, int64 text, int32 length,
    int64 output, int32 capacity, int64 default_character, int64 used_default);
extern "C" [library="kernel32.dll"] int64 CreateFileW(int64 path, uint32 access, uint32 share, int64 security,
    uint32 creation, uint32 flags, int64 template_handle);
extern "C" [library="kernel32.dll"] int32 ReadFile(int64 handle, int64 data, uint32 size, ref uint32 count,
    int64 overlapped);
extern "C" [library="kernel32.dll"] int32 WriteFile(int64 handle, int64 data, uint32 size, ref uint32 count,
    int64 overlapped);
extern "C" [library="kernel32.dll"] int32 CloseHandle(int64 handle);
extern "C" [library="kernel32.dll"] int64 GetStdHandle(uint32 descriptor);
extern "C" [library="kernel32.dll"] uint32 GetFileAttributesW(int64 path);
extern "C" [library="kernel32.dll"] uint32 GetCurrentDirectoryW(uint32 size, int64 data);
extern "C" [library="kernel32.dll"] uint32 GetFullPathNameW(int64 path, uint32 size, int64 output, int64 filename);
extern "C" [library="kernel32.dll"] uint32 GetFinalPathNameByHandleW(int64 handle, int64 output, uint32 size,
    uint32 flags);
extern "C" [library="kernel32.dll"] int32 CreateDirectoryW(int64 path, int64 security);
extern "C" [library="kernel32.dll"] int32 DeleteFileW(int64 path);
extern "C" [library="kernel32.dll"] int32 RemoveDirectoryW(int64 path);
extern "C" [library="kernel32.dll"] int32 MoveFileExW(int64 first, int64 second, uint32 flags);
extern "C" [library="kernel32.dll"] uint32 GetCurrentProcessId();
extern "C" [library="kernel32.dll"] int64 FindFirstFileW(int64 pattern, int64 data);
extern "C" [library="kernel32.dll"] int32 FindNextFileW(int64 handle, int64 data);
extern "C" [library="kernel32.dll"] int32 FindClose(int64 handle);
extern "C" [library="kernel32.dll"] int32 GetFileSizeEx(int64 handle, ref int64 size);
extern "C" [library="kernel32.dll"] int64 CreateFileMappingW(int64 handle, int64 security, uint32 protection,
    uint32 high, uint32 low, int64 name);
extern "C" [library="kernel32.dll"] int64 MapViewOfFile(int64 mapping, uint32 access, uint32 high, uint32 low,
    uint64 bytes);
extern "C" [library="kernel32.dll"] int32 UnmapViewOfFile(int64 data);
extern "C" [library="kernel32.dll"] int64 GetEnvironmentStringsW();
extern "C" [library="kernel32.dll"] int32 FreeEnvironmentStringsW(int64 strings);
extern "C" [library="kernel32.dll"] uint32 GetModuleFileNameW(int64 module, int64 data, uint32 size);
extern "C" [library="kernel32.dll"] uint32 GetTempPathW(uint32 capacity, int64 data);
extern "C" [library="kernel32.dll"] uint32 SearchPathW(int64 path, int64 name, int64 extension, uint32 capacity,
    int64 output, int64 filename);
extern "C" [library="kernel32.dll"] int32 SetHandleInformation(int64 handle, uint32 mask, uint32 flags);
extern "C" [library="kernel32.dll"] int32 CreateProcessW(int64 application, int64 command, int64 process_security,
    int64 thread_security, int32 inherit, uint32 flags, int64 environment, int64 directory, int64 startup,
    int64 information);
extern "C" [library="kernel32.dll"] uint32 WaitForSingleObject(int64 handle, uint32 milliseconds);
extern "C" [library="kernel32.dll"] int32 GetExitCodeProcess(int64 handle, ref uint32 status);
extern "C" [library="kernel32.dll"] uint32 GetCurrentThreadId();
extern "C" [library="api-ms-win-core-synch-l1-2-0.dll"] int32 WaitOnAddress(int64 address, int64 comparison,
    uint64 size, uint32 milliseconds);
extern "C" [library="api-ms-win-core-synch-l1-2-0.dll"] void WakeByAddressAll(int64 address);
namespace;
using __KrtHostImports;
int32 __KrtHostProtocol() {
    return 1;
}
static int64 __KrtHostPool;
static int64 __KrtHostPoolEnd;
static int64 __KrtHostPoolGate;
int64 __KrtHostAllocate(int64 size) {
    if (size <= 0 || size > 9223372036854771712) {
        return 0;
    }
    size = (size + 7) & -8;
    AcquireSRWLockExclusive((int64) & __KrtHostPoolGate);
    int64 result = 0;
    if (__KrtHostPool == 0 || size > __KrtHostPoolEnd - __KrtHostPool) {
        int64 capacity = size > 1048576 ? size : 1048576;
        capacity = (capacity + 4095) & -4096;
        int64 block = VirtualAlloc(0, (uint64)capacity, 12288, 4);
        if (block != 0) {
            __KrtHostPool = block;
            __KrtHostPoolEnd = block + capacity;
        }
    }
    if (__KrtHostPool != 0 && size <= __KrtHostPoolEnd - __KrtHostPool) {
        result = __KrtHostPool;
        __KrtHostPool += size;
    }
    ReleaseSRWLockExclusive((int64) & __KrtHostPoolGate);
    return result;
}
int64 __KrtHostLength(int64 text) {
    if (text == 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        int64 count = 0;
        while (((byte*)text)[count] != 0) {
            count++;
        }
        return count;
    }
}
int64 __KrtHostWide(int64 text) {
    if (text == 0) {
        return 0;
    }
    int32 size = MultiByteToWideChar(65001, 8, text, -1, 0, 0);
    if (size <= 0) {
        return 0;
    }
    int64 result = __KrtHostAllocate((int64)size * 2);
    return result != 0 && MultiByteToWideChar(65001, 8, text, -1, result, size) == size ? result : 0;
}
int64 __KrtHostUtf8(int64 text) {
    if (text == 0) {
        return 0;
    }
    int32 size = WideCharToMultiByte(65001, 128, text, -1, 0, 0, 0, 0);
    if (size <= 0) {
        return 0;
    }
    int64 result = __KrtHostAllocate(size);
    return result != 0 && WideCharToMultiByte(65001, 128, text, -1, result, size, 0, 0) == size ? result : 0;
}
int32 __KrtHostError() {
    uint32 error = GetLastError();
    if (error == 2 || error == 3) {
        return -2;
    }
    if (error == 80 || error == 183) {
        return -17;
    }
    if (error == 5 || error == 32 || error == 33) {
        return -13;
    }
    if (error == 8 || error == 14) {
        return -12;
    }
    if (error == 87) {
        return -22;
    }
    if (error == 145) {
        return -39;
    }
    if (error == 206) {
        return -36;
    }
    if (error == 995) {
        return -4;
    }
    return -5;
}
// Convert slash spelling to Win32 and use the extended path syntax after
// obtaining an absolute path. Drive and UNC roots keep their own semantics.
int64 __KrtHostPath(int64 path) {
    int64 wide = __KrtHostWide(path);
    if (wide == 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        uint16* input = (uint16*)wide;
        int64 i = 0;
        while (input[i] != 0) {
            if (input[i] == 47) {
                input[i] = 92;
            }
            i++;
        }
        if (i >= 4 && input[0] == 92 && input[1] == 92 && input[2] == 63 && input[3] == 92) {
            return wide;
        }
    }
    uint32 capacity = GetFullPathNameW(wide, 0, 0, 0);
    if (capacity == 0 || capacity > 1073741800) {
        return 0;
    }
    int64 absolute = __KrtHostAllocate((int64)capacity * 2);
    if (absolute == 0) {
        return 0;
    }
    uint32 count = GetFullPathNameW(wide, capacity, absolute, 0);
    if (count == 0 || count >= capacity) {
        return 0;
    }
    int64 result = __KrtHostAllocate(((int64)count + 9) * 2);
    if (result == 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        uint16* source = (uint16*)absolute;
        uint16* target = (uint16*)result;
        target[0] = 92;
        target[1] = 92;
        target[2] = 63;
        target[3] = 92;
        int64 position = 4;
        int64 start = 0;
        if (count >= 2 && source[0] == 92 && source[1] == 92) {
            target[4] = 85;
            target[5] = 78;
            target[6] = 67;
            target[7] = 92;
            position = 8;
            start = 2;
        }
        while (start <= count) {
            target[position] = source[start];
            position++;
            start++;
        }
    }
    return result;
}
int64 __KrtHostDisplayPath(int64 wide) {
    int64 utf8 = __KrtHostUtf8(wide);
    if (utf8 == 0) {
        return 0;
    }
    int64 start = 0;
    unsafe(using krt.mem;) {
        byte* data = (byte*)utf8;
        int64 size = __KrtHostLength(utf8);
        if (size >= 4 && data[0] == 92 && data[1] == 92 && data[2] == 63 && data[3] == 92) {
            start = 4;
            if (size >= 8 && data[4] == 85 && data[5] == 78 && data[6] == 67 && data[7] == 92) {
                data[6] = 47;
                start = 6;
            }
        }
        int64 i = start;
        while (data[i] != 0) {
            if (data[i] == 92) {
                data[i] = 47;
            }
            i++;
        }
    }
    return utf8 + start;
}
int64 __KrtHostOpen(int64 path, int32 flags, int32 mode) {
    int64 wide = __KrtHostPath(path);
    if (wide == 0) {
        return -22;
    }
    uint32 access = (flags & 3) == 0 ? 2147483648 : ((flags & 3) == 2 ? 3221225472 : 1073741824);
    uint32 creation = 3;
    if ((flags & 64) != 0) {
        creation = (flags & 128) != 0 ? 1 : ((flags & 512) != 0 ? 2 : 4);
    } else if ((flags & 512) != 0) {
        creation = 5;
    }
    int64 handle = CreateFileW(wide, access, 7, 0, creation, (flags & 65536) != 0 ? 33554432 : 128, 0);
    return handle == -1 ? (int64)__KrtHostError() : handle;
}
int64 __KrtHostDescriptor(int64 handle) {
    if (handle == 0) {
        return GetStdHandle((uint32) - 10);
    }
    if (handle == 1) {
        return GetStdHandle((uint32) - 11);
    }
    if (handle == 2) {
        return GetStdHandle((uint32) - 12);
    }
    return handle;
}
int64 __KrtHostRead(int64 handle, int64 data, int64 size) {
    if (size < 0) {
        return -22;
    }
    uint32 count = 0;
    uint32 request = (uint32)(size > 2147483647 ? 2147483647 : size);
    return ReadFile(__KrtHostDescriptor(handle), data, request, ref count, 0) != 0 ? (int64)count :
        (int64)__KrtHostError();
}
int64 __KrtHostWrite(int64 handle, int64 data, int64 size) {
    if (size < 0) {
        return -22;
    }
    uint32 count = 0;
    uint32 request = (uint32)(size > 2147483647 ? 2147483647 : size);
    return WriteFile(__KrtHostDescriptor(handle), data, request, ref count, 0) != 0 ? (int64)count :
        (int64)__KrtHostError();
}
int32 __KrtHostClose(int64 handle) {
    return CloseHandle(handle) != 0 ? 0 : __KrtHostError();
}
int32 __KrtHostFileMode(int64 path, bool follow) {
    int64 wide = __KrtHostPath(path);
    if (wide == 0) {
        return 0;
    }
    uint32 flags = GetFileAttributesW(wide);
    if (flags == (uint32)4294967295) {
        return 0;
    }
    if ((flags & 1024) != 0 && !follow) {
        return 40960;
    }
    if ((flags & 1024) != 0 && follow) {
        int64 handle = CreateFileW(wide, 128, 7, 0, 3, 33554432, 0);
        if (handle == -1) {
            return 0;
        }
        CloseHandle(handle);
    }
    return (flags & 16) != 0 ? 16877 : 33188;
}
int64 __KrtHostCanonical(int64 path, bool follow) {
    int64 wide = __KrtHostPath(path);
    if (wide == 0) {
        return 0;
    }
    if (follow) {
        int64 handle = CreateFileW(wide, 128, 7, 0, 3, 33554432, 0);
        if (handle != -1) {
            uint32 capacity = GetFinalPathNameByHandleW(handle, 0, 0, 0);
            if (capacity != 0 && capacity < 1073741800) {
                int64 result = __KrtHostAllocate(((int64)capacity + 1) * 2);
                uint32 count = GetFinalPathNameByHandleW(handle, result, (uint32)(capacity + 1), 0);
                CloseHandle(handle);
                if (count != 0 && count <= capacity) {
                    return __KrtHostDisplayPath(result);
                }
                return 0;
            }
            CloseHandle(handle);
        }
    }
    return __KrtHostDisplayPath(wide);
}
int64 __KrtHostCurrentDirectory(int64 buffer, int64 capacity) {
    uint32 size = GetCurrentDirectoryW(0, 0);
    if (size == 0 || size > 1073741800) {
        return -5;
    }
    int64 wide = __KrtHostAllocate((int64)size * 2);
    if (wide == 0 || GetCurrentDirectoryW(size, wide) == 0) {
        return -5;
    }
    int64 path = __KrtHostDisplayPath(wide);
    int64 length = __KrtHostLength(path);
    if (path == 0 || length >= capacity) {
        return -36;
    }
    unsafe(using krt.mem;) {
        int64 i = 0;
        while (i <= length) {
            ((byte*)buffer)[i] = ((byte*)path)[i];
            i++;
        }
    }
    return length + 1;
}
int64 __KrtHostReadLink(int64 path, int64 buffer, int64 capacity) {
    return -38;
}
int32 __KrtHostMkdir(int64 path, int32 mode) {
    int64 wide = __KrtHostPath(path);
    return wide == 0 ? -22 : (CreateDirectoryW(wide, 0) != 0 ? 0 : __KrtHostError());
}
int32 __KrtHostRemoveFile(int64 path) {
    int64 wide = __KrtHostPath(path);
    if (wide == 0) {
        return -22;
    }
    uint32 attr = GetFileAttributesW(wide);
    if (attr != (uint32)4294967295 && (attr & 16) != 0 && (attr & 1024) != 0) {
        return RemoveDirectoryW(wide) != 0 ? 0 : __KrtHostError();
    }
    return DeleteFileW(wide) != 0 ? 0 : __KrtHostError();
}
int32 __KrtHostRemoveDirectory(int64 path) {
    int64 wide = __KrtHostPath(path);
    return wide == 0 ? -22 : (RemoveDirectoryW(wide) != 0 ? 0 : __KrtHostError());
}
int32 __KrtHostChmod(int64 path, int32 mode) {
    return __KrtHostFileMode(path, false) != 0 ? 0 : -2;
}
int32 __KrtHostRename(int64 first, int64 second, bool replace) {
    int64 a = __KrtHostPath(first);
    int64 b = __KrtHostPath(second);
    return a == 0 || b == 0 ? -22 : (MoveFileExW(a, b, replace ? 9 : 8) != 0 ? 0 : __KrtHostError());
}
int64 __KrtHostProcessId() {
    return (int64)GetCurrentProcessId();
}
int64 __KrtHostDirectoryOpen(int64 directory) {
    int64 wide = __KrtHostPath(directory);
    if (wide == 0) {
        return -22;
    }
    int64 state = __KrtHostAllocate(624);
    if (state == 0) {
        return -12;
    }
    unsafe(using krt.mem;) {
        uint16* path = (uint16*)wide;
        int64 size = 0;
        while (path[size] != 0) {
            size++;
        }
        int64 pattern = __KrtHostAllocate((size + 3) * 2);
        if (pattern == 0) {
            return -12;
        }
        uint16* target = (uint16*)pattern;
        int64 i = 0;
        while (i < size) {
            target[i] = path[i];
            i++;
        }
        if (size == 0 || target[size - 1] != 92) {
            target[size] = 92;
            size++;
        }
        target[size] = 42;
        target[size + 1] = 0;
        int64 handle = FindFirstFileW(pattern, state + 16);
        if (handle == -1) {
            return (int64)__KrtHostError();
        }
        ((int64*)state)[0] = handle;
        ((int64*)state)[1] = 1;
        return state;
    }
}
// Emit the portable Linux-dirent-shaped name records expected by the driver;
// no Windows layout escapes this adapter. One record is emitted per call.
int64 __KrtHostDirectoryRead(int64 state, int64 buffer, int64 capacity) {
    if (state <= 0 || capacity < 20) {
        return -22;
    }
    unsafe(using krt.mem;) {
        int64* data = (int64*)state;
        if (data[1] == 0 && FindNextFileW(data[0], state + 16) == 0) {
            return GetLastError() == 18 ? 0 : (int64)__KrtHostError();
        }
        data[1] = 0;
        int32 size = WideCharToMultiByte(65001, 128, state + 60, -1, 0, 0, 0, 0);
        if (size <= 0 || size > 65515 || size > capacity - 19) {
            return -36;
        }
        int32 record = size + 19;
        byte* output = (byte*)buffer;
        int64 i = 0;
        while (i < 19) {
            output[i] = 0;
            i++;
        }
        output[16] = (byte)(record & 255);
        output[17] = (byte)(record >> 8);
        if (WideCharToMultiByte(65001, 128, state + 60, -1, buffer + 19, size, 0, 0) != size) {
            return -22;
        }
        return record;
    }
}
int32 __KrtHostDirectoryClose(int64 state) {
    unsafe(using krt.mem;) {
        return FindClose(((int64*)state)[0]) != 0 ? 0 : __KrtHostError();
    }
}
int64 __KrtHostMapFile(int64 path, ref int64 length) {
    length = 0;
    int64 file = __KrtHostOpen(path, 0, 0);
    if (file < 0) {
        return 0;
    }
    int64 size = 0;
    if (GetFileSizeEx(file, ref size) == 0 || size <= 0 || size > 4294967295) {
        CloseHandle(file);
        return 0;
    }
    int64 mapping = CreateFileMappingW(file, 0, 2, 0, 0, 0);
    CloseHandle(file);
    if (mapping == 0) {
        return 0;
    }
    int64 view = MapViewOfFile(mapping, 4, 0, 0, 0);
    CloseHandle(mapping);
    if (view != 0) {
        length = size;
    }
    return view;
}
void __KrtHostUnmapFile(int64 data, int64 length) {
    if (data != 0) {
        UnmapViewOfFile(data);
    }
}
int64 __KrtHostArguments() {
    int32 count = 0;
    int64 wide = CommandLineToArgvW(GetCommandLineW(), ref count);
    if (wide == 0 || count <= 0) {
        return 0;
    }
    int64 result = __KrtHostAllocate(16 + ((int64)count + 1) * 8);
    if (result == 0) {
        LocalFree(wide);
        return 0;
    }
    unsafe(using krt.mem;) {
        int64* state = (int64*)result;
        state[0] = count;
        state[1] = result + 16;
        int64* values = (int64*)wide;
        int64* output = (int64*)(result + 16);
        int32 index = 0;
        while (index < count) {
            output[index] = __KrtHostUtf8(values[index]);
            if (output[index] == 0) {
                LocalFree(wide);
                return 0;
            }
            index++;
        }
        output[count] = 0;
    }
    LocalFree(wide);
    return result;
}
int64 __KrtHostEnvironment() {
    int64 wide = GetEnvironmentStringsW();
    if (wide == 0) {
        return 0;
    }
    int64 units = 0;
    unsafe(using krt.mem;) {
        uint16* data = (uint16*)wide;
        while (data[units] != 0 || data[units + 1] != 0) {
            units++;
        }
        units += 2;
    }
    if (units > 2147483646) {
        FreeEnvironmentStringsW(wide);
        return 0;
    }
    int32 size = WideCharToMultiByte(65001, 128, wide, (int32)units, 0, 0, 0, 0);
    if (size <= 0) {
        FreeEnvironmentStringsW(wide);
        return 0;
    }
    int64 result = __KrtHostAllocate(size);
    bool ok = result != 0 && WideCharToMultiByte(65001, 128, wide, (int32)units, result, size, 0, 0) == size;
    FreeEnvironmentStringsW(wide);
    return ok ? result : 0;
}
int64 __KrtHostExecutable() {
    uint32 capacity = 512;
    while (capacity < 1073741800) {
        int64 data = __KrtHostAllocate((int64)capacity * 2);
        if (data == 0) {
            return 0;
        }
        uint32 size = GetModuleFileNameW(0, data, capacity);
        if (size == 0) {
            return 0;
        }
        if (size < capacity) {
            return __KrtHostDisplayPath(data);
        }
        capacity *= 2;
    }
    return 0;
}
int64 __KrtHostTemporaryDirectory() {
    uint32 size = GetTempPathW(0, 0);
    if (size == 0 || size > 1073741800) {
        return 0;
    }
    int64 data = __KrtHostAllocate(((int64)size + 1) * 2);
    if (data == 0 || GetTempPathW((uint32)(size + 1), data) == 0) {
        return 0;
    }
    return __KrtHostDisplayPath(data);
}
int64 __KrtHostFindExecutable(int64 name) {
    int64 wide = __KrtHostWide(name);
    if (wide == 0) {
        return 0;
    }
    uint32 size = SearchPathW(0, wide, 0, 0, 0, 0);
    if (size == 0 || size > 1073741800) {
        return 0;
    }
    int64 data = __KrtHostAllocate(((int64)size + 1) * 2);
    if (data == 0 || SearchPathW(0, wide, 0, (uint32)(size + 1), data, 0) == 0) {
        return 0;
    }
    return __KrtHostDisplayPath(data);
}
// Quote every argument using the documented CRT inverse: backslashes before
// a quote double, and trailing backslashes double before the closing quote.
int64 __KrtHostCommandLine(int64 arguments) {
    int64 count = 0;
    int64 capacity = 1;
    unsafe(using krt.mem;) {
        int64* list = (int64*)arguments;
        while (list[count] != 0) {
            int64 size = __KrtHostLength(list[count]);
            if (size > 1073741800 || capacity > 2147483646 - size * 2 - 3) {
                return 0;
            }
            capacity += size * 2 + 3;
            count++;
        }
        int64 text = __KrtHostAllocate(capacity);
        if (text == 0) {
            return 0;
        }
        byte* output = (byte*)text;
        int64 position = 0;
        int64 index = 0;
        while (index < count) {
            if (index != 0) {
                output[position] = 32;
                position++;
            }
            output[position] = 34;
            position++;
            byte* input = (byte*)list[index];
            int64 cursor = 0;
            int64 slashes = 0;
            while (input[cursor] != 0) {
                if (input[cursor] == 92) {
                    slashes++;
                    cursor++;
                    continue;
                }
                int64 copies = input[cursor] == 34 ? slashes * 2 + 1 : slashes;
                while (copies > 0) {
                    output[position] = 92;
                    position++;
                    copies--;
                }
                slashes = 0;
                output[position] = input[cursor];
                position++;
                cursor++;
            }
            while (slashes > 0) {
                output[position] = 92;
                output[position + 1] = 92;
                position += 2;
                slashes--;
            }
            output[position] = 34;
            position++;
            index++;
        }
        output[position] = 0;
        return __KrtHostWide(text);
    }
}
int64 __KrtHostProcessStart(int64 executable, int64 arguments, int64 log, bool inherit) {
    int64 application = __KrtHostPath(executable);
    int64 command = __KrtHostCommandLine(arguments);
    if (application == 0 || command == 0) {
        return -22;
    }
    unsafe(using krt.mem;) {
        int64* startup = stackalloc int64[13];
        int64* information = stackalloc int64[3];
        uint16* empty = stackalloc uint16[2];
        empty[0] = 0;
        empty[1] = 0;
        int64 i = 0;
        while (i < 13) {
            startup[i] = 0;
            i++;
        }
        i = 0;
        while (i < 3) {
            information[i] = 0;
            i++;
        }
        ((uint32*)startup)[0] = 104;
        int64 handle = 0;
        if (log != 0) {
            handle = __KrtHostOpen(log, 577, 384);
            if (handle < 0) {
                return handle;
            }
            if (SetHandleInformation(handle, 1, 1) == 0) {
                CloseHandle(handle);
                return -5;
            }
            ((uint32*)startup)[15] = 256;
            startup[10] = GetStdHandle((uint32) - 10);
            startup[11] = handle;
            startup[12] = handle;
        }
        int32 created =
            CreateProcessW(application, command, 0, 0, log != 0 ? 1 : 0, 1024, inherit ? 0 : (int64)empty, 0,
            (int64)startup, (int64)information);
        int32 error = created == 0 ? __KrtHostError() : 0;
        if (handle != 0) {
            CloseHandle(handle);
        }
        if (created == 0) {
            return error;
        }
        CloseHandle(information[1]);
        return information[0];
    }
}
int32 __KrtHostProcessWait(int64 process, bool block, ref int32 result) {
    uint32 waited = WaitForSingleObject(process, (uint32)(block ? 4294967295 : 0));
    if (waited == 258) {
        return 0;
    }
    if (waited != 0) {
        return __KrtHostError();
    }
    uint32 status = 0;
    if (GetExitCodeProcess(process, ref status) == 0) {
        return __KrtHostError();
    }
    result = (int32)status;
    return 1;
}
void __KrtHostProcessClose(int64 process) {
    if (process != 0) {
        CloseHandle(process);
    }
}
void __KrtHostProcessPause() {
    Sleep(1);
}

int64 __KrtHostThreadIdentity() {
    return (int64)GetCurrentThreadId();
}
void __KrtHostWaitAddress(int64 address, int64 expected) {
    WaitOnAddress(address, (int64) & expected, 8, (uint32)4294967295);
}
void __KrtHostWakeAddress(int64 address) {
    WakeByAddressAll(address);
}
int32 __KrtHostConfigureHeap(int64 path) {
    return -1;
}
