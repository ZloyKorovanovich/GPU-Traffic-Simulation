#ifndef _TRAFFIC_COLLISION_INCLUDED
#define _TRAFFIC_COLLISION_INCLUDED

#include "traffic.h"

typedef struct TrafficCollision TrafficCollision;

typedef struct {
    GpuPipelineHandle keys;
    GpuPipelineHandle radix_count;
    GpuPipelineHandle radix_scatter;
    GpuPipelineHandle ranges;
    GpuPipelineHandle scan_local;
    GpuPipelineHandle scan_add;
    GpuPipelineHandle requests;
    GpuPipelineHandle simulate;
} TrafficCollisionPipelines;

TrafficCollisionPipelines traffic_collision_load_pipelines(GpuContext* gpu);
TrafficCollision* traffic_collision_build(const TrafficMap* map, u32 cars);
u64 traffic_collision_bytes(const TrafficCollision* collision);
u64 traffic_collision_junction_bytes(const TrafficCollision* collision);
void traffic_collision_upload(
    TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push, const TrafficCollisionPipelines* pipelines
);
void traffic_collision_destroy(TrafficCollision* collision);
void traffic_collision_record_index(
    const TrafficCollision* collision, GpuContext* gpu, const TrafficPushConstants* push
);
void traffic_simulate_tick(
    const TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push, b32 update_transforms
);
void traffic_simulate_transforms(const TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push);
u32 traffic_cars_capacity(const TrafficMap* map);
void traffic_cars_seed_packed(const TrafficMap* map, TrafficCar* cars, u32 count, u32 seed);

#endif
