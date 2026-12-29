#include "collision.h"

typedef struct {
    u32 a;
    u32 b;
    f32 a_clear;
    f32 b_clear;
} ConflictPair;

typedef struct {
    Vec2 samples[TRAFFIC_SAMPLES];
    Vec2 min;
    Vec2 max;
} TurnSamples;

typedef struct {
    const TrafficMap* map;
    f32* offsets;
    u32* stamps;
    u32* visited;
    u32 count;
    u32 stamp;
} TailTraversal;

typedef struct {
    u64 totals;
    u64 prefix;
} ScanLevel;

struct TrafficCollision {
    TrafficCollisionIndex  index;
    TrafficCollisionSpline* splines;
    TrafficConflict*       conflicts;
    TrafficTail*           tails;
    u32                    spline_count;
    u32                    conflict_count;
    u32                    tail_count;
    u32                    radix_passes;
    u32                    scan_count;
    u64                    bytes;
    u64                    junction_bytes;
    u64                    next_cars;
    u64                    counts;
    u64                    prefix;
    u64                    other_items;
    ScanLevel              scan[4];
    const TrafficCollisionPipelines* pipelines;
};

static u32 groups_for(u32 count, u32 group_size) {
    return (count + group_size - 1) / group_size;
}

static f32 cross(Vec2 a, Vec2 b, Vec2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static f32 point_segment_distance_squared(Vec2 p, Vec2 a, Vec2 b) {
    Vec2 line = {b.x - a.x, b.y - a.y};
    Vec2 offset = {p.x - a.x, p.y - a.y};
    f32 length_squared = line.x * line.x + line.y * line.y;
    f32 t = (offset.x * line.x + offset.y * line.y) / MAX(length_squared, 1e-10f);
    t = MIN(MAX(t, 0), 1);
    f32 x = offset.x - t * line.x;
    f32 y = offset.y - t * line.y;
    return x * x + y * y;
}

static b32 near_segments(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    /* The car is 2.5 m wide. A margin covers chord approximation. */
    const f32 width = 2.65f;
    if(MAX(a.x, b.x) + width < MIN(c.x, d.x) || MAX(c.x, d.x) + width < MIN(a.x, b.x) ||
       MAX(a.y, b.y) + width < MIN(c.y, d.y) || MAX(c.y, d.y) + width < MIN(a.y, b.y)) {
        return FALSE;
    }
    f32 abc = cross(a, b, c);
    f32 abd = cross(a, b, d);
    f32 cda = cross(c, d, a);
    f32 cdb = cross(c, d, b);
    if(((abc > 0 && abd < 0) || (abc < 0 && abd > 0)) &&
       ((cda > 0 && cdb < 0) || (cda < 0 && cdb > 0))) {
        return TRUE;
    }
    return point_segment_distance_squared(a, c, d) <= width * width ||
           point_segment_distance_squared(b, c, d) <= width * width ||
           point_segment_distance_squared(c, a, b) <= width * width ||
           point_segment_distance_squared(d, a, b) <= width * width;
}

static void* grow(void* data, u32 count, size_t item_size) {
    void* memory = realloc(data, (size_t)count * item_size);
    if(!memory) {
        fatal("out of memory building collision data");
    }
    return memory;
}

static f32 turn_separation(const TrafficCollision* collision, u32 from, u32 to) {
    const TrafficCollisionSpline* spline = &collision->splines[from];
    for(u32 i = spline->tails_begin; i < spline->tails_end; i++) {
        if(collision->tails[i].spline == to) {
            return collision->tails[i].offset;
        }
    }
    return INFINITY;
}

static void build_conflicts(TrafficCollision* collision, const TrafficMap* map) {
    TurnSamples* turns = mem_alloc(map->splines_count, sizeof(*turns));
    u32* turn_ids = mem_alloc(map->splines_count, sizeof(*turn_ids));
    u32 turn_count = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        if(map->splines[i].kind != TRAFFIC_TURN) {
            continue;
        }
        turn_ids[turn_count++] = i;
        TurnSamples* turn = &turns[i];
        turn->min = (Vec2){INFINITY, INFINITY};
        turn->max = (Vec2){-INFINITY, -INFINITY};
        for(u32 j = 0; j < TRAFFIC_SAMPLES; j++) {
            Vec2 point = traffic_spline_position(&map->splines[i], (f32)j / (TRAFFIC_SAMPLES - 1));
            turn->samples[j] = point;
            turn->min.x = MIN(turn->min.x, point.x);
            turn->min.y = MIN(turn->min.y, point.y);
            turn->max.x = MAX(turn->max.x, point.x);
            turn->max.y = MAX(turn->max.y, point.y);
        }
    }

    ConflictPair* pairs = NULL;
    u32 capacity = 0;
    u32 count = 0;
    u32* counts = mem_alloc(map->splines_count, sizeof(*counts));
    for(u32 i = 0; i < turn_count; i++) {
        u32 a = turn_ids[i];
        const TurnSamples* first = &turns[a];
        for(u32 j = i + 1; j < turn_count; j++) {
            u32 b = turn_ids[j];
            const TurnSamples* second = &turns[b];
            if(first->max.x + 2.65f < second->min.x || second->max.x + 2.65f < first->min.x ||
               first->max.y + 2.65f < second->min.y || second->max.y + 2.65f < first->min.y) {
                continue;
            }

            const f32 pitch = TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP;
            const f32 a_to_b = turn_separation(collision, a, b);
            const f32 b_to_a = turn_separation(collision, b, a);
            const f32* a_dist = &map->distances[a * TRAFFIC_SAMPLES];
            const f32* b_dist = &map->distances[b * TRAFFIC_SAMPLES];
            const f32 a_length = map->splines[a].length;
            const f32 b_length = map->splines[b].length;
            u32 a_end = 0;
            u32 b_end = 0;
            for(u32 x = 1; x < TRAFFIC_SAMPLES; x++) {
                for(u32 y = 1; y < TRAFFIC_SAMPLES; y++) {
                    if(!near_segments(first->samples[x - 1], first->samples[x],
                                      second->samples[y - 1], second->samples[y])) {
                        continue;
                    }
                    /* The following gap already covers adjacent parts of a continuous route. */
                    if(a_length - a_dist[x] + a_to_b + b_dist[y - 1] <= pitch ||
                       b_length - b_dist[y] + b_to_a + a_dist[x - 1] <= pitch) {
                        continue;
                    }
                    a_end = x;
                    b_end = MAX(b_end, y);
                }
            }
            if(a_end) {
                if(count == capacity) {
                    capacity = capacity ? capacity * 2 : 256;
                    pairs = grow(pairs, capacity, sizeof(*pairs));
                }
                pairs[count++] = (ConflictPair) {
                    .a = a,
                    .b = b,
                    .a_clear = map->distances[a * TRAFFIC_SAMPLES + a_end] + TRAFFIC_CAR_LENGTH,
                    .b_clear = map->distances[b * TRAFFIC_SAMPLES + b_end] + TRAFFIC_CAR_LENGTH
                };
                counts[a]++;
                counts[b]++;
            }
        }
    }
    free(turn_ids);
    free(turns);

    u32 offset = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        collision->splines[i].conflicts_begin = offset;
        offset += counts[i];
        collision->splines[i].conflicts_end = offset;
        counts[i] = collision->splines[i].conflicts_begin;
    }
    collision->conflict_count = offset;
    collision->conflicts = mem_alloc(MAX(offset, 1), sizeof(*collision->conflicts));
    for(u32 i = 0; i < count; i++) {
        ConflictPair pair = pairs[i];
        collision->conflicts[counts[pair.a]++] = (TrafficConflict){pair.b, pair.b_clear};
        collision->conflicts[counts[pair.b]++] = (TrafficConflict){pair.a, pair.a_clear};
    }
    free(pairs);
    free(counts);
}

static void visit_tails(TailTraversal* traversal, u32 spline, f32 offset) {
    if(offset >= TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP) {
        return;
    }
    if(traversal->stamps[spline] == traversal->stamp) {
        if(offset >= traversal->offsets[spline]) {
            return;
        }
    } else {
        traversal->stamps[spline] = traversal->stamp;
        traversal->visited[traversal->count++] = spline;
    }
    traversal->offsets[spline] = offset;
    const TrafficMap* map = traversal->map;
    const TrafficSpline* road = &map->splines[spline];
    for(u32 i = 0; i < road->outputs_count; i++) {
        visit_tails(traversal, map->outputs[map->offsets[spline] + i], offset + road->length);
    }
}

static void build_tails(TrafficCollision* collision, const TrafficMap* map) {
    TailTraversal traversal = {
        .map = map,
        .offsets = mem_alloc(map->splines_count, sizeof(f32)),
        .stamps = mem_alloc(map->splines_count, sizeof(u32)),
        .visited = mem_alloc(map->splines_count, sizeof(u32))
    };
    u32 capacity = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        traversal.count = 0;
        traversal.stamp = i + 1;
        for(u32 j = 0; j < map->splines[i].outputs_count; j++) {
            visit_tails(&traversal, map->outputs[map->offsets[i] + j], 0);
        }

        collision->splines[i].tails_begin = collision->tail_count;
        u32 end = collision->tail_count + traversal.count;
        if(end > capacity) {
            capacity = MAX(end, capacity * 2);
            collision->tails = grow(collision->tails, capacity, sizeof(*collision->tails));
        }
        for(u32 j = 0; j < traversal.count; j++) {
            u32 id = traversal.visited[j];
            collision->tails[collision->tail_count++] = (TrafficTail){id, traversal.offsets[id]};
        }
        collision->splines[i].tails_end = end;
    }
    free(traversal.offsets);
    free(traversal.stamps);
    free(traversal.visited);
}

static u64 reserve(TrafficCollision* collision, u64 size) {
    u64 offset = collision->bytes;
    collision->bytes += ALIGN(size, 16);
    return offset;
}

TrafficCollision* traffic_collision_build(const TrafficMap* map, u32 cars) {
    TracyCZoneN(zone, "Build collision map", 1);
    TrafficCollision* collision = mem_alloc(1, sizeof(*collision));
    collision->spline_count = map->splines_count;
    collision->splines = mem_alloc(collision->spline_count, sizeof(*collision->splines));
    for(u32 i = 0; i < collision->spline_count; i++) {
        collision->splines[i].length = map->splines[i].length;
    }
    build_tails(collision, map);
    build_conflicts(collision, map);

    reserve(collision, sizeof(collision->index));
    u64 metadata_bytes = (u64)collision->spline_count * sizeof(*collision->splines);
    u64 conflict_bytes = (u64)MAX(collision->conflict_count, 1) * sizeof(*collision->conflicts);
    u64 tail_bytes = (u64)collision->tail_count * sizeof(*collision->tails);
    collision->index.metadata = reserve(collision, metadata_bytes);
    collision->index.conflicts = reserve(collision, conflict_bytes);
    collision->index.tails = reserve(collision, tail_bytes);
    collision->index.requests = reserve(collision, (u64)collision->spline_count * sizeof(u32));
    collision->junction_bytes = collision->bytes;
    collision->next_cars = reserve(collision, (u64)cars * sizeof(TrafficCar));
    /* An even pass count returns the canonical items buffer after ping-pong sorting. */
    u32 max_fraction = (1u << TRAFFIC_KEY_BITS) - 1;
    u32 largest_key = ((collision->spline_count - 1) << TRAFFIC_KEY_BITS) | max_fraction;
    for(; largest_key; largest_key >>= 4) {
        collision->radix_passes++;
    }
    collision->radix_passes = ALIGN(collision->radix_passes, 2);

    collision->index.ranges = reserve(collision, (u64)collision->spline_count * 2 * sizeof(u32));
    collision->index.items = reserve(collision, (u64)cars * 2 * sizeof(u32));
    collision->other_items = reserve(collision, (u64)cars * 2 * sizeof(u32));
    collision->index.ranks = reserve(collision, (u64)cars * sizeof(u32));
    u32 scan_size = groups_for(cars, TRAFFIC_INDEX_GROUP) * 16;
    collision->prefix = reserve(collision, (u64)scan_size * sizeof(u32));
    collision->counts = reserve(collision, (u64)scan_size * sizeof(u32));
    for(u32 blocks = groups_for(scan_size, TRAFFIC_SCAN_GROUP); blocks > 1;
        blocks = groups_for(blocks, TRAFFIC_SCAN_GROUP)) {
        assert(collision->scan_count < ARRAY_SIZE(collision->scan));
        ScanLevel* level = &collision->scan[collision->scan_count++];
        level->totals = reserve(collision, (u64)blocks * sizeof(u32));
        level->prefix = reserve(collision, (u64)blocks * sizeof(u32));
    }

    TracyCZoneEnd(zone);
    return collision;
}

u64 traffic_collision_bytes(const TrafficCollision* collision) {
    return collision->bytes;
}

u64 traffic_collision_junction_bytes(const TrafficCollision* collision) {
    return collision->junction_bytes;
}

static GpuPipelineHandle load_compute(GpuContext* gpu, const char* path) {
    GpuPipelineInfo info = {.flags = GPU_PIPELINE_FLAG_COMPUTE};
    info.compute = asset_data(path, &info.compute_size);
    return gpu_compile_pipeline(gpu, &info);
}

TrafficCollisionPipelines traffic_collision_load_pipelines(GpuContext* gpu) {
    return (TrafficCollisionPipelines){
        .keys          = load_compute(gpu, "INDEX_KEYS"),
        .radix_count   = load_compute(gpu, "INDEX_RADIX_COUNT"),
        .radix_scatter = load_compute(gpu, "INDEX_RADIX_SCATTER"),
        .ranges        = load_compute(gpu, "INDEX_MARK_RANGES"),
        .scan_local    = load_compute(gpu, "INDEX_SCAN_LOCAL"),
        .scan_add      = load_compute(gpu, "INDEX_SCAN_ADD"),
        .requests      = load_compute(gpu, "COLLISION_REQUESTS"),
        .simulate      = load_compute(gpu, "SIMULATE")
    };
}

void traffic_collision_upload(
    TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push, const TrafficCollisionPipelines* pipelines
) {
    collision->pipelines = pipelines;
    u64 base = gpu_malloc(gpu, collision->bytes, 16);
    push->collision_address = base;
    push->next_cars_address = base + collision->next_cars;
    collision->index.metadata += base;
    collision->index.conflicts += base;
    collision->index.tails += base;
    collision->index.ranges += base;
    collision->index.items += base;
    collision->index.requests += base;
    collision->index.ranks += base;
    collision->counts += base;
    collision->prefix += base;
    collision->other_items += base;
    for(u32 i = 0; i < collision->scan_count; i++) {
        collision->scan[i].totals += base;
        collision->scan[i].prefix += base;
    }
    gpu_memcopy(gpu, &collision->index, sizeof(collision->index), base);
    u64 metadata_bytes = (u64)collision->spline_count * sizeof(*collision->splines);
    u64 conflict_bytes = (u64)collision->conflict_count * sizeof(*collision->conflicts);
    u64 tail_bytes = (u64)collision->tail_count * sizeof(*collision->tails);
    gpu_memcopy(gpu, collision->splines, metadata_bytes, collision->index.metadata);
    if(conflict_bytes) {
        gpu_memcopy(gpu, collision->conflicts, conflict_bytes, collision->index.conflicts);
    }
    gpu_memcopy(gpu, collision->tails, tail_bytes, collision->index.tails);

    printf(":: collisions: radix sorted, %llu device-local bytes, %u directed conflicts\n",
           (unsigned long long)collision->bytes, collision->conflict_count);
    TracyCPlotI("Collision memory bytes", collision->bytes);
}

void traffic_collision_destroy(TrafficCollision* collision) {
    free(collision->splines);
    free(collision->conflicts);
    free(collision->tails);
    free(collision);
}

static void dispatch(GpuContext* gpu, GpuPipelineHandle pipeline, const TrafficIndexPush* args, u32 threads, GpuTime stage) {
    gpu_cmd_bind_pipeline(gpu, pipeline);
    gpu_cmd_push_constants(gpu, args, sizeof(*args));
    gpu_cmd_dispatch(gpu, groups_for(args->count, threads), 1, 1);
    gpu_cmd_memory_barrier(gpu);
    gpu_cmd_timestamp(gpu, stage);
}

static void scan(const TrafficCollision* collision, GpuContext* gpu, u64 input, u64 output, u32 count, u32 depth) {
    u32 groups = groups_for(count, TRAFFIC_SCAN_GROUP);
    ScanLevel level = {0};
    if(groups > 1) {
        level = collision->scan[depth];
    }
    TrafficIndexPush args = {.input = input, .output = output, .scratch = level.totals, .count = count};
    dispatch(gpu, collision->pipelines->scan_local, &args, TRAFFIC_SCAN_GROUP, GPU_TIME_SCAN);
    if(groups > 1) {
        scan(collision, gpu, level.totals, level.prefix, groups, depth + 1);
        args.input = level.prefix;
        dispatch(gpu, collision->pipelines->scan_add, &args, TRAFFIC_SCAN_GROUP, GPU_TIME_ADD);
    }
}

void traffic_collision_record_index(
    const TrafficCollision* collision, GpuContext* gpu, const TrafficPushConstants* push
) {
    gpu_cmd_profile_begin(gpu, GPU_PROFILE_INDEX);
    TrafficIndexPush args = {
        .cars = push->cars_address,
        .metadata = collision->index.metadata,
        .count = push->cars_count,
        .groups = groups_for(push->cars_count, TRAFFIC_INDEX_GROUP)
    };
    args.output = collision->index.items;
    dispatch(gpu, collision->pipelines->keys, &args, TRAFFIC_INDEX_GROUP, GPU_TIME_KEYS);
    u64 input = collision->index.items;
    u64 output = collision->other_items;
    for(u32 pass = 0; pass < collision->radix_passes; pass++) {
        args.shift = pass * 4;
        args.input = input;
        args.output = collision->counts;
        dispatch(gpu, collision->pipelines->radix_count, &args, TRAFFIC_INDEX_GROUP, GPU_TIME_RADIX_COUNT);
        scan(collision, gpu, collision->counts, collision->prefix, args.groups * 16, 0);
        args.output = output;
        args.scratch = collision->prefix;
        dispatch(gpu, collision->pipelines->radix_scatter, &args, TRAFFIC_INDEX_GROUP, GPU_TIME_SCATTER);
        output = input;
        input = args.output;
    }
    assert(input == collision->index.items);
    gpu_cmd_fill(gpu, collision->index.ranges, (u64)collision->spline_count * 2 * sizeof(u32), 0);
    gpu_cmd_memory_barrier(gpu);
    gpu_cmd_timestamp(gpu, GPU_TIME_CLEAR_RANGES);
    args.input = input;
    args.output = collision->index.ranges;
    args.scratch = collision->index.ranks;
    dispatch(gpu, collision->pipelines->ranges, &args, TRAFFIC_INDEX_GROUP, GPU_TIME_RANGES);
    gpu_cmd_profile_end(gpu);
}

static void record_requests(const TrafficCollision* collision, GpuContext* gpu, const TrafficPushConstants* push) {
    gpu_cmd_profile_begin(gpu, GPU_PROFILE_REQUESTS);
    gpu_cmd_fill(gpu, collision->index.requests, (u64)collision->spline_count * sizeof(u32), U32_MAX);
    gpu_cmd_memory_barrier(gpu);
    gpu_cmd_timestamp(gpu, GPU_TIME_CLEAR_REQUESTS);
    gpu_cmd_bind_pipeline(gpu, collision->pipelines->requests);
    gpu_cmd_push_constants(gpu, push, sizeof(*push));
    gpu_cmd_dispatch(gpu, groups_for(push->cars_count, TRAFFIC_INDEX_GROUP), 1, 1);
    gpu_cmd_memory_barrier(gpu);
    gpu_cmd_timestamp(gpu, GPU_TIME_REQUESTS);
    gpu_cmd_profile_end(gpu);
}

static void record_simulation(const TrafficCollision* collision, GpuContext* gpu, const TrafficPushConstants* push) {
    gpu_cmd_bind_pipeline(gpu, collision->pipelines->simulate);
    gpu_cmd_push_constants(gpu, push, sizeof(*push));
    gpu_cmd_dispatch(gpu, groups_for(push->cars_count, TRAFFIC_SIM_GROUP), 1, 1);
    gpu_cmd_memory_barrier(gpu);
    gpu_cmd_timestamp(gpu, GPU_TIME_MOVE);
}

void traffic_simulate_tick(
    const TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push, b32 update_transforms
) {
    push->update_flags = update_transforms ? TRAFFIC_UPDATE_CARS | TRAFFIC_UPDATE_TRANSFORMS : TRAFFIC_UPDATE_CARS;
    traffic_collision_record_index(collision, gpu, push);
    record_requests(collision, gpu, push);

    gpu_cmd_profile_begin(gpu, GPU_PROFILE_SIMULATION);
    record_simulation(collision, gpu, push);
    gpu_cmd_profile_end(gpu);

    u64 current = push->cars_address;
    push->cars_address = push->next_cars_address;
    push->next_cars_address = current;
}

void traffic_simulate_transforms(const TrafficCollision* collision, GpuContext* gpu, TrafficPushConstants* push) {
    push->update_flags = TRAFFIC_UPDATE_TRANSFORMS;
    record_simulation(collision, gpu, push);
}

static u32 lane_slots(const TrafficSpline* spline) {
    if(spline->kind != TRAFFIC_LANE || spline->length <= TRAFFIC_CAR_LENGTH) {
        return 0;
    }
    f32 pitch = TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP + 0.02f;
    return 1 + (u32)((spline->length - TRAFFIC_CAR_LENGTH - 0.01f) / pitch);
}

u32 traffic_cars_capacity(const TrafficMap* map) {
    u32 slots = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        slots += lane_slots(&map->splines[i]);
    }
    return slots;
}

void traffic_cars_seed_packed(const TrafficMap* map, TrafficCar* cars, u32 count, u32 seed) {
    u32 slots = traffic_cars_capacity(map);
    assert(count <= slots);
    u32 random = seed ? seed : 1;
    u32 spline = 0;
    u32 offset = 0;
    u32 end = lane_slots(&map->splines[spline]);
    for(u32 i = 0; i < count; i++) {
        u32 low = (u64)i * slots / count;
        u32 high = (u64)(i + 1) * slots / count;
        u32 slot = low + traffic_random(&random) % (high - low);
        while(slot >= end) {
            spline++;
            offset = end;
            end += lane_slots(&map->splines[spline]);
        }
        const TrafficSpline* road = &map->splines[spline];
        f32 pitch = TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP + 0.02f;
        cars[i] = (TrafficCar) {
            .spline_id = spline,
            .random = traffic_random(&random),
            .distance = TRAFFIC_CAR_LENGTH + (slot - offset) * pitch,
            .desired_speed = 10.0f + (f32)(traffic_random(&random) % 600) / 100.0f
        };
        cars[i].next_id = map->outputs[map->offsets[spline] + traffic_random(&cars[i].random) % road->outputs_count];
        cars[i].speed = MIN(cars[i].desired_speed, road->speed);
    }
    for(u32 i = count - 1; i > 0; i--) {
        u32 j = traffic_random(&random) % (i + 1);
        TrafficCar car = cars[i];
        cars[i] = cars[j];
        cars[j] = car;
    }
}
