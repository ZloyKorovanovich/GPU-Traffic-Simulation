#ifndef _TRAFFIC_CHECKS_INCLUDED
#define _TRAFFIC_CHECKS_INCLUDED

#include "../src/traffic_shared.h"

#define CHECK_QUERY           (0)
#define CHECK_RED             (1)
#define CHECK_GREEN           (2)
#define CHECK_OVERSHOOT       (3)
#define CHECK_CURVE           (4)
#define CHECK_BRAKING         (5)
#define CHECK_REPLAY          (6)
#define CHECK_RESET           (7)
#define CHECK_COLLISION_INDEX (8)
#define CHECK_COLLISION_CROSS (9)
#define CHECK_COLLISION_GAP   (10)
#define CHECK_COLLISION_MERGE (11)
#define CHECK_COLLISION_TAIL  (12)
#define CHECK_COLLISION_CLEAR (13)
#define CHECK_JUNCTION_QUEUE  (14)
#define CHECK_SIGNAL_STATE    (15)
#define CHECK_OPPOSITE        (16)

/* Spline IDs in tests/junctions.txt. */
#define JUNCTION_WEST_APPROACH     (0)
#define JUNCTION_EAST_APPROACH     (1)
#define JUNCTION_NORTH_EXIT        (2)
#define JUNCTION_WEST_TO_NORTH     (3)
#define JUNCTION_EAST_TO_WEST      (4)
#define JUNCTION_EAST_TO_NORTH     (5)
#define JUNCTION_NORTH_TO_NEXT     (6)
#define JUNCTION_WEST_TO_EAST      (42)

struct TrafficCheck {
    TrafficPushConstants traffic;
    u64                  initial_cars;
    u64                  replay_cars;
    u64                  replay_transforms;
    f32                  expected_distance;
    u32                  kind;
};

#ifndef GPU_SHADER
typedef struct TrafficCheck TrafficCheck;
STATIC_ASSERT(traffic_check_size, sizeof(TrafficCheck) == 128);
#endif

#endif
