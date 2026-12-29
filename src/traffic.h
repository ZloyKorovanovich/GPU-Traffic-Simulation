#ifndef _TRAFFIC_INCLUDED
#define _TRAFFIC_INCLUDED

#include "traffic_shared.h"
#include "gpu/gpu.h"

typedef struct {
    TrafficSpline* splines;
    TrafficSignal* signals;
    u32*           offsets;
    u32*           outputs;
    f32*           distances;
    u32            splines_count;
    u32            signals_count;
    u32            outputs_count;
    Vec2           bounds_min;
    Vec2           bounds_max;
} TrafficMap;

b32  traffic_map_load(TrafficMap* map, const char* path);
void traffic_map_destroy(TrafficMap* map);
u32  traffic_map_crossroads(const TrafficMap* map);
void traffic_map_upload(TrafficMap* map, GpuContext* gpu, TrafficPushConstants* push);
TrafficRoadQuad* traffic_road_quads(const TrafficMap* map, u32* count);
void traffic_cars_seed_overlapping(const TrafficMap* map, TrafficCar* cars, u32 count, u32 seed);
Vec2 traffic_spline_position(const TrafficSpline* spline, f32 t);
u32  traffic_random(u32* state);

#endif
