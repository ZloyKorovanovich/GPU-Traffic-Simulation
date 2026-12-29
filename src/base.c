#include "base.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

const void* asset_data(const char* name, u64* size) {
    HRSRC resource = FindResourceA(NULL, name, RT_RCDATA);
    if(!resource) {
        fatal(name);
    }
    *size = SizeofResource(NULL, resource);
    return LockResource(LoadResource(NULL, resource));
}

void fatal(const char* message) {
    fprintf(stderr, ":! %s\n", message);
    exit(EXIT_FAILURE);
}

void* mem_alloc(size_t count, size_t size) {
    void* memory = calloc(count, size);
    if(!memory) {
        fatal("out of host memory");
    }
    return memory;
}

void* file_read(const char* path, u64* size) {
    FILE* file = fopen(path, "rb");
    if(file == NULL) {
        fprintf(stderr, ":! cannot open %s\n", path);
        return NULL;
    }
    if(fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long length = ftell(file);
    if(length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    void* data = mem_alloc((size_t)length + 1, 1);
    if(fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    ((u8*)data)[length] = 0;
    *size = (u64)length;
    return data;
}
