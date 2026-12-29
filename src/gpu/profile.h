#ifndef _GPU_PROFILE_INCLUDED
#define _GPU_PROFILE_INCLUDED

#include <vulkan/vulkan.h>

/* Tracy's Vulkan implementation is C++; the renderer stays C99. */
typedef struct GpuProfiler GpuProfiler;

#ifdef __cplusplus
extern "C" {
#endif

GpuProfiler* profile_gpu_init(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkCommandBuffer cmd);
void         profile_gpu_destroy(GpuProfiler* profiler);
void         profile_gpu_collect(GpuProfiler* profiler, VkCommandBuffer cmd);
void         profile_gpu_begin(GpuProfiler* profiler, VkCommandBuffer cmd, unsigned zone);
void         profile_gpu_end(GpuProfiler* profiler);

#ifdef __cplusplus
}
#endif

#endif
