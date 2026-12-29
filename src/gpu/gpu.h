#ifndef _GPU_INCLUDED
#define _GPU_INCLUDED

/* A single graphics/compute/present queue. All buffer resources are addresses.
   Allocations and pipelines live until gpu_terminate.
   gpu_memcopy submits synchronously. gpu_cmd_update records inline. */
#include "../base.h"

#define GPU_VERTEX_SHADER_ENTRY   "vs_main"
#define GPU_FRAGMENT_SHADER_ENTRY "fs_main"
#define GPU_COMPUTE_SHADER_ENTRY  "cs_main"

typedef enum {
    GPU_RESULT_SUCCESS,
    GPU_RESULT_SKIP
} GpuResult;

typedef enum {
    GPU_PROFILE_SIMULATION,
    GPU_PROFILE_ROADS,
    GPU_PROFILE_CARS,
    GPU_PROFILE_INDEX,
    GPU_PROFILE_REQUESTS
} GpuProfileZone;

typedef enum {
    GPU_TIME_START,
    GPU_TIME_KEYS,
    GPU_TIME_RADIX_COUNT,
    GPU_TIME_SCAN,
    GPU_TIME_ADD,
    GPU_TIME_SCATTER,
    GPU_TIME_CLEAR_RANGES,
    GPU_TIME_RANGES,
    GPU_TIME_CLEAR_REQUESTS,
    GPU_TIME_REQUESTS,
    GPU_TIME_MOVE,
    GPU_TIME_ROADS,
    GPU_TIME_LINES,
    GPU_TIME_CARS,
    GPU_TIME_HUD,
    GPU_TIME_SLOTS
} GpuTime;

typedef struct {
    f64 fence, acquire, setup, submit, present;
    f64 ms[GPU_TIME_SLOTS];
    b32 timestamps;
} GpuTimings;

typedef enum {
    GPU_CONFIG_DEBUG = 0x1,
    GPU_CONFIG_VSYNC = 0x2,
    GPU_CONFIG_HIDDEN = 0x4
} GpuConfigFlags;

typedef enum {
    GPU_PIPELINE_FLAG_COMPUTE   = 0x1,
    GPU_PIPELINE_FLAG_LINE_LIST = 0x2
} GpuPipelineFlags;

typedef struct {
    char           window_name[256];
    GpuConfigFlags config_flags;
    u32            window_width;
    u32            window_height;
    u64            malloc_heap_size;
} GpuInitInfo;

typedef struct {
    GpuPipelineFlags flags;
    const void*      vertex;
    const void*      fragment;
    const void*      compute;
    u64              vertex_size;
    u64              fragment_size;
    u64              compute_size;
} GpuPipelineInfo;

typedef struct GpuContext GpuContext;
typedef u32               GpuPipelineHandle;

GpuContext* gpu_init(const GpuInitInfo* init_info);
void        gpu_terminate(GpuContext* context);
b32         gpu_wait_idle(GpuContext* context);
u32         gpu_get_validation_errors(GpuContext* context);

GpuPipelineHandle gpu_compile_pipeline(GpuContext* context, const GpuPipelineInfo* info);
u64               gpu_malloc(GpuContext* context, u64 size, u64 alignment);
void              gpu_memcopy(GpuContext* context, const void* data, u64 size, u64 address);
void              gpu_cmd_update(GpuContext* context, const void* data, u64 size, u64 address);
void              gpu_cmd_copy(GpuContext* context, u64 source, u64 destination, u64 size);

void gpu_cmd_fill(GpuContext* context, u64 address, u64 size, u32 pattern);

GpuResult gpu_cmd_screen_begin(GpuContext* context, u32* width, u32* height, GpuTimings* previous);
void      gpu_cmd_screen_end(GpuContext* context);
void      gpu_cmd_offscreen_begin(GpuContext* context);
void      gpu_cmd_offscreen_end(GpuContext* context);
void      gpu_cmd_begin_rendering(GpuContext* context);
void      gpu_cmd_end_rendering(GpuContext* context);
void      gpu_cmd_bind_pipeline(GpuContext* context, GpuPipelineHandle pipeline);
void      gpu_cmd_push_constants(GpuContext* context, const void* data, u32 size);
void      gpu_cmd_draw(GpuContext* context, u32 vertices, u32 instances);
void      gpu_cmd_dispatch(GpuContext* context, u32 x, u32 y, u32 z);
void      gpu_cmd_memory_barrier(GpuContext* context);
void*     gpu_get_glfw_window(GpuContext* context);

#if TRAFFIC_PROFILING
void gpu_cmd_timestamp(GpuContext* context, GpuTime stage);
#else
#define gpu_cmd_timestamp(context, stage) ((void)(stage))
#endif

#ifdef TRACY_ENABLE
void gpu_cmd_profile_begin(GpuContext* context, GpuProfileZone zone);
void gpu_cmd_profile_end(GpuContext* context);
#else
#define gpu_cmd_profile_begin(context, zone) ((void)0)
#define gpu_cmd_profile_end(context)         ((void)0)
#endif

#ifdef TRAFFIC_TEST
b32 gpu_draw_has_samples(
    GpuContext* context, GpuPipelineHandle pipeline, const void* data, u32 size, u32 vertices, u32 instances
);
#endif

#endif
