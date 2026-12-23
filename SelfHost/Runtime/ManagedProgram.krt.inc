namespace;
static int64 __KrtManagedTable;
static int64 __KrtManagedTableCapacity;
static int64 __KrtManagedRegistryCount;
static int64 __KrtManagedPool;
static int64 __KrtManagedPoolEnd;
static int64 __KrtManagedFreeNodes;
static int64 __KrtManagedGate;
static int64 __KrtManagedGateDepth;
static int64 __KrtManagedGateWaiters;
static int64 __KrtManagedSmallLists;
static int64 __KrtManagedFreeEdges;

// The registry is shared by all native modules. Nodes remain outside payloads,
// so legacy sixteen-byte allocation headers and arbitrary pinned addresses
// never require speculative reads before the supplied address.
// Every potentially sleeping acquisition registers before it rechecks the
// gate. Unlock publishes the free gate before inspecting this atomic count.
// A waiter which registers after that inspection observes the free gate;
// one already registered is either acquired or included in the wake decision.
void __KrtManagedWaiterAdd() {
    while (true) {
        int64 previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, 0, 0);
        if (previous < 0 || previous == 9223372036854775807) {
            throw (int32) - 2147483644;
        }
        if (__krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, previous, previous + 1) == previous) {
            return;
        }
    }
}
void __KrtManagedWaiterRemove() {
    while (true) {
        int64 previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, 0, 0);
        if (previous <= 0) {
            throw (int32) - 2147483644;
        }
        if (__krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, previous, previous - 1) == previous) {
            return;
        }
    }
}
void __KrtManagedEnterRegistry() {
    int64 tid = __KrtPlatformThreadId();
    while (true) {
        int64 previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGate, 0, tid);
        if (previous == 0) {
            __KrtManagedGateDepth = 1;
            return;
        }
        if (previous == tid) {
            __KrtManagedGateDepth = __KrtManagedGateDepth + 1;
            return;
        }
        __KrtManagedWaiterAdd();
        try {
            previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGate, 0, tid);
            if (previous == 0) {
                __KrtManagedGateDepth = 1;
                return;
            }
            if (previous == tid) {
                __KrtManagedGateDepth = __KrtManagedGateDepth + 1;
                return;
            }
            __KrtPlatformWait((int64) & __KrtManagedGate, previous);
        } finally {
            __KrtManagedWaiterRemove();
        }
    }
}
void __KrtManagedExitRegistry() {
    __KrtManagedGateDepth = __KrtManagedGateDepth - 1;
    if (__KrtManagedGateDepth == 0) {
        __krt_atomic_compare_exchange((int64) & __KrtManagedGate, __KrtPlatformThreadId(), 0);
        if (__krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, 0, 0) != 0) {
            __KrtPlatformWake((int64) & __KrtManagedGate);
        }
    }
}
// Internal paired callers use this identity only for this thread's held
// acquisition. They never publish it as an ownership credential or reuse it
// after a callback, collection, fork, or unlocked wait. Public wrappers above
// keep their original signatures and current-thread checks unchanged.
int64 __KrtManagedAcquireRegistryOwned() {
    int64 tid = __KrtPlatformThreadId();
    while (true) {
        int64 previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGate, 0, tid);
        if (previous == 0) {
            __KrtManagedGateDepth = 1;
            return tid;
        }
        if (previous == tid) {
            __KrtManagedGateDepth = __KrtManagedGateDepth + 1;
            return tid;
        }
        __KrtManagedWaiterAdd();
        try {
            previous = __krt_atomic_compare_exchange((int64) & __KrtManagedGate, 0, tid);
            if (previous == 0) {
                __KrtManagedGateDepth = 1;
                return tid;
            }
            if (previous == tid) {
                __KrtManagedGateDepth = __KrtManagedGateDepth + 1;
                return tid;
            }
            __KrtPlatformWait((int64) & __KrtManagedGate, previous);
        } finally {
            __KrtManagedWaiterRemove();
        }
    }
}
void __KrtManagedReleaseRegistryOwned(int64 token) {
    // Validate the held acquisition before changing the shared recursion depth.
    // Same-thread identity is established by the audited acquire/release pair;
    // this helper is not a substitute for the public current-thread wrapper.
    if (token <= 0 || __krt_atomic_compare_exchange((int64) & __KrtManagedGate, token, token) != token ||
        __KrtManagedGateDepth <= 0) {
        throw (int32) - 2147483644;
    }
    __KrtManagedGateDepth = __KrtManagedGateDepth - 1;
    if (__KrtManagedGateDepth == 0) {
        __krt_atomic_compare_exchange((int64) & __KrtManagedGate, token, 0);
        if (__krt_atomic_compare_exchange((int64) & __KrtManagedGateWaiters, 0, 0) != 0) {
            __KrtPlatformWake((int64) & __KrtManagedGate);
        }
    }
}
// Registry helpers execute with the registry held. Capacity is a positive
// power of two; invalid states never become a negative bucket subscript.
int64 __KrtManagedBucketForCapacity(int64 pointer, int64 capacity) {
    if (capacity <= 0 || (capacity & (capacity - 1)) != 0) {
        return -1;
    }
    return ((pointer >> 4) ^ (pointer >> 16)) & (capacity - 1);
}
int64 __KrtManagedBucket(int64 pointer) {
    return __KrtManagedBucketForCapacity(pointer, __KrtManagedTableCapacity);
}
// Grow only. The 2^30 bucket limit bounds one mapping to 8 GiB and every
// capacity/byte multiplication below fits positive int64. Hitting this limit
// leaves insertion available through the existing bucket chains.
bool __KrtManagedResize(int64 capacity) {
    if (capacity <= 0 || capacity > 1073741824 || capacity > 9223372036854775807 / 8 || (capacity & (capacity - 1)) !=
        0) {
        return false;
    }
    int64 previous = __KrtManagedTable;
    int64 previous_capacity = __KrtManagedTableCapacity;
    if (previous == 0) {
        if (previous_capacity != 0 || __KrtManagedRegistryCount != 0) {
            return false;
        }
    } else {
        if (previous_capacity <= 0 || previous_capacity > 1073741824 || (previous_capacity & (previous_capacity - 1)) !=
            0 || capacity <= previous_capacity) {
            return false;
        }
    }
    int64 table = __KrtPlatformMap(capacity * 8);
    if (table == 0) {
        return false;
    }
    unsafe(using krt.mem;) {
        int64* buckets = (int64*)table;
        int64 bucket = 0;
        while (bucket < capacity) {
            buckets[bucket] = 0;
            bucket++;
        }
        // No allocation, callback or throwing operation runs after the first
        // old link is rewritten. Rehash changes only the bucket-chain field;
        // waiter addresses and references from owner edges stay stable.
        if (previous != 0) {
            int64* old_buckets = (int64*)previous;
            bucket = 0;
            while (bucket < previous_capacity) {
                int64 entry = old_buckets[bucket];
                while (entry != 0) {
                    int64* node = (int64*)entry;
                    int64 next = node[7];
                    int64 target = __KrtManagedBucketForCapacity(node[0], capacity);
                    node[7] = buckets[target];
                    buckets[target] = entry;
                    entry = next;
                }
                bucket++;
            }
        }
    }
    __KrtManagedTable = table;
    __KrtManagedTableCapacity = capacity;
    if (previous != 0) {
        __KrtPlatformUnmap(previous, previous_capacity * 8);
    }
    return true;
}
int64 __KrtManagedFind(int64 pointer) {
    if (__KrtManagedTable == 0) {
        return 0;
    }
    int64 bucket = __KrtManagedBucketForCapacity(pointer, __KrtManagedTableCapacity);
    if (bucket < 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        int64 entry = ((int64*)__KrtManagedTable)[bucket];
        while (entry != 0) {
            int64* node = (int64*)entry;
            if (node[0] == pointer) {
                return entry;
            }
            entry = node[7];
        }
    }
    return 0;
}
int64 __KrtManagedContaining(int64 pointer) {
    int64 exact = __KrtManagedFind(pointer);
    if (exact != 0 || __KrtManagedTable == 0) {
        return exact;
    }
    if (__KrtManagedBucketForCapacity(0, __KrtManagedTableCapacity) < 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        int64* buckets = (int64*)__KrtManagedTable;
        int64 bucket = 0;
        while (bucket < __KrtManagedTableCapacity) {
            int64 entry = buckets[bucket];
            while (entry != 0) {
                int64* node = (int64*)entry;
                if (node[2] != 0 && pointer >= node[0] && pointer - node[0] < node[1]) {
                    return entry;
                }
                entry = node[7];
            }
            bucket++;
        }
    }
    return 0;
}
int64 __KrtManagedTakeMetadata() {
    if (__KrtManagedPool == 0 || __KrtManagedPoolEnd - __KrtManagedPool < 128) {
        int64 block = __KrtPlatformMapSlab();
        if (block == 0) {
            return 0;
        }
        __KrtManagedPool = block;
        __KrtManagedPoolEnd = block + 65536;
    }
    int64 entry = __KrtManagedPool;
    __KrtManagedPool += 128;
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        int32 index = 0;
        while (index < 16) {
            node[index] = 0;
            index++;
        }
    }
    return entry;
}
int64 __KrtManagedAdd(int64 pointer, int64 size, int64 mapping) {
    int64 known = __KrtManagedFind(pointer);
    if (known != 0) {
        return known;
    }
    if (__KrtManagedRegistryCount < 0 || __KrtManagedRegistryCount == 9223372036854775807) {
        return 0;
    }
    if (__KrtManagedTable != 0 &&
        (__KrtManagedTableCapacity > 1073741824 || __KrtManagedBucketForCapacity(0, __KrtManagedTableCapacity) < 0)) {
        return 0;
    }
    int64 entry = __KrtManagedFreeNodes;
    unsafe(using krt.mem;) {
        if (entry != 0) {
            __KrtManagedFreeNodes = ((int64*)entry)[7];
            int32 index = 0;
            while (index < 16) {
                ((int64*)entry)[index] = 0;
                index++;
            }
        } else {
            entry = __KrtManagedTakeMetadata();
            if (entry == 0) {
                return 0;
            }
        }
        // Reserve metadata before publishing the first table. Initial table
        // failure keeps capacity/count zero and retains the reserved node for
        // reuse, including when the reservation required a fresh metadata slab.
        if (__KrtManagedTable == 0) {
            if (!__KrtManagedResize(1024)) {
                ((int64*)entry)[7] = __KrtManagedFreeNodes;
                __KrtManagedFreeNodes = entry;
                return 0;
            }
        } else if (__KrtManagedTableCapacity <= 1073741824 / 2 && __KrtManagedTableCapacity <= 9223372036854775807 /
            2 && __KrtManagedRegistryCount >= __KrtManagedTableCapacity * 2) {
            // The next insertion would exceed load factor 2. A failed growth
            // keeps the old table usable and must not reject this insertion.
            __KrtManagedResize(__KrtManagedTableCapacity * 2);
        }
        int64* node = (int64*)entry;
        node[0] = pointer;
        node[1] = size;
        node[2] = mapping;
        int64 bucket = __KrtManagedBucketForCapacity(pointer, __KrtManagedTableCapacity);
        int64* table = (int64*)__KrtManagedTable;
        node[7] = table[bucket];
        table[bucket] = entry;
        __KrtManagedRegistryCount++;
        // Registry count includes foreign pin/monitor entries with mapping 0.
        // Payload statistics continue to count managed allocations only.
        if (mapping != 0) {
            __KrtGcLiveBytes += size;
            __KrtGcLiveObjects++;
        }
    }
    return entry;
}
void __KrtManagedRemove(int64 entry) {
    if (entry == 0 || __KrtManagedTable == 0) {
        return;
    }
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        int64 bucket = __KrtManagedBucketForCapacity(node[0], __KrtManagedTableCapacity);
        if (bucket < 0) {
            return;
        }
        int64* table = (int64*)__KrtManagedTable;
        int64 current = table[bucket];
        int64 previous = 0;
        while (current != 0) {
            int64* other = (int64*)current;
            if (current == entry) {
                if (previous == 0) {
                    table[bucket] = other[7];
                } else {
                    ((int64*)previous)[7] = other[7];
                }
                __KrtManagedRegistryCount--;
                if (node[2] != 0) {
                    __KrtGcLiveBytes -= node[1];
                    __KrtGcLiveObjects--;
                }
                node[0] = 0;
                node[2] = 0;
                node[7] = __KrtManagedFreeNodes;
                __KrtManagedFreeNodes = entry;
                return;
            }
            previous = current;
            current = other[7];
        }
    }
}
// Registry protocol 9. Capacities include the two-word header. The three
// ranges use disjoint indices 2..16, 17..76 and 77..104 in the shared table.
int64 __KrtManagedPoolCapacity(int64 bytes) {
    if (bytes <= 32) {
        return 32;
    }
    if (bytes <= 256) {
        return (bytes + 15) & -16;
    }
    if (bytes <= 4096) {
        return (bytes + 63) & -64;
    }
    return (bytes + 1023) & -1024;
}
int64 __KrtManagedPoolClass(int64 capacity) {
    if (capacity <= 256) {
        return capacity >> 4;
    }
    if (capacity <= 4096) {
        return 16 + ((capacity - 256) >> 6);
    }
    return 76 + ((capacity - 4096) >> 10);
}
int64 __KrtManagedSmallTake(int64 capacity) {
    if (__KrtManagedSmallLists == 0) {
        __KrtManagedSmallLists = __KrtPlatformMap(4096);
        if (__KrtManagedSmallLists == 0) {
            __KrtManagedSmallLists = 0;
            return 0;
        }
    }
    int64 index = __KrtManagedPoolClass(capacity);
    unsafe(using krt.mem;) {
        int64* lists = (int64*)__KrtManagedSmallLists;
        int64 raw = lists[index];
        if (raw == 0) {
            int64 page = __KrtPlatformMapSlab();
            if (page == 0) {
                return 0;
            }
            int64 cursor = page + capacity;
            // The tail may contain only part of a block for this size class.
            while (cursor <= page + 65536 - capacity) {
                ((int64*)cursor)[0] = lists[index];
                lists[index] = cursor;
                cursor += capacity;
            }
            return page;
        }
        lists[index] = ((int64*)raw)[0];
        return raw;
    }
}
void __KrtManagedSmallReturn(int64 raw, int64 capacity) {
    unsafe(using krt.mem;) {
        int64 index = __KrtManagedPoolClass(capacity);
        int64* lists = (int64*)__KrtManagedSmallLists;
        ((int64*)raw)[0] = lists[index];
        lists[index] = raw;
    }
}
int64 __KrtManagedAllocate(int64 count, int64 stride) {
    if (count < 0 || stride < 0) {
        return 0;
    }
    if (stride == 0) {
        stride = 1;
    }
    if (count > 9223372036854775791 / stride) {
        return 0;
    }
    int64 size = count * stride;
    int64 mapping = size + 16;
    int64 raw = 0;
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    if (__KrtGcNextBytes == 0) {
        __KrtGcNextBytes = 67108864;
    }
    bool collect = __KrtGcBusy == 0 && __KrtGcDisabled == 0 &&
        (__KrtGcLiveBytes >= __KrtGcNextBytes || size >= __KrtGcNextBytes - __KrtGcLiveBytes);
    if (collect) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        registry_token = 0;
        __KrtManagedCollect();
        registry_token = __KrtManagedAcquireRegistryOwned();
    }
    if (mapping <= 32768) {
        int64 capacity = __KrtManagedPoolCapacity(mapping);
        raw = __KrtManagedSmallTake(capacity);
        mapping = -capacity;
    } else {
        raw = __KrtPlatformMap(mapping);
        if (raw == 0) {
            raw = 0;
        }
    }
    if (raw == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        return 0;
    }
    int64 pointer = raw + 16;
    unsafe(using krt.mem;) {
        // The public header reports requested allocation bytes. Pool capacity
        // and mapping ownership remain in the registry, never in array metadata.
        int64* header = (int64*)raw;
        header[0] = count;
        header[1] = size + 16;
        int64 offset = 0;
        while (size - offset >= 8) {
            *(int64*)(pointer + offset) = 0;
            offset += 8;
        }
        byte* payload = (byte*)pointer;
        while (offset < size) {
            payload[offset] = 0;
            offset++;
        }
    }
    int64 node = __KrtManagedAdd(pointer, size, mapping);
    if (node == 0) {
        if (mapping < 0) {
            __KrtManagedSmallReturn(raw, -mapping);
        } else {
            __KrtPlatformUnmap(raw, mapping);
        }
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
    return node == 0 ? 0 : pointer;
}
// A cast from an external address to T[] must not read the two words
// preceding that address. Keep a small, GC-visible view instead. Raw
// address views have no declared length; a NUL-terminated string source
// (negative stride) records its byte length. The view owns only the
// descriptor and retains the caller's address across copies, parameters,
// field stores and returns.
int64 __KrtManagedArrayView(int64 address, int64 stride) {
    if (address <= 0 || stride == 0) {
        return 0;
    }
    bool text = stride < 0;
    if (text) {
        stride = -stride;
    }
    if (stride <= 0) {
        return 0;
    }
    int64 limit = (9223372036854775807 - address + 1) / stride;
    int64 length = 0;
    bool original = false;
    if (text) {
        unsafe(using krt.mem;) {
            byte* bytes = (byte*)address;
            while (bytes[length] != 0) {
                length++;
            }
        }
        length = length / stride;
    } else {
        int64 token = __KrtManagedAcquireRegistryOwned();
        int64 entry = __KrtManagedFind(address);
        unsafe(using krt.mem;) {
            if (entry != 0 && ((int64*)entry)[2] != 0) {
                limit = ((int64*)entry)[1] / stride;
                original = ((int64*)address)[-2] == limit;
            }
        }
        __KrtManagedReleaseRegistryOwned(token);
        if (original) {
            return address;
        }
    }
    int64 view = __KrtManagedAllocate(2, 8);
    if (view == 0) {
        return 0;
    }
    unsafe(using krt.mem;) {
        int64* words = (int64*)view;
        words[0] = address;
        words[1] = limit;
        words[-2] = length;
        words[-1] = -1;
    }
    return view;
}
int64 __KrtManagedArrayData(int64 array) {
    unsafe(using krt.mem;) {
        if (array != 0 && ((int64*)array)[-1] == -1) {
            return ((int64*)array)[0];
        }
    }
    return array;
}
void __KrtManagedReleaseNode(int64 entry) {
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        if (node[4] != 0 || node[5] != 0 || node[9] != 0 || node[14] != 0) {
            return;
        }
        __KrtManagedReleaseOwnerPins(entry);
        int64 pointer = node[0];
        int64 mapping = node[2];
        if (mapping > 0) {
            __KrtPlatformUnmap(pointer - 16, mapping);
        } else if (mapping < 0) {
            __KrtManagedSmallReturn(pointer - 16, -mapping);
        }
        __KrtManagedRemove(entry);
    }
}
void __KrtManagedFree(int64 pointer) {
    if (pointer == 0) {
        return;
    }
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 entry = __KrtManagedContaining(pointer);
    if (entry == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        registry_token = 0;
        unsafe(using krt.mem;) {
            int64 mapping = ((int64*)pointer)[-1];
            if (mapping > 0) {
                __KrtPlatformUnmap(pointer - 16, mapping);
            }
        }
        return;
    }
    int64 callback = 0;
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        if (node[8] != 0) {
            __KrtManagedReleaseRegistryOwned(registry_token);
            registry_token = 0;
            return;
        }
        node[8] = 1;
        node[14]++;
        callback = node[3];
        node[3] = 0;
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
    registry_token = 0;
    try {
        if (callback != 0) {
            unsafe(using krt.mem;) {
                fn(int64)->void finalize = (fn(int64)->void)callback;
                finalize(pointer);
            }
        }
    } finally {
        try {
            __KrtManagedReleaseCallback(callback);
        } finally {
            int64 cleanup_token = __KrtManagedAcquireRegistryOwned();
            unsafe(using krt.mem;) {
                ((int64*)entry)[14]--;
            }
            __KrtManagedReleaseNode(entry);
            __KrtManagedReleaseRegistryOwned(cleanup_token);
        }
    }
}
void __KrtManagedCellRetain(int64 cell) {
    unsafe(using krt.mem;) {
        while (true) {
            int64 previous = ((int64*)cell)[0];
            if (__krt_atomic_compare_exchange(cell, previous, previous + 1) == previous) {
                return;
            }
        }
    }
}
int64 __KrtManagedCellRelease(int64 cell) {
    unsafe(using krt.mem;) {
        while (true) {
            int64 previous = ((int64*)cell)[0];
            if (previous <= 0) {
                throw (int32) - 2147483644;
            }
            if (__krt_atomic_compare_exchange(cell, previous, previous - 1) == previous) {
                return previous - 1;
            }
        }
    }
}
int64 __KrtManagedCloneCallback(int64 callback) {
    if (callback >= 0) {
        return callback;
    }
    unsafe(using krt.mem;) {
        int64 descriptor = callback & 9223372036854775807;
        int64* source = (int64*)descriptor;
        int64 environment = source[1];
        int64 count = environment == 0 ? 0 : ((int64*)environment)[-2];
        if (count < 0 || count > 1152921504606846973) {
            return 0;
        }
        int64 cloned_environment = count == 0 ? 0 : __KrtManagedAllocate(count, 8);
        if (count > 0 && cloned_environment == 0) {
            return 0;
        }
        int64 cloned = __KrtManagedAllocate(16, 1);
        if (cloned == 0) {
            __KrtManagedFree(cloned_environment);
            return 0;
        }
        int64 index = 0;
        while (index < count) {
            int64 cell = ((int64*)environment)[index];
            ((int64*)cloned_environment)[index] = cell;
            if (cell != 0) {
                __KrtManagedCellRetain(cell);
            }
            index++;
        }
        ((int64*)cloned)[0] = source[0];
        ((int64*)cloned)[1] = cloned_environment;
        return cloned | (-9223372036854775807 - 1);
    }
}
void __KrtManagedReleaseCallback(int64 callback) {
    if (callback >= 0) {
        return;
    }
    unsafe(using krt.mem;) {
        int64 descriptor = callback & 9223372036854775807;
        int64 environment = ((int64*)descriptor)[1];
        if (environment != 0) {
            int64 count = ((int64*)environment)[-2];
            int64 index = 0;
            while (index < count) {
                int64 cell = ((int64*)environment)[index];
                if (cell != 0) {
                    if (__KrtManagedCellRelease(cell) == 0) {
                        __KrtManagedFree(cell);
                    }
                }
                index++;
            }
            __KrtManagedFree(environment);
        }
        __KrtManagedFree(descriptor);
    }
}
void __KrtManagedRegisterFinalizer(int64 pointer, fn(int64)->void callback) {
    if (pointer == 0) {
        return;
    }
    __KrtManagedEnterRegistry();
    int64 entry = __KrtManagedFind(pointer);
    if (entry == 0) {
        unsafe(using krt.mem;) {
            entry = __KrtManagedAdd(pointer, ((int64*)pointer)[-2], ((int64*)pointer)[-1]);
        }
    }
    if (entry == 0) {
        __KrtManagedExitRegistry();
        throw (int32) - 2147483644;
    }
    int64 retained = __KrtManagedCloneCallback((int64)callback);
    if (retained == 0 && (int64)callback != 0) {
        __KrtManagedExitRegistry();
        throw (int32) - 2147483644;
    }
    int64 previous = 0;
    unsafe(using krt.mem;) {
        previous = ((int64*)entry)[3];
        ((int64*)entry)[3] = retained;
    }
    __KrtManagedExitRegistry();
    __KrtManagedReleaseCallback(previous);
}
void __KrtManagedClosureFinalizer(int64 descriptor) {
    if (descriptor == 0) {
        return;
    }
    unsafe(using krt.mem;) {
        int64 environment = ((int64*)descriptor)[1];
        ((int64*)descriptor)[1] = 0;
        if (environment == 0) {
            return;
        }
        int64 count = ((int64*)environment)[-2];
        int64 index = 0;
        while (index < count) {
            int64 cell = ((int64*)environment)[index];
            ((int64*)environment)[index] = 0;
            if (cell != 0 && __KrtManagedCellRelease(cell) == 0) {
                __KrtManagedFree(cell);
            }
            index++;
        }
        __KrtManagedFree(environment);
    }
}
void __KrtManagedMonitorEnter(int64 pointer) {
    if (pointer == 0) {
        throw (int32) - 2147483644;
    }
    int64 tid = __KrtPlatformThreadId();
    while (true) {
        int64 registry_token = __KrtManagedAcquireRegistryOwned();
        int64 entry = __KrtManagedFind(pointer);
        if (entry == 0) {
            entry = __KrtManagedAdd(pointer, 0, 0);
        }
        if (entry == 0) {
            __KrtManagedReleaseRegistryOwned(registry_token);
            registry_token = 0;
            throw (int32) - 2147483644;
        }
        int64 wait_address = entry + 40;
        int64 owner = 0;
        unsafe(using krt.mem;) {
            int64* node = (int64*)entry;
            owner = node[5];
            if (owner == 0 || owner == tid) {
                node[5] = tid;
                node[6] = node[6] + 1;
                __KrtManagedReleaseRegistryOwned(registry_token);
                registry_token = 0;
                return;
            }
            node[9] = node[9] + 1;
        }
        __KrtManagedReleaseRegistryOwned(registry_token);
        registry_token = 0;
        __KrtPlatformWait(wait_address, owner);
        int64 cleanup_token = __KrtManagedAcquireRegistryOwned();
        unsafe(using krt.mem;) {
            ((int64*)entry)[9] = ((int64*)entry)[9] - 1;
        }
        __KrtManagedReleaseRegistryOwned(cleanup_token);
    }
}
void __KrtManagedMonitorExit(int64 pointer) {
    int64 tid = __KrtPlatformThreadId();
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 entry = __KrtManagedFind(pointer);
    if (entry == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        if (node[5] != tid || node[6] <= 0) {
            __KrtManagedReleaseRegistryOwned(registry_token);
            throw (int32) - 2147483644;
        }
        node[6] = node[6] - 1;
        if (node[6] == 0) {
            node[5] = 0;
            __KrtPlatformWake(entry + 40);
            if (node[9] == 0 && (node[8] != 0 || node[2] == 0)) {
                __KrtManagedReleaseNode(entry);
            }
        }
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
}
void __KrtManagedPin(int64 pointer) {
    if (pointer == 0) {
        return;
    }
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 entry = __KrtManagedContaining(pointer);
    if (entry == 0) {
        entry = __KrtManagedAdd(pointer, 0, 0);
    }
    if (entry == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    unsafe(using krt.mem;) {
        ((int64*)entry)[4] = ((int64*)entry)[4] + 1;
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
}
void __KrtManagedUnpin(int64 pointer) {
    if (pointer == 0) {
        return;
    }
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 entry = __KrtManagedContaining(pointer);
    if (entry == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    unsafe(using krt.mem;) {
        int64* node = (int64*)entry;
        if (node[4] <= 0) {
            __KrtManagedReleaseRegistryOwned(registry_token);
            throw (int32) - 2147483644;
        }
        node[4] = node[4] - 1;
        if (node[8] != 0 || node[2] == 0) {
            __KrtManagedReleaseNode(entry);
        }
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
}

// A pin held by an async activation is an edge from that activation, rather
// than a permanent root. External pins remain roots until explicitly released.
void __KrtManagedOwnerPin(int64 pointer, int64 owner) {
    if (pointer == 0) {
        return;
    }
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 activation = __KrtManagedContaining(owner);
    int64 target = __KrtManagedContaining(pointer);
    if (activation == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    if (target == 0) {
        target = __KrtManagedAdd(pointer, 0, 0);
    }
    if (target == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    unsafe(using krt.mem;) {
        int64* node = (int64*)activation;
        int64 edge = node[13];
        while (edge != 0 && ((int64*)edge)[0] != target) {
            edge = ((int64*)edge)[2];
        }
        if (edge == 0) {
            edge = __KrtManagedFreeEdges;
            if (edge != 0) {
                __KrtManagedFreeEdges = ((int64*)edge)[2];
            } else {
                edge = __KrtManagedTakeMetadata();
            }
            if (edge == 0) {
                __KrtManagedReleaseRegistryOwned(registry_token);
                throw (int32) - 2147483644;
            }
            int64* link = (int64*)edge;
            link[0] = target;
            link[1] = 0;
            link[2] = node[13];
            node[13] = edge;
        }
        ((int64*)edge)[1]++;
        ((int64*)target)[4]++;
        ((int64*)target)[12]++;
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
}
void __KrtManagedOwnerUnpin(int64 pointer, int64 owner) {
    if (pointer == 0) {
        return;
    }
    int64 registry_token = __KrtManagedAcquireRegistryOwned();
    int64 activation = __KrtManagedContaining(owner);
    int64 target = __KrtManagedContaining(pointer);
    if (activation == 0 || target == 0) {
        __KrtManagedReleaseRegistryOwned(registry_token);
        throw (int32) - 2147483644;
    }
    unsafe(using krt.mem;) {
        int64* node = (int64*)activation;
        int64 edge = node[13];
        int64 previous = 0;
        while (edge != 0 && ((int64*)edge)[0] != target) {
            previous = edge;
            edge = ((int64*)edge)[2];
        }
        if (edge == 0 || ((int64*)edge)[1] <= 0) {
            __KrtManagedReleaseRegistryOwned(registry_token);
            throw (int32) - 2147483644;
        }
        int64* link = (int64*)edge;
        link[1]--;
        ((int64*)target)[4]--;
        ((int64*)target)[12]--;
        if (link[1] == 0) {
            if (previous == 0) {
                node[13] = link[2];
            } else {
                ((int64*)previous)[2] = link[2];
            }
            link[2] = __KrtManagedFreeEdges;
            __KrtManagedFreeEdges = edge;
        }
        if (((int64*)target)[8] != 0 || ((int64*)target)[2] == 0) {
            __KrtManagedReleaseNode(target);
        }
    }
    __KrtManagedReleaseRegistryOwned(registry_token);
}
void __KrtManagedReleaseOwnerPins(int64 activation) {
    unsafe(using krt.mem;) {
        int64* node = (int64*)activation;
        int64 edge = node[13];
        node[13] = 0;
        while (edge != 0) {
            int64* link = (int64*)edge;
            int64 next = link[2];
            int64 target = link[0];
            ((int64*)target)[4] -= link[1];
            ((int64*)target)[12] -= link[1];
            link[2] = __KrtManagedFreeEdges;
            __KrtManagedFreeEdges = edge;
            if (target != activation && (((int64*)target)[8] != 0 || ((int64*)target)[2] == 0)) {
                __KrtManagedReleaseNode(target);
            }
            edge = next;
        }
    }
}

string __KrtManagedConcat(string left, string right) {
    int64 left_size = left == null ? 0 : left.Length;
    int64 right_size = right == null ? 0 : right.Length;
    if (left_size > 9223372036854775806 - right_size) {
        return null;
    }
    int64 pointer = __KrtManagedAllocate(left_size + right_size + 1, 1);
    if (pointer == 0) {
        return null;
    }
    unsafe(using krt.mem;) {
        byte* bytes = (byte*)pointer;
        byte* first = (byte*)(int64)left;
        byte* second = (byte*)(int64)right;
        int64 index = 0;
        while (index < left_size) {
            bytes[index] = first[index];
            index++;
        }
        index = 0;
        while (index < right_size) {
            bytes[left_size + index] = second[index];
            index++;
        }
        bytes[left_size + right_size] = 0;
    }
    return (string)pointer;
}
