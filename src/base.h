#ifndef _BASE_INCLUDED
#define _BASE_INCLUDED

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <assert.h>
#include <tracy/TracyC.h>

typedef uint8_t  u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  i32;
typedef int      b32;
typedef float    f32;
typedef double   f64;
typedef struct {
    f32 x, y;
} Vec2;

#define TRUE                      (1)
#define FALSE                     (0)
#ifdef TRAFFIC_RELEASE
#define TRAFFIC_PROFILING         FALSE
#else
#define TRAFFIC_PROFILING         TRUE
#endif
#define U32_MAX                   UINT32_MAX
#define MB                        (1024llu * 1024llu)
#define ARRAY_SIZE(a)             (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b)                 ((a) < (b) ? (a) : (b))
#define MAX(a, b)                 ((a) > (b) ? (a) : (b))
#define ALIGN(p, a)               (((p) + (a) - 1) & ~((a) - 1))
#define STATIC_ASSERT(name, expr) typedef char static_assert_##name[(expr) ? 1 : -1]

void* file_read(const char* path, u64* size);
const void* asset_data(const char* name, u64* size);
void* mem_alloc(size_t count, size_t size);
void  fatal(const char* message);

#endif
