#include "collision.h"
#include "traffic_checks.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#define CHECK(expr)                                                         \
    do {                                                                    \
        if(!(expr)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            exit(1);                                                        \
        }                                                                   \
    } while(0)

static GpuPipelineHandle graphics_pipeline(GpuContext* gpu, const char* vertex, const char* fragment, GpuPipelineFlags flags) {
    GpuPipelineInfo info = {0};
    info.flags = flags;
    info.vertex = file_read(vertex, &info.vertex_size);
    info.fragment = file_read(fragment, &info.fragment_size);
    CHECK(info.vertex && info.fragment);
    GpuPipelineHandle pipeline = gpu_compile_pipeline(gpu, &info);
    free((void*)info.vertex);
    free((void*)info.fragment);
    return pipeline;
}

static void step(GpuContext* gpu, const TrafficCollision* collision, TrafficPushConstants* push, u32 count) {
    gpu_cmd_offscreen_begin(gpu);
    for(u32 i = 0; i < count; i++) {
        traffic_simulate_tick(collision, gpu, push, i + 1 == count);
        push->time += push->dt;
    }
    if(!count) {
        traffic_simulate_transforms(collision, gpu, push);
    }
    gpu_cmd_offscreen_end(gpu);
}

static void verify(
    GpuContext* gpu,
    GpuPipelineHandle pipeline,
    TrafficCheck* check,
    const TrafficPushConstants* push,
    u32 kind,
    u32 count,
    f32 expected_distance
) {
    check->traffic = *push;
    check->kind = kind;
    check->expected_distance = expected_distance;
    if(gpu_draw_has_samples(gpu, pipeline, check, sizeof(*check), 3, count)) {
        fprintf(stderr, "FAIL GPU assertion %u\n", kind);
        exit(1);
    }
}

static b32 city_exit_has_room(const TrafficMap* map, u32 id, f32 room) {
    const TrafficSpline* spline = &map->splines[id];
    if(spline->kind == TRAFFIC_TURN) {
        return FALSE;
    }
    if(spline->length >= room) {
        return TRUE;
    }
    for(u32 i = 0; i < spline->outputs_count; i++) {
        u32 next = map->outputs[map->offsets[id] + i];
        if(!city_exit_has_room(map, next, room - spline->length)) {
            return FALSE;
        }
    }
    return TRUE;
}

static void parser_tests(void) {
    TrafficMap map;
    CHECK(traffic_map_load(&map, "maps/city.txt"));
    CHECK(map.splines_count >= 2 * 3098 && map.splines_count <= 4 * 3098);
    u32 crossroads = traffic_map_crossroads(&map);
    CHECK(crossroads >= 2 * 221 && crossroads <= 4 * 221);
    CHECK(traffic_cars_capacity(&map) >= 10000);

    /* Each city approach uses one phase. Only opposite arms may share it. */
    const TrafficSpline** first = mem_alloc(map.signals_count, sizeof(*first));
    u32 paired = 0;
    for(u32 i = 0; i < map.splines_count; i++) {
        const TrafficSpline* lane = &map.splines[i];
        u32 signal = map.splines[map.outputs[map.offsets[i]]].signal_id;
        if(signal == TRAFFIC_NO_SIGNAL) {
            continue;
        }
        for(u32 j = 1; j < lane->outputs_count; j++) {
            CHECK(map.splines[map.outputs[map.offsets[i] + j]].signal_id == signal);
        }
        const TrafficSpline* other = first[signal];
        if(other) {
            Vec2 a = {lane->p3.x - lane->p2.x, lane->p3.y - lane->p2.y};
            Vec2 b = {other->p3.x - other->p2.x, other->p3.y - other->p2.y};
            CHECK(a.x * b.x + a.y * b.y <= -0.866f * hypotf(a.x, a.y) * hypotf(b.x, b.y));
            paired++;
        } else {
            first[signal] = lane;
        }
    }
    CHECK(paired > 0);
    free(first);

    /* A shared exit identifies competing approaches even on minor streets. */
    u32* incoming_turns = mem_alloc(map.splines_count, sizeof(*incoming_turns));
    for(u32 i = 0; i < map.splines_count; i++) {
        const TrafficSpline* turn = &map.splines[i];
        if(turn->kind == TRAFFIC_TURN) {
            for(u32 j = 0; j < turn->outputs_count; j++) {
                incoming_turns[map.outputs[map.offsets[i] + j]]++;
            }
        }
    }
    /* A receiving lane between two city junctions needs room for a full car. */
    for(u32 i = 0; i < map.splines_count; i++) {
        const TrafficSpline* turn = &map.splines[i];
        if(turn->kind != TRAFFIC_TURN) {
            continue;
        }
        Vec2 approach = {turn->p1.x - turn->p0.x, turn->p1.y - turn->p0.y};
        Vec2 departure = {turn->p3.x - turn->p2.x, turn->p3.y - turn->p2.y};
        f32 norm = hypotf(approach.x, approach.y) * hypotf(departure.x, departure.y);
        CHECK(approach.x * departure.x + approach.y * departure.y >= -0.851f * norm);
        for(u32 j = 0; j < turn->outputs_count; j++) {
            u32 next = map.outputs[map.offsets[i] + j];
            if(incoming_turns[next] > 1) {
                CHECK(turn->signal_id != TRAFFIC_NO_SIGNAL);
            }
            CHECK(city_exit_has_room(&map, next, TRAFFIC_CAR_LENGTH));
        }
    }
    for(u32 i = 0; i < map.splines_count; i++) {
        CHECK(map.splines[i].length >= 1);
        for(u32 j = 1; j < TRAFFIC_SAMPLES; j++) {
            CHECK(map.distances[i * TRAFFIC_SAMPLES + j] > map.distances[i * TRAFFIC_SAMPLES + j - 1]);
        }
    }
    free(incoming_turns);
    traffic_map_destroy(&map);

    const char* invalid[] = {
        "",
        "traffic 2\n",
        "traffic 1\nsignal 1 4 0 0 1\n",
        "traffic 1\nsignal 0 nan 0 0 1\n",
        "traffic 1\nsignal 0 4 0 2 1\n",
        "traffic 1\nsignal 0 4 0 0 2 1\n",
        "traffic 1\nsignal 0 4 0 0 2 5\n",
        "traffic 1\nspline 0 lane - 20 1 0 0 3 0 6 0 9 0\nlink 0 2\n",
        "traffic 1\nspline 0 lane - 20 1 0 0 3 0 6 0 9 0\nlink 0 0\n"
    };
    for(u32 i = 0; i < ARRAY_SIZE(invalid); i++) {
        FILE* file = fopen("out/debug/invalid-map.txt", "w");
        CHECK(file);
        fputs(invalid[i], file);
        fclose(file);
        CHECK(!traffic_map_load(&map, "out/debug/invalid-map.txt"));
    }
    CHECK(remove("out/debug/invalid-map.txt") == 0);
    puts("PASS map parsing and rejection of malformed input");
}

static void verify_index(
    GpuContext* gpu, const TrafficCollision* collision, GpuPipelineHandle pipeline,
    TrafficCheck* check, const TrafficPushConstants* push
) {
    gpu_cmd_offscreen_begin(gpu);
    traffic_collision_record_index(collision, gpu, push);
    gpu_cmd_offscreen_end(gpu);
    verify(gpu, pipeline, check, push, CHECK_COLLISION_INDEX, push->cars_count, 0);
}

static void collision_tests(
    GpuContext* gpu, const TrafficCollisionPipelines* pipelines, GpuPipelineHandle assertions
) {
    TrafficMap map;
    CHECK(traffic_map_load(&map, "tests/junctions.txt"));
    enum { COUNT = 513 };
    TrafficPushConstants push = {.dt = TRAFFIC_STEP, .cars_count = COUNT};
    traffic_map_upload(&map, gpu, &push);
    push.cars_address = gpu_malloc(gpu, COUNT * sizeof(TrafficCar), 16);
    push.transforms_address = gpu_malloc(gpu, COUNT * sizeof(TrafficTransform), 16);
    TrafficCollision* collision = traffic_collision_build(&map, COUNT);
    traffic_collision_upload(collision, gpu, &push, pipelines);
    TrafficCheck check = {0};
    TrafficCar packed[COUNT];
    traffic_cars_seed_packed(&map, packed, COUNT, 42);
    gpu_memcopy(gpu, packed, sizeof(packed), push.cars_address);
    verify_index(gpu, collision, assertions, &check, &push);

    TrafficCar dense[COUNT];
    for(u32 j = 0; j < COUNT; j++) {
        dense[j] = packed[j];
        dense[j].spline_id = JUNCTION_WEST_APPROACH;
        dense[j].next_id = JUNCTION_WEST_TO_NORTH;
        dense[j].distance = 10 + (j % 5) * 0.0001f;
    }
    gpu_memcopy(gpu, dense, sizeof(dense), push.cars_address);
    verify_index(gpu, collision, assertions, &check, &push);

    push.cars_count = 2;
    TrafficCar cars[] = {
        {.spline_id = JUNCTION_WEST_APPROACH, .next_id = JUNCTION_WEST_TO_EAST,
         .random = 1, .speed = 9, .desired_speed = 10},
        {.spline_id = JUNCTION_EAST_APPROACH, .next_id = JUNCTION_EAST_TO_WEST,
         .random = 2, .speed = 9, .desired_speed = 10}
    };
    cars[0].distance = map.splines[JUNCTION_WEST_APPROACH].length - 0.01f;
    cars[1].distance = map.splines[JUNCTION_EAST_APPROACH].length - 0.01f;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_OPPOSITE, 2, 0);

    cars[0].next_id = JUNCTION_WEST_TO_NORTH;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_CROSS, 2, 0);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_CROSS, 2, 0);

    cars[0] = (TrafficCar){.spline_id = JUNCTION_WEST_TO_NORTH, .next_id = JUNCTION_NORTH_EXIT,
                           .random = 1, .speed = 9, .desired_speed = 10};
    cars[1] = (TrafficCar){.spline_id = JUNCTION_EAST_TO_NORTH, .next_id = JUNCTION_NORTH_EXIT,
                           .random = 2, .speed = 9, .desired_speed = 10};
    cars[0].distance = map.splines[JUNCTION_WEST_TO_NORTH].length - 0.01f;
    cars[1].distance = map.splines[JUNCTION_EAST_TO_NORTH].length - 0.01f;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_MERGE, 2, 0);

    cars[0] = (TrafficCar){.spline_id = JUNCTION_NORTH_EXIT, .next_id = JUNCTION_NORTH_TO_NEXT,
                           .random = 1, .distance = 0.1f, .desired_speed = 1};
    cars[1] = (TrafficCar){.spline_id = JUNCTION_EAST_APPROACH, .next_id = JUNCTION_EAST_TO_NORTH,
                           .random = 2, .speed = 9, .desired_speed = 10,
                           .distance = map.splines[JUNCTION_EAST_APPROACH].length - 0.01f};
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_TAIL, 2, 0);
    cars[0].distance = 2 * TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP + 0.5f;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_CLEAR, 2, 0);

    cars[0] = (TrafficCar){.spline_id = JUNCTION_WEST_APPROACH, .next_id = JUNCTION_WEST_TO_NORTH,
                           .random = 1, .distance = 18, .desired_speed = 1};
    cars[1] = (TrafficCar){.spline_id = JUNCTION_WEST_APPROACH, .next_id = JUNCTION_WEST_TO_NORTH,
                           .random = 2, .distance = 11, .speed = 9, .desired_speed = 10};
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 120);
    verify(gpu, assertions, &check, &push, CHECK_COLLISION_GAP, 2, 0);

    traffic_collision_destroy(collision);
    traffic_map_destroy(&map);
    puts("PASS radix index, rear-end spacing, shared green, crossing, merge, and tail clearance");
}

static void junction_queue_test(
    GpuContext* gpu, const TrafficCollisionPipelines* pipelines, GpuPipelineHandle assertions
) {
    TrafficMap map;
    CHECK(traffic_map_load(&map, "tests/junction_queue.txt"));
    const TrafficCar cars[] = {
        {.spline_id = 1, .next_id = 2, .random = 1, .distance = map.splines[1].length, .desired_speed = 10},
        {.spline_id = 0, .next_id = 1, .random = 2, .distance = 5, .desired_speed = 10}
    };
    TrafficPushConstants push = {.dt = TRAFFIC_STEP, .cars_count = ARRAY_SIZE(cars)};
    traffic_map_upload(&map, gpu, &push);
    push.cars_address = gpu_malloc(gpu, sizeof(cars), 16);
    push.transforms_address = gpu_malloc(gpu, ARRAY_SIZE(cars) * sizeof(TrafficTransform), 16);
    TrafficCollision* collision = traffic_collision_build(&map, push.cars_count);
    traffic_collision_upload(collision, gpu, &push, pipelines);
    traffic_map_destroy(&map);

    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    TrafficCheck check = {0};
    verify(gpu, assertions, &check, &push, CHECK_JUNCTION_QUEUE, ARRAY_SIZE(cars), 0);
    traffic_collision_destroy(collision);
    puts("PASS lead car can clear consecutive junctions with a follower behind it");
}

int main(void) {
    parser_tests();
    GpuInitInfo info = {
        .window_name      = "Traffic tests",
        .window_width     = 320,
        .window_height    = 240,
        .malloc_heap_size = 32 * MB,
        .config_flags     = GPU_CONFIG_DEBUG | GPU_CONFIG_HIDDEN
    };
    GpuContext* gpu = gpu_init(&info);
    TrafficCollisionPipelines pipelines = traffic_collision_load_pipelines(gpu);
    GpuPipelineHandle assertions = graphics_pipeline(gpu, "out/debug/check_v.spv", "out/debug/check_f.spv", 0);
    GpuPipelineHandle draw = graphics_pipeline(gpu, "out/debug/draw_v.spv", "out/debug/draw_f.spv", 0);
    TrafficCheck check = {0};
    CHECK(gpu_draw_has_samples(gpu, assertions, &check, sizeof(check), 3, 1));

    TrafficMap map;
    CHECK(traffic_map_load(&map, "tests/signals.txt"));
    TrafficPushConstants push = {.dt = TRAFFIC_STEP, .cars_count = 1};
    traffic_map_upload(&map, gpu, &push);
    TrafficCar cars[] = {
        {
            .spline_id = 0,
            .next_id = 1,
            .random = 42,
            .distance = map.splines[0].length,
            .speed = 10,
            .desired_speed = 10
        },
        {.spline_id = 2, .next_id = 4, .random = 1, .distance = 1, .speed = 7, .desired_speed = 7},
        {.spline_id = 1, .next_id = 2, .random = 2}
    };
    push.cars_address = gpu_malloc(gpu, sizeof(cars), 16);
    push.transforms_address = gpu_malloc(gpu, ARRAY_SIZE(cars) * sizeof(TrafficTransform), 16);
    TrafficCollision* collision = traffic_collision_build(&map, ARRAY_SIZE(cars));
    traffic_collision_upload(collision, gpu, &push, &pipelines);
    check.initial_cars = gpu_malloc(gpu, sizeof(cars), 16);
    const TrafficTransform sentinel = {{12, 34}, {56, 78}};
    gpu_memcopy(gpu, &sentinel, sizeof(sentinel), push.transforms_address + sizeof(sentinel));
    gpu_memcopy(gpu, cars, sizeof(cars), check.initial_cars);
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    gpu_memcopy(gpu, cars, sizeof(cars), push.next_cars_address);
    push.time = 1.0f;
    verify(gpu, assertions, &check, &push, CHECK_SIGNAL_STATE, 1, TRAFFIC_SIGNAL_YELLOW);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_RED, 2, map.splines[0].length);
    puts("PASS yellow holds a new arrival at the stop line");

    push.time = 2.0f;
    verify(gpu, assertions, &check, &push, CHECK_SIGNAL_STATE, 1, TRAFFIC_SIGNAL_RED);
    step(gpu, collision, &push, 61);
    verify(gpu, assertions, &check, &push, CHECK_RED, 2, map.splines[0].length);
    puts("PASS red stop line, retained turn choice, dispatch bounds");

    push.time = 4.0f;
    verify(gpu, assertions, &check, &push, CHECK_SIGNAL_STATE, 1, TRAFFIC_SIGNAL_GREEN);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_GREEN, 1, 0);
    puts("PASS green releases stopped cars at cycle boundary");

    cars[0].spline_id = 1;
    cars[0].next_id = 2;
    cars[0].distance = map.splines[1].length - 0.1f;
    cars[0].speed = cars[0].desired_speed = 10;
    for(u32 phase = 1; phase <= 2; phase++) {
        gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
        push.time = (f32)phase;
        step(gpu, collision, &push, 1);
        verify(gpu, assertions, &check, &push, CHECK_OVERSHOOT, 1, 10 * TRAFFIC_STEP - 0.1f);
    }
    puts("PASS cars already crossing clear the turn on yellow and red");

    cars[0].spline_id = 0;
    cars[0].next_id = 1;
    cars[0].distance = map.splines[0].length;
    cars[1] = (TrafficCar){.spline_id = 4, .next_id = 3, .random = 1,
                           .distance = 6.5f - map.splines[2].length};
    push.cars_count = 2;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    push.time = 0;
    step(gpu, collision, &push, 6);
    verify(gpu, assertions, &check, &push, CHECK_RED, 1, map.splines[0].length);
    cars[1].distance = 8.5f - map.splines[2].length;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_GREEN, 1, 0);
    puts("PASS green holds for a blocked receiving lane and releases once the full car fits");

    push.cars_count = ARRAY_SIZE(cars);
    cars[2].distance = map.splines[1].length - 1;
    cars[1].distance = 10.0f - map.splines[2].length;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_RED, 1, map.splines[0].length);
    cars[1].distance = 13.0f - map.splines[2].length;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    step(gpu, collision, &push, 1);
    verify(gpu, assertions, &check, &push, CHECK_GREEN, 1, 0);
    push.cars_count = 1;
    puts("PASS green reserves receiving space for cars already crossing");

    cars[0].spline_id = 0;
    cars[0].next_id = 1;
    cars[0].distance = 1;
    cars[0].speed = cars[0].desired_speed = 10;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    push.time = 0;
    step(gpu, collision, &push, 30);
    verify(gpu, assertions, &check, &push, CHECK_CURVE, 1, 6);
    puts("PASS uniform distance on curved road");

    cars[0].distance = map.splines[0].length - 5;
    cars[0].speed = 10;
    gpu_memcopy(gpu, cars, sizeof(cars), push.cars_address);
    push.time = 1;
    step(gpu, collision, &push, 120);
    verify(gpu, assertions, &check, &push, CHECK_BRAKING, 1, map.splines[0].length);
    puts("PASS braking and arrival at closed stop line");

    /* On the circular fixture, only the upper-left and lower-right turns
       share signal 0. Check every span after adaptive subdivision. */
    u32 quad_count;
    TrafficRoadQuad* roads = traffic_road_quads(&map, &quad_count);
    u32 controlled = 0;
    for(u32 i = 0; i < quad_count; i++) {
        Vec2 a = roads[i].start_right, b = roads[i].end_right;
        b32 turn = (a.x + b.x) * (a.y + b.y) < 0;
        CHECK(roads[i].signal_id == (turn ? 0u : TRAFFIC_NO_SIGNAL));
        controlled += turn;
    }
    CHECK(controlled > 2 && controlled < quad_count);
    free(roads);
    puts("PASS controlled turns retain their signal across all road quads");
    traffic_collision_destroy(collision);
    traffic_map_destroy(&map);

    CHECK(traffic_map_load(&map, "tests/small_city.txt"));
    enum { COUNT = 257 };
    push = (TrafficPushConstants){.dt = TRAFFIC_STEP, .cars_count = COUNT};
    traffic_map_upload(&map, gpu, &push);
    TrafficCar initial[COUNT];
    traffic_cars_seed_packed(&map, initial, COUNT, 12345);
    collision = traffic_collision_build(&map, COUNT);
    traffic_collision_upload(collision, gpu, &push, &pipelines);
    push.cars_address = gpu_malloc(gpu, sizeof(initial), 16);
    u64 transforms_size = COUNT * sizeof(TrafficTransform);
    push.transforms_address = gpu_malloc(gpu, transforms_size, 16);
    check.initial_cars = gpu_malloc(gpu, sizeof(initial), 16);
    check.replay_cars = gpu_malloc(gpu, sizeof(initial), 16);
    check.replay_transforms = gpu_malloc(gpu, transforms_size, 16);
    gpu_memcopy(gpu, initial, sizeof(initial), check.initial_cars);
    for(u32 run = 0; run < 2; run++) {
        gpu_cmd_offscreen_begin(gpu);
        gpu_cmd_copy(gpu, check.initial_cars, push.cars_address, sizeof(initial));
        gpu_cmd_offscreen_end(gpu);
        push.time = 0;
        step(gpu, collision, &push, 0);
        verify(gpu, assertions, &check, &push, CHECK_RESET, COUNT, 0);
        step(gpu, collision, &push, 1800);
        if(run == 0) {
            gpu_cmd_offscreen_begin(gpu);
            gpu_cmd_copy(gpu, push.cars_address, check.replay_cars, sizeof(initial));
            gpu_cmd_copy(gpu, push.transforms_address, check.replay_transforms, transforms_size);
            gpu_cmd_offscreen_end(gpu);
        }
    }
    verify(gpu, assertions, &check, &push, CHECK_REPLAY, COUNT, 0);
    puts("PASS device-local reset, deterministic replay, legal turns and matching transforms");
    traffic_collision_destroy(collision);

    push.view_center = (Vec2){
        (map.bounds_min.x + map.bounds_max.x) * 0.5f,
        (map.bounds_min.y + map.bounds_max.y) * 0.5f
    };
    push.view_scale = (Vec2){
        1.0f / (map.bounds_max.x - map.bounds_min.x),
        -1.0f / (map.bounds_max.y - map.bounds_min.y)
    };
    push.draw_kind = TRAFFIC_DRAW_CARS;
    CHECK(gpu_draw_has_samples(gpu, draw, &push, sizeof(push), 3, COUNT));
    puts("PASS instanced draw from device-local transforms");

    traffic_map_destroy(&map);
    CHECK(traffic_map_load(&map, "maps/city.txt"));
    traffic_map_upload(&map, gpu, &push);
    roads = traffic_road_quads(&map, &quad_count);
    CHECK(quad_count >= map.splines_count);
    CHECK(quad_count < map.splines_count * (TRAFFIC_SAMPLES - 1) / 4);
    u64 roads_size = (u64)quad_count * sizeof(*roads);
    push.geometry_address = gpu_malloc(gpu, roads_size, 16);
    gpu_memcopy(gpu, roads, roads_size, push.geometry_address);
    free(roads);
    push.view_center = (Vec2){
        (map.bounds_min.x + map.bounds_max.x) * 0.5f,
        (map.bounds_min.y + map.bounds_max.y) * 0.5f
    };
    push.view_scale = (Vec2){
        1.8f / (map.bounds_max.x - map.bounds_min.x),
        -1.8f / (map.bounds_max.y - map.bounds_min.y)
    };
    push.draw_kind = TRAFFIC_DRAW_ROADS;
    CHECK(gpu_draw_has_samples(gpu, draw, &push, sizeof(push), 6, quad_count));
    puts("PASS static road mesh draw on the default map");

    GpuPipelineHandle curves = graphics_pipeline(gpu, "out/debug/draw_v.spv", "out/debug/draw_f.spv", GPU_PIPELINE_FLAG_LINE_LIST);
    push.draw_kind = TRAFFIC_DRAW_CURVES;
    CHECK(gpu_draw_has_samples(gpu, curves, &push, sizeof(push), 2, quad_count));
    puts("PASS spline centerline draw on the default map");
    push.draw_kind = TRAFFIC_DRAW_ROADS;

    GLFWwindow* window = gpu_get_glfw_window(gpu);
    GpuTimings timings;
    for(u32 i = 0; i < 6; i++) {
        i32 requested_width = i % 2 ? 640 : 480;
        i32 requested_height = i % 2 ? 360 : 320;
        glfwSetWindowSize(window, requested_width, requested_height);
        u32 width = 0, height = 0;
        GpuResult status = GPU_RESULT_SKIP;
        for(u32 attempt = 0; attempt < 20 && status == GPU_RESULT_SKIP; attempt++) {
            glfwPollEvents();
            status = gpu_cmd_screen_begin(gpu, &width, &height, &timings);
        }
        CHECK(status == GPU_RESULT_SUCCESS && width > 0 && height > 0);
        if(timings.timestamps) {
            CHECK(timings.ms[GPU_TIME_ROADS] > 0);
            CHECK(timings.ms[GPU_TIME_CARS] == 0);
        }
        gpu_cmd_timestamp(gpu, GPU_TIME_START);
        gpu_cmd_begin_rendering(gpu);
        gpu_cmd_bind_pipeline(gpu, draw);
        gpu_cmd_push_constants(gpu, &push, sizeof(push));
        gpu_cmd_draw(gpu, 6, quad_count);
        gpu_cmd_end_rendering(gpu);
        gpu_cmd_timestamp(gpu, GPU_TIME_ROADS);
        gpu_cmd_screen_end(gpu);
    }
    GpuPipelineHandle hud = graphics_pipeline(gpu, "out/debug/hud_v.spv", "out/debug/hud_f.spv", 0);
    i32 hud_width, hud_height;
    glfwGetFramebufferSize(window, &hud_width, &hud_height);
    char hud_text[HUD_PANELS][HUD_ROWS][HUD_COLUMNS] = {{"FRAME        16.67 ms"}, {"CPU ms    1.234"}};
    HudPush hud_push = {(u32)hud_width, (u32)hud_height, gpu_malloc(gpu, sizeof(hud_text), 16)};
    gpu_memcopy(gpu, hud_text, sizeof(hud_text), hud_push.text);
    CHECK(gpu_draw_has_samples(gpu, hud, &hud_push, sizeof(hud_push), 6, HUD_PANELS));
    puts("PASS frame timing and HUD rendering after resize");

    CHECK(gpu_wait_idle(gpu));
    collision_tests(gpu, &pipelines, assertions);
    junction_queue_test(gpu, &pipelines, assertions);
    puts("PASS swapchain recreation across repeated window resizes");
    CHECK(gpu_get_validation_errors(gpu) == 0);
    traffic_map_destroy(&map);
    gpu_terminate(gpu);
    puts("PASS Vulkan validation");
    return 0;
}
