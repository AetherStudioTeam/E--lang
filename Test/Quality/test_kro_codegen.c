#include "Compiler/Backend/Kro/X86/KroCodegen.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char* read_file(const char* path, size_t* size) {
    FILE* file = fopen(path, "rb");
    assert(file);
    assert(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length > 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    unsigned char* data = (unsigned char*)malloc((size_t)length);
    assert(data);
    assert(fread(data, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    *size = (size_t)length;
    return data;
}

static int contains_bytes(const unsigned char* data, size_t size, const unsigned char* pattern, size_t count) {
    if (count > size) {
        return 0;
    }
    for (size_t i = 0; i + count <= size; i++) {
        if (memcmp(data + i, pattern, count) == 0) {
            return 1;
        }
    }
    return 0;
}

static void check_float32_remainder_rounds(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = KrtIrFunctionCreate(builder, "Remainder", NULL, 0, TOKEN_FLOAT64);
    assert(func);
    KrtIrFunctionSetEntry(builder, func);
    KrtIRValue lhs = KrtIrImmF(builder, 1e30);
    lhs.value_type = TOKEN_FLOAT32;
    KrtIRValue rhs = KrtIrImmF(builder, 3.0);
    rhs.value_type = TOKEN_FLOAT32;
    KrtIRValue result = KrtIrFloatBinary(builder, KRT_IR_FMOD, lhs, rhs);
    KrtIrReturn(builder, result);
    assert(KrtKrtGenerate(NULL, path, builder->module));
    size_t size = 0;
    unsigned char* data = read_file(path, &size);
    static const unsigned char fprem[] = {0xD9, 0xF8, 0xDF, 0xE0};
    static const unsigned char to_single[] = {0xF2, 0x0F, 0x5A, 0xC0};
    static const unsigned char to_double[] = {0xF3, 0x0F, 0x5A, 0xC0};
    assert(contains_bytes(data, size, fprem, sizeof(fprem)));
    assert(contains_bytes(data, size, to_single, sizeof(to_single)));
    assert(contains_bytes(data, size, to_double, sizeof(to_double)));
    free(data);
    remove(path);
    KrtIrBuilderDestroy(builder);
}

static void check_null_function_name_rejected(const char* path) {
    KrtIRBuilder* builder = KrtIrBuilderCreate();
    assert(builder);
    KrtIRFunction* func = KrtIrFunctionCreate(builder, "Nameless", NULL, 0, TOKEN_INT32);
    assert(func);
    KrtIrFunctionSetEntry(builder, func);
    KrtIrReturn(builder, KrtIrImm(builder, 0));
    char* name = func->name;
    func->name = NULL;
    assert(!KrtKrtGenerate(NULL, path, builder->module));
    func->name = name;
    remove(path);
    KrtIrBuilderDestroy(builder);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    char path[512];
    snprintf(path, sizeof(path), "%s/remainder.kro", argv[1]);
    check_float32_remainder_rounds(path);
    snprintf(path, sizeof(path), "%s/nameless.kro", argv[1]);
    check_null_function_name_rejected(path);
    printf("KRO codegen regression checks passed\n");
    return 0;
}
