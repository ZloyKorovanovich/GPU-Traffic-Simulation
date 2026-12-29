#include "profile.h"
#include <tracy/TracyVulkan.hpp>
#include <new>

struct GpuProfiler {
    TracyVkCtx context;
    alignas(tracy::VkCtxScope) unsigned char scope[sizeof(tracy::VkCtxScope)];
};

/* Static lifetime: Tracy may request source locations after the GPU context
   has been destroyed. Order matches GpuProfileZone in gpu.h. */
static const tracy::SourceLocationData locations[] = {
    {"Simulation", "gpu_cmd_dispatch", __FILE__, __LINE__, 0x44BB88},
    {"Roads", "gpu_cmd_draw", __FILE__, __LINE__, 0xFF00FF},
    {"Cars", "gpu_cmd_draw", __FILE__, __LINE__, 0xFFFFFF},
    {"Collision index", "traffic_collision_record", __FILE__, __LINE__, 0xA896EF},
    {"Junction requests", "traffic_collision_record", __FILE__, __LINE__, 0xE2BC73}
};

GpuProfiler* profile_gpu_init(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkCommandBuffer cmd) {
    auto* profiler = new GpuProfiler;
    profiler->context = TracyVkContext(physical, device, queue, cmd);
    TracyVkContextName(profiler->context, "Traffic GPU", 11);
    return profiler;
}

void profile_gpu_destroy(GpuProfiler* profiler) {
    TracyVkDestroy(profiler->context);
    delete profiler;
}

void profile_gpu_collect(GpuProfiler* profiler, VkCommandBuffer cmd) {
    TracyVkCollect(profiler->context, cmd);
}

void profile_gpu_begin(GpuProfiler* profiler, VkCommandBuffer cmd, unsigned zone) {
    new (profiler->scope) tracy::VkCtxScope(profiler->context, &locations[zone], cmd, true);
}

void profile_gpu_end(GpuProfiler* profiler) {
    reinterpret_cast<tracy::VkCtxScope*>(profiler->scope)->~VkCtxScope();
}
