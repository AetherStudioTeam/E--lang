namespace;
static int64 __KrtForeignCallbacks;
int64 __KrtForeignCreate(int64 callable, int64 adapter) {
    if (callable == 0 || adapter == 0) {
        return 0;
    }
    int64 retained = __KrtManagedCloneCallback(callable);
    if (retained == 0) {
        return 0;
    }
    int64 context = __KrtManagedAllocate(8, 8);
    if (context == 0) {
        __KrtManagedReleaseCallback(retained);
        return 0;
    }
    int64 page = __KrtPlatformMap(4096);
    if (page == 0) {
        __KrtManagedFree(context);
        __KrtManagedReleaseCallback(retained);
        return 0;
    }
    unsafe(using krt.mem;) {
        int64* state = (int64*)context;
        int32 index = 0;
        while (index < 8) {
            state[index] = 0;
            index++;
        }
        state[0] = retained;
        state[1] = page;
        byte* code = (byte*)page;
        code[0] = 73;
        code[1] = 186;
        ((int64*)(page + 2))[0] = context;
        code[10] = 73;
        code[11] = 187;
        ((int64*)(page + 12))[0] = adapter;
        code[20] = 65;
        code[21] = 255;
        code[22] = 227;
    }
    if (__KrtPlatformExecutable(page, 4096) != 0) {
        __KrtPlatformUnmap(page, 4096);
        __KrtManagedFree(context);
        __KrtManagedReleaseCallback(retained);
        return 0;
    }
    __KrtManagedPin(context);
    if (retained < 0) {
        unsafe(using krt.mem;) {
            int64 descriptor = retained & 9223372036854775807;
            __KrtManagedPin(descriptor);
            int64 environment = ((int64*)descriptor)[1];
            if (environment != 0) {
                __KrtManagedPin(environment);
            }
        }
    }
    __KrtManagedEnterRegistry();
    unsafe(using krt.mem;) {
        ((int64*)context)[6] = __KrtForeignCallbacks;
        __KrtForeignCallbacks = context;
    }
    __KrtManagedExitRegistry();
    return page;
}
int64 __KrtForeignFind(int64 pointer) {
    int64 context = __KrtForeignCallbacks;
    unsafe(using krt.mem;) {
        while (context != 0) {
            int64* state = (int64*)context;
            if (state[1] == pointer) {
                return context;
            }
            context = state[6];
        }
    }
    return 0;
}
void __KrtForeignRelease(int64 pointer) {
    if (pointer == 0) {
        return;
    }
    __KrtManagedEnterRegistry();
    int64 context = __KrtForeignFind(pointer);
    if (context == 0) {
        __KrtManagedExitRegistry();
        throw (int32) - 2147483644;
    }
    int64 retained = 0;
    unsafe(using krt.mem;) {
        int64* state = (int64*)context;
        if (state[4] != 0) {
            __KrtManagedExitRegistry();
            throw (int32) - 2147483644;
        }
        retained = state[0];
        __KrtForeignDisposeError(state[2], state[3]);
        state[2] = 0;
        state[3] = 0;
        int64 previous = 0;
        int64 current = __KrtForeignCallbacks;
        while (current != context) {
            previous = current;
            current = ((int64*)current)[6];
        }
        if (previous == 0) {
            __KrtForeignCallbacks = state[6];
        } else {
            ((int64*)previous)[6] = state[6];
        }
    }
    __KrtManagedExitRegistry();
    __KrtPlatformUnmap(pointer, 4096);
    if (retained < 0) {
        unsafe(using krt.mem;) {
            int64 descriptor = retained & 9223372036854775807;
            int64 environment = ((int64*)descriptor)[1];
            if (environment != 0) {
                __KrtManagedUnpin(environment);
            }
            __KrtManagedUnpin(descriptor);
        }
    }
    __KrtManagedReleaseCallback(retained);
    __KrtManagedUnpin(context);
    __KrtManagedFree(context);
}
int64 __KrtForeignError(int64 pointer) {
    __KrtManagedEnterRegistry();
    int64 context = __KrtForeignFind(pointer);
    if (context == 0) {
        __KrtManagedExitRegistry();
        return 0;
    }
    int64 value = 0;
    unsafe(using krt.mem;) {
        value = ((int64*)context)[2];
    }
    __KrtManagedExitRegistry();
    return value;
}
int64 __KrtForeignErrorType(int64 pointer) {
    __KrtManagedEnterRegistry();
    int64 context = __KrtForeignFind(pointer);
    if (context == 0) {
        __KrtManagedExitRegistry();
        return 0;
    }
    int64 value = 0;
    unsafe(using krt.mem;) {
        value = ((int64*)context)[3];
    }
    __KrtManagedExitRegistry();
    return value;
}
void __KrtForeignClearError(int64 pointer) {
    __KrtManagedEnterRegistry();
    int64 context = __KrtForeignFind(pointer);
    if (context != 0) {
        unsafe(using krt.mem;) {
            __KrtForeignDisposeError(((int64*)context)[2], ((int64*)context)[3]);
            ((int64*)context)[2] = 0;
            ((int64*)context)[3] = 0;
        }
    }
    __KrtManagedExitRegistry();
}
void __KrtForeignSetError(int64 context, int64 value, int64 type) {
    __KrtManagedEnterRegistry();
    unsafe(using krt.mem;) {
        if (((int64*)context)[2] != value) {
            __KrtForeignDisposeError(((int64*)context)[2], ((int64*)context)[3]);
        }
        ((int64*)context)[2] = value;
        ((int64*)context)[3] = type;
    }
    __KrtManagedExitRegistry();
}
void __KrtForeignExportSetError(int64 value, int64 type) {
    __KrtManagedEnterRegistry();
    int64 record = __KrtGcThread(__KrtPlatformThreadId());
    if (record != 0) {
        unsafe(using krt.mem;) {
            if (((int64*)(record + 256))[0] != value) {
                __KrtForeignDisposeError(((int64*)(record + 256))[0], ((int64*)(record + 264))[0]);
            }
            ((int64*)(record + 256))[0] = value;
            ((int64*)(record + 264))[0] = type;
        }
    }
    __KrtManagedExitRegistry();
}
int64 __KrtForeignExportError() {
    __KrtManagedEnterRegistry();
    int64 record = __KrtManagedThreadState();
    int64 value = 0;
    if (record != 0) {
        unsafe(using krt.mem;) {
            value = ((int64*)(record + 256))[0];
        }
    }
    __KrtManagedExitRegistry();
    return value;
}
int64 __KrtForeignExportErrorType() {
    __KrtManagedEnterRegistry();
    int64 record = __KrtManagedThreadState();
    int64 value = 0;
    if (record != 0) {
        unsafe(using krt.mem;) {
            value = ((int64*)(record + 264))[0];
        }
    }
    __KrtManagedExitRegistry();
    return value;
}
void __KrtForeignExportClearError() {
    __KrtManagedEnterRegistry();
    int64 record = __KrtManagedThreadState();
    if (record != 0) {
        unsafe(using krt.mem;) {
            __KrtForeignDisposeError(((int64*)(record + 256))[0], ((int64*)(record + 264))[0]);
            ((int64*)(record + 256))[0] = 0;
            ((int64*)(record + 264))[0] = 0;
        }
    }
    __KrtManagedExitRegistry();
}
void __KrtForeignDisposeError(int64 value, int64 type) {
    if (value != 0 && type < 0 && (type & 2) != 0) {
        __KrtManagedFree(value);
    }
}
