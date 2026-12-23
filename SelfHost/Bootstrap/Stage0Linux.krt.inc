// Stage 1 is single-threaded. Each fork inherits a private copy of these bins.
// The C seed normally spends a page per object. Carve small allocations from
// 64 KiB slabs, retaining its two-word header and 16-byte payload alignment.
// The first word holds the class tag or array length, the second the byte size.
static int64 __KrtSeedBins;

int64 __krt_seed_allocate(int64 size) {
    if (size < 0 || size > 9223372036854775791) {
        return 0;
    }
    int64 total = size + 16;
    int64 block = 0;
    unsafe(using krt.mem;) {
        if (total > 4096) {
            block = __krt_platform_map(total);
            if (block == 0) {
                return 0;
            }
        } else {
            if (__KrtSeedBins == 0) {
                __KrtSeedBins = __krt_platform_map(4096);
                if (__KrtSeedBins == 0) {
                    return 0;
                }
            }
            int64* bins = (int64*)__KrtSeedBins;
            // AST nodes dominate this heap. Use the nearest 16-byte size
            // instead of rounding every node up to the next power of two.
            int64 bucket = (total + 15) >> 4;
            if (bucket < 2) {
                bucket = 2;
            }
            int64 width = bucket * 16;
            if (bins[bucket] == 0) {
                int64 slab = __KrtPlatformMapSlab();
                if (slab == 0) {
                    return 0;
                }
                int64 end = slab + 65536;
                int64 cursor = slab;
                while (cursor + width * 2 <= end) {
                    ((int64*)cursor)[0] = cursor + width;
                    cursor = cursor + width;
                }
                bins[bucket] = slab;
            }
            block = bins[bucket];
            bins[bucket] = ((int64*)block)[0];
            // Reused objects must be as clean as a fresh anonymous mapping.
            int64* words = (int64*)block;
            int32 i = 2;
            while (i * 8 < total) {
                words[i] = 0;
                i++;
            }
            words[0] = 0;
        }
        ((int64*)block)[1] = total;
        return block + 16;
    }
}

void __krt_seed_release(int64 pointer) {
    if (pointer == 0) {
        return;
    }
    unsafe(using krt.mem;) {
        int64 block = pointer - 16;
        int64 total = ((int64*)block)[1];
        if (total > 4096) {
            __krt_platform_unmap(block, total);
            return;
        }
        int64* bins = (int64*)__KrtSeedBins;
        int64 bucket = (total + 15) >> 4;
        if (bucket < 2) {
            bucket = 2;
        }
        ((int64*)block)[0] = bins[bucket];
        bins[bucket] = block;
    }
}
