#ifndef _TRAFFIC_SHARED_INCLUDED
#define _TRAFFIC_SHARED_INCLUDED

#ifdef GPU_SHADER
#define u32          uint
#define u64          uint64_t
#define f32          float
#define Vec2         float2
#define STRUCT(name) struct name
#else
#include "base.h"
#include <stddef.h>
#define STRUCT(name)                                                                                                   \
    typedef struct name name;                                                                                          \
    struct name
#endif

#define TRAFFIC_SAMPLES   (65)
#define TRAFFIC_LANE      (0)
#define TRAFFIC_TURN      (1)
#define TRAFFIC_NO_SIGNAL (0xFFFFFFFFu)
#define TRAFFIC_STEP      (1.0f / 60.0f)
#define TRAFFIC_MAX_SPEED (40.0f)

#define TRAFFIC_SPLINE_SIGNAL_OFFSET (52)

#define TRAFFIC_SIGNAL_RED    (0)
#define TRAFFIC_SIGNAL_YELLOW (1)
#define TRAFFIC_SIGNAL_GREEN  (2)

#define TRAFFIC_DRAW_ROADS   (0)
#define TRAFFIC_DRAW_CARS    (1)
#define TRAFFIC_DRAW_CURVES  (2)

#define HUD_SUMMARY (0)
#define HUD_CPU     (1)
#define HUD_SIM     (2)
#define HUD_SORT    (3)
#define HUD_DRAW    (4)
#define HUD_PANELS  (5)
#define HUD_ROWS    (9)
#define HUD_COLUMNS (28)

STRUCT(HudPush) {
    u32 width;
    u32 height;
    u64 text;
};

#define TRAFFIC_CAR_LENGTH  (3.5f)
#define TRAFFIC_CAR_GAP     (1.0f)
#define TRAFFIC_KEY_BITS    (18)
#define TRAFFIC_INDEX_GROUP (128)
#define TRAFFIC_SCAN_GROUP  (256)
#define TRAFFIC_SIM_GROUP   (64)

#define TRAFFIC_UPDATE_CARS       (1)
#define TRAFFIC_UPDATE_TRANSFORMS (2)

STRUCT(TrafficSpline) {
    Vec2 p0, p1, p2, p3;
    u64  outputs_address;
    u64  distances_address;
    u32  outputs_count;
    u32  signal_id;
    f32  length;
    f32  speed;
    f32  width;
    u32  kind;
    u32  reserve[2];
};

STRUCT(TrafficSignal) {
    f32 period;
    f32 offset;
    f32 green_begin;
    f32 green_end;
    f32 yellow_end;
};

STRUCT(TrafficRoadQuad) {
    Vec2 start_right, start_left;
    Vec2 end_right, end_left;
    u32  signal_id;
    u32  reserve;
};

STRUCT(TrafficCar) {
    u32 spline_id;
    u32 next_id;
    u32 random;
    u32 transitions;
    f32 distance;
    f32 speed;
    f32 desired_speed;
    f32 reserve;
};

STRUCT(TrafficTransform) {
    Vec2 position;
    Vec2 forward;
};

STRUCT(TrafficCollisionSpline) {
    u32 conflicts_begin;
    u32 conflicts_end;
    u32 tails_begin;
    u32 tails_end;
    f32 length;
};

STRUCT(TrafficConflict) {
    u32 spline;
    f32 clear_distance;
};

STRUCT(TrafficTail) {
    u32 spline;
    f32 offset;
};

STRUCT(TrafficCollisionIndex) {
    u64 metadata;
    u64 conflicts;
    u64 tails;
    u64 ranges;
    u64 items;
    u64 requests;
    u64 ranks;
};

/* Index passes each use the addresses relevant to that pass. */
STRUCT(TrafficIndexPush) {
    u64 cars;
    u64 metadata;
    u64 input;
    u64 output;
    u64 scratch;
    u32 count;
    u32 groups;
    u32 shift;
    u32 reserve;
};

STRUCT(TrafficPushConstants) {
    u64  splines_address;
    u64  cars_address;
    u64  signals_address;
    u64  transforms_address;
    u64  geometry_address;
    u64  collision_address;
    u64  next_cars_address;
    u32  cars_count;
    u32  splines_count;
    f32  time;
    f32  dt;
    Vec2 view_center;
    Vec2 view_scale;
    u32  draw_kind;
    u32  update_flags;
};

#ifndef GPU_SHADER
STATIC_ASSERT(spline_size, sizeof(TrafficSpline) == 80);
STATIC_ASSERT(signal_size, sizeof(TrafficSignal) == 20);
STATIC_ASSERT(road_quad_size, sizeof(TrafficRoadQuad) == 40);
STATIC_ASSERT(car_size, sizeof(TrafficCar) == 32);
STATIC_ASSERT(transform_size, sizeof(TrafficTransform) == 16);
STATIC_ASSERT(spline_signal_offset, offsetof(TrafficSpline, signal_id) == TRAFFIC_SPLINE_SIGNAL_OFFSET);
STATIC_ASSERT(collision_spline_size, sizeof(TrafficCollisionSpline) == 20);
STATIC_ASSERT(collision_index_size, sizeof(TrafficCollisionIndex) == 56);
STATIC_ASSERT(index_push_size, sizeof(TrafficIndexPush) == 56);
STATIC_ASSERT(push_size, sizeof(TrafficPushConstants) == 96);
STATIC_ASSERT(hud_push_size, sizeof(HudPush) == 16);
#endif
#undef STRUCT
#endif
