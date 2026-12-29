#include "traffic.h"
#include <errno.h>

#define MAP_MAX_SPLINES (16384)
#define MAP_MAX_SIGNALS (4096)
#define MAP_MAX_OUTPUTS (16)

typedef struct {
    u32 from, to;
} TrafficLink;

u32 traffic_random(u32* state) {
    u32 x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

Vec2 traffic_spline_position(const TrafficSpline* s, f32 t) {
    f32 u = 1.0f - t;
    return (Vec2) {
        u * u * u * s->p0.x + 3 * u * u * t * s->p1.x + 3 * u * t * t * s->p2.x + t * t * t * s->p3.x,
        u * u * u * s->p0.y + 3 * u * u * t * s->p1.y + 3 * u * t * t * s->p2.y + t * t * t * s->p3.y
    };
}

static f32 distance(Vec2 a, Vec2 b) {
    return hypotf(a.x - b.x, a.y - b.y);
}

static b32 parse_u32(const char* token, u32* value) {
    if(*token == '-') {
        return FALSE;
    }
    char* end;
    errno = 0;
    unsigned long long parsed = strtoull(token, &end, 10);
    if(errno || *end || parsed > U32_MAX) {
        return FALSE;
    }
    *value = (u32)parsed;
    return TRUE;
}

static b32 parse_f32(const char* token, f32* value) {
    char* end;
    errno = 0;
    *value = strtof(token, &end);
    return !errno && !*end && isfinite(*value);
}

/* Reachability in both directions verifies that no allowed walk can become
   trapped in a disconnected component. No recursive traversal on host/GPU. */
static b32 connected(const TrafficMap* map, const TrafficLink* links, b32 reverse) {
    u32* counts = mem_alloc(map->splines_count + 1, sizeof(u32));
    u32* edges = mem_alloc(map->outputs_count, sizeof(u32));
    u32* cursor = mem_alloc(map->splines_count, sizeof(u32));
    u32* queue = mem_alloc(map->splines_count, sizeof(u32));
    u8* seen = mem_alloc(map->splines_count, 1);
    for(u32 i = 0; i < map->outputs_count; i++) {
        counts[(reverse ? links[i].to : links[i].from) + 1]++;
    }
    for(u32 i = 1; i <= map->splines_count; i++) {
        counts[i] += counts[i - 1];
    }
    memcpy(cursor, counts, map->splines_count * sizeof(u32));
    for(u32 i = 0; i < map->outputs_count; i++) {
        u32 from = reverse ? links[i].to : links[i].from;
        edges[cursor[from]++] = reverse ? links[i].from : links[i].to;
    }
    u32 head = 0, tail = 1;
    seen[0] = 1;
    while(head < tail) {
        u32 id = queue[head++];
        for(u32 i = counts[id]; i < counts[id + 1]; i++) {
            u32 next = edges[i];
            if(!seen[next]) {
                seen[next] = 1;
                queue[tail++] = next;
            }
        }
    }
    free(counts);
    free(edges);
    free(cursor);
    free(queue);
    free(seen);
    return tail == map->splines_count;
}

b32 traffic_map_load(TrafficMap* map, const char* path) {
    TracyCZoneN(zone, "Load map", 1);
    memset(map, 0, sizeof(*map));
    u64 size;
    char* external = path ? file_read(path, &size) : NULL;
    if(path && !external) {
        TracyCZoneEnd(zone);
        return FALSE;
    }
    const char* text = external ? external : asset_data("CITY", &size);
    const char* end = text + size;
    map->splines = mem_alloc(MAP_MAX_SPLINES, sizeof(*map->splines));
    map->signals = mem_alloc(MAP_MAX_SIGNALS, sizeof(*map->signals));
    TrafficLink* links = mem_alloc(MAP_MAX_SPLINES * MAP_MAX_OUTPUTS, sizeof(*links));
    char line[2048];
    u32 line_number = 0;
    b32 has_header = FALSE;
    b32 ok = FALSE;
    const char* error = "invalid record";

#define MAP_REQUIRE(expr, reason) \
    do {                          \
        if(!(expr)) {             \
            error = (reason);     \
            goto done;            \
        }                         \
    } while(0)

    while(text < end) {
        line_number++;
        const char* newline = memchr(text, '\n', (size_t)(end - text));
        size_t length = (size_t)((newline ? newline : end) - text);
        MAP_REQUIRE(length < sizeof(line), "line too long");
        memcpy(line, text, length);
        line[length] = 0;
        text = newline ? newline + 1 : end;
        char* comment = strchr(line, '#');
        if(comment) {
            *comment = 0;
        }
        char* tokens[32];
        u32 token_count = 0;
        for(char* token = strtok(line, " \t\r\n"); token; token = strtok(NULL, " \t\r\n")) {
            MAP_REQUIRE(token_count < ARRAY_SIZE(tokens), "too many fields");
            tokens[token_count++] = token;
        }
        if(!token_count) {
            continue;
        }
        if(!has_header) {
            MAP_REQUIRE(
                token_count == 2 && !strcmp(tokens[0], "traffic") && !strcmp(tokens[1], "1"),
                "expected traffic 1 header"
            );
            has_header = TRUE;
        } else if(!strcmp(tokens[0], "signal")) {
            u32 id;
            MAP_REQUIRE(
                (token_count == 6 || token_count == 7) && parse_u32(tokens[1], &id),
                "signal: expected id period offset green_begin green_end [yellow_end]"
            );
            MAP_REQUIRE(id == map->signals_count && id < MAP_MAX_SIGNALS, "signal IDs must be consecutive from zero");
            TrafficSignal* signal = &map->signals[map->signals_count++];
            MAP_REQUIRE(
                parse_f32(tokens[2], &signal->period) &&
                parse_f32(tokens[3], &signal->offset) &&
                parse_f32(tokens[4], &signal->green_begin) &&
                parse_f32(tokens[5], &signal->green_end),
                "invalid signal number"
            );
            signal->yellow_end = signal->green_end;
            MAP_REQUIRE(token_count == 6 || parse_f32(tokens[6], &signal->yellow_end), "invalid yellow end");
            MAP_REQUIRE(
                signal->period >= TRAFFIC_STEP && signal->period <= 3600 &&
                signal->offset >= 0 && signal->offset < signal->period &&
                signal->green_begin >= 0 && signal->green_end > signal->green_begin &&
                signal->yellow_end >= signal->green_end && signal->yellow_end <= signal->period,
                "invalid signal interval"
            );
        } else if(!strcmp(tokens[0], "spline")) {
            u32 id;
            MAP_REQUIRE(
                token_count == 14 && parse_u32(tokens[1], &id),
                "spline: expected id lane|turn signal|- speed width x0 y0 x1 y1 x2 y2 x3 y3"
            );
            MAP_REQUIRE(id == map->splines_count && id < MAP_MAX_SPLINES, "spline IDs must be consecutive from zero");
            TrafficSpline* spline = &map->splines[map->splines_count++];
            MAP_REQUIRE(!strcmp(tokens[2], "lane") || !strcmp(tokens[2], "turn"), "unknown spline kind");
            spline->kind = !strcmp(tokens[2], "turn") ? TRAFFIC_TURN : TRAFFIC_LANE;
            spline->signal_id = TRAFFIC_NO_SIGNAL;
            if(strcmp(tokens[3], "-")) {
                MAP_REQUIRE(parse_u32(tokens[3], &spline->signal_id), "invalid signal ID");
            }
            MAP_REQUIRE(
                parse_f32(tokens[4], &spline->speed) && parse_f32(tokens[5], &spline->width),
                "invalid speed/width"
            );
            MAP_REQUIRE(
                spline->speed > 0 && spline->speed <= TRAFFIC_MAX_SPEED && spline->width > 0 && spline->width <= 10,
                "speed must be (0,40], width (0,10]"
            );
            Vec2* points[] = {&spline->p0, &spline->p1, &spline->p2, &spline->p3};
            for(u32 j = 0; j < 4; j++) {
                MAP_REQUIRE(
                    parse_f32(tokens[6 + j * 2], &points[j]->x) && parse_f32(tokens[7 + j * 2], &points[j]->y),
                    "invalid control point"
                );
                MAP_REQUIRE(
                    fabsf(points[j]->x) <= 100000 && fabsf(points[j]->y) <= 100000,
                    "coordinate exceeds 100000 metres"
                );
            }
        } else if(!strcmp(tokens[0], "link")) {
            MAP_REQUIRE(
                token_count == 3 && map->outputs_count < MAP_MAX_SPLINES * MAP_MAX_OUTPUTS,
                "link: expected from to"
            );
            TrafficLink* link = &links[map->outputs_count++];
            MAP_REQUIRE(parse_u32(tokens[1], &link->from) && parse_u32(tokens[2], &link->to), "invalid link ID");
        } else {
            MAP_REQUIRE(FALSE, "unknown record type");
        }
    }

    MAP_REQUIRE(has_header && map->splines_count && map->outputs_count, "empty map");
    map->offsets = mem_alloc(map->splines_count, sizeof(u32));
    map->outputs = mem_alloc(map->outputs_count, sizeof(u32));
    map->distances = mem_alloc((size_t)map->splines_count * TRAFFIC_SAMPLES, sizeof(f32));
    for(u32 i = 0; i < map->outputs_count; i++) {
        MAP_REQUIRE(
            links[i].from < map->splines_count && links[i].to < map->splines_count,
            "link references missing spline"
        );
        TrafficSpline* from = &map->splines[links[i].from];
        TrafficSpline* to = &map->splines[links[i].to];
        MAP_REQUIRE(++from->outputs_count <= MAP_MAX_OUTPUTS, "too many outgoing links (maximum 16)");
        MAP_REQUIRE(distance(from->p3, to->p0) < 0.01f, "linked endpoints do not meet");
        Vec2 a = {from->p3.x - from->p2.x, from->p3.y - from->p2.y};
        Vec2 b = {to->p1.x - to->p0.x, to->p1.y - to->p0.y};
        f32 norm = hypotf(a.x, a.y) * hypotf(b.x, b.y);
        MAP_REQUIRE(
            norm > 0.000001f && (a.x * b.x + a.y * b.y) / norm > 0.99f,
            "linked tangents must align (no sharp turns/U-turns)"
        );
    }

    u32 offset = 0, lane_count = 0;
    map->bounds_min = (Vec2){INFINITY, INFINITY};
    map->bounds_max = (Vec2){-INFINITY, -INFINITY};
    for(u32 i = 0; i < map->splines_count; i++) {
        TrafficSpline* s = &map->splines[i];
        MAP_REQUIRE(s->outputs_count, "dead end: every spline needs an outgoing link");
        MAP_REQUIRE(
            s->signal_id == TRAFFIC_NO_SIGNAL || s->signal_id < map->signals_count,
            "spline references missing signal"
        );
        MAP_REQUIRE(
            s->kind != TRAFFIC_LANE || s->signal_id == TRAFFIC_NO_SIGNAL,
            "place entry signals on turn splines"
        );
        lane_count += s->kind == TRAFFIC_LANE;
        map->offsets[i] = offset;
        offset += s->outputs_count;
        s->outputs_count = 0;
        Vec2 previous = s->p0;
        f32* samples = &map->distances[i * TRAFFIC_SAMPLES];
        for(u32 j = 0; j < TRAFFIC_SAMPLES; j++) {
            f32 t = (f32)j / (TRAFFIC_SAMPLES - 1);
            Vec2 p = traffic_spline_position(s, t);
            if(j) {
                f32 step = distance(previous, p);
                MAP_REQUIRE(step > 0.00001f, "degenerate spline sample");
                samples[j] = samples[j - 1] + step;
            }
            map->bounds_min.x = MIN(map->bounds_min.x, p.x - s->width);
            map->bounds_min.y = MIN(map->bounds_min.y, p.y - s->width);
            map->bounds_max.x = MAX(map->bounds_max.x, p.x + s->width);
            map->bounds_max.y = MAX(map->bounds_max.y, p.y + s->width);
            previous = p;
        }
        s->length = samples[TRAFFIC_SAMPLES - 1];
        /* Enforces at most one boundary crossing per fixed step, including
           overshoot carried into the next spline. */
        MAP_REQUIRE(s->length >= 1.0f, "spline shorter than 1 metre");
    }

    MAP_REQUIRE(lane_count, "map must contain a lane for initial car placement");
    for(u32 i = 0; i < map->outputs_count; i++) {
        TrafficSpline* s = &map->splines[links[i].from];
        u32 start = map->offsets[links[i].from];
        for(u32 j = 0; j < s->outputs_count; j++) {
            MAP_REQUIRE(map->outputs[start + j] != links[i].to, "duplicate link");
        }
        map->outputs[start + s->outputs_count++] = links[i].to;
    }
    MAP_REQUIRE(
        connected(map, links, FALSE) && connected(map, links, TRUE),
        "spline graph must be strongly connected"
    );
    ok = TRUE;

    done: {
        free(external);
        free(links);
        if(!ok) {
            fprintf(stderr, ":! %s:%u: %s\n", path ? path : "CITY", line_number, error);
            traffic_map_destroy(map);
        }
        TracyCZoneEnd(zone);
        return ok;
    }
}
#undef MAP_REQUIRE

void traffic_map_destroy(TrafficMap* map) {
    free(map->splines);
    free(map->signals);
    free(map->offsets);
    free(map->outputs);
    free(map->distances);
    memset(map, 0, sizeof(*map));
}

typedef struct {
    u32 a;
    u32 b;
} JunctionLink;

static u32 junction_root(u32* parents, u32 endpoint) {
    while(parents[endpoint] != endpoint) {
        parents[endpoint] = parents[parents[endpoint]];
        endpoint = parents[endpoint];
    }
    return endpoint;
}

static void join_endpoints(u32* parents, u32 first, u32 second) {
    parents[junction_root(parents, second)] = junction_root(parents, first);
}

static int compare_junction_links(const void* first, const void* second) {
    const JunctionLink* a = first;
    const JunctionLink* b = second;
    if(a->a != b->a) {
        return a->a < b->a ? -1 : 1;
    }
    return (a->b > b->b) - (a->b < b->b);
}

u32 traffic_map_crossroads(const TrafficMap* map) {
    u32 endpoint_count = 2 * map->splines_count;
    u32* parents = mem_alloc(endpoint_count, sizeof(*parents));
    for(u32 i = 0; i < endpoint_count; i++) {
        parents[i] = i;
    }

    /* Turn paths connect lane ends within a junction. Travel lanes connect separate junctions. */
    for(u32 i = 0; i < map->splines_count; i++) {
        const TrafficSpline* spline = &map->splines[i];
        u32 end = 2 * i + 1;
        if(spline->kind == TRAFFIC_TURN) {
            join_endpoints(parents, 2 * i, end);
        }
        for(u32 j = 0; j < spline->outputs_count; j++) {
            u32 next = map->outputs[map->offsets[i] + j];
            join_endpoints(parents, end, 2 * next);
        }
    }

    JunctionLink* links = mem_alloc(map->splines_count, sizeof(*links));
    u32 link_count = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        if(map->splines[i].kind == TRAFFIC_LANE) {
            u32 a = junction_root(parents, 2 * i);
            u32 b = junction_root(parents, 2 * i + 1);
            if(a != b) {
                links[link_count++] = (JunctionLink){MIN(a, b), MAX(a, b)};
            }
        }
    }

    /* Count a neighboring junction once even when several directed lanes go there. */
    qsort(links, link_count, sizeof(*links), compare_junction_links);
    u32* degree = mem_alloc(endpoint_count, sizeof(*degree));
    for(u32 i = 0; i < link_count; i++) {
        JunctionLink link = links[i];
        if(i == 0 || link.a != links[i - 1].a || link.b != links[i - 1].b) {
            degree[link.a]++;
            degree[link.b]++;
        }
    }

    u32 crossroads = 0;
    for(u32 i = 0; i < endpoint_count; i++) {
        crossroads += degree[i] >= 3;
    }
    free(degree);
    free(links);
    free(parents);
    return crossroads;
}

void traffic_map_upload(TrafficMap* map, GpuContext* gpu, TrafficPushConstants* push) {
    TracyCZoneN(zone, "Upload map", 1);
    u64 outputs_size = (u64)map->outputs_count * sizeof(u32);
    u64 distances_size = (u64)map->splines_count * TRAFFIC_SAMPLES * sizeof(f32);
    u64 outputs = gpu_malloc(gpu, outputs_size, 16);
    u64 distances = gpu_malloc(gpu, distances_size, 16);
    gpu_memcopy(gpu, map->outputs, outputs_size, outputs);
    gpu_memcopy(gpu, map->distances, distances_size, distances);
    for(u32 i = 0; i < map->splines_count; i++) {
        map->splines[i].outputs_address = outputs + (u64)map->offsets[i] * sizeof(u32);
        map->splines[i].distances_address = distances + (u64)i * TRAFFIC_SAMPLES * sizeof(f32);
    }
    u64 size = (u64)map->splines_count * sizeof(TrafficSpline);
    push->splines_address = gpu_malloc(gpu, size, 16);
    gpu_memcopy(gpu, map->splines, size, push->splines_address);
    push->splines_count = map->splines_count;
    if(map->signals_count) {
        size = (u64)map->signals_count * sizeof(TrafficSignal);
        push->signals_address = gpu_malloc(gpu, size, 16);
        gpu_memcopy(gpu, map->signals, size, push->signals_address);
    }
    TracyCZoneEnd(zone);
}

typedef struct {
    Vec2 left;
    Vec2 right;
} RoadSection;

static RoadSection road_section(const TrafficSpline* spline, f32 t) {
    Vec2 center = traffic_spline_position(spline, t);
    f32 u = 1.0f - t;
    Vec2 tangent = {
        3 * u * u * (spline->p1.x - spline->p0.x) + 6 * u * t * (spline->p2.x - spline->p1.x) +
            3 * t * t * (spline->p3.x - spline->p2.x),
        3 * u * u * (spline->p1.y - spline->p0.y) + 6 * u * t * (spline->p2.y - spline->p1.y) +
            3 * t * t * (spline->p3.y - spline->p2.y)
    };
    f32 length_squared = tangent.x * tangent.x + tangent.y * tangent.y;
    if(length_squared < 1e-10f) {
        tangent = (Vec2){spline->p3.x - spline->p0.x, spline->p3.y - spline->p0.y};
        length_squared = tangent.x * tangent.x + tangent.y * tangent.y;
    }

    f32 scale = spline->width * 0.5f / sqrtf(MAX(length_squared, 1e-10f));
    Vec2 edge = {-tangent.y * scale, tangent.x * scale};
    return (RoadSection) {
        .left  = {center.x + edge.x, center.y + edge.y},
        .right = {center.x - edge.x, center.y - edge.y}
    };
}

static f32 chord_error_squared(Vec2 point, Vec2 first, Vec2 last) {
    Vec2 chord = {last.x - first.x, last.y - first.y};
    Vec2 delta = {point.x - first.x, point.y - first.y};
    f32 length_squared = chord.x * chord.x + chord.y * chord.y;
    f32 along = (delta.x * chord.x + delta.y * chord.y) / MAX(length_squared, 1e-10f);
    along = MAX(0.0f, MIN(along, 1.0f));
    delta.x -= along * chord.x;
    delta.y -= along * chord.y;
    return delta.x * delta.x + delta.y * delta.y;
}

static void emit_road(const RoadSection* sections, u32 first, u32 last, u32 signal_id, TrafficRoadQuad* quads, u32* count) {
    /* Keep both ribbon edges within two centimetres of the sampled curve. */
    f32 largest_error = 0.02f * 0.02f;
    u32 split = first;
    for(u32 i = first + 1; i < last; i++) {
        f32 left = chord_error_squared(sections[i].left, sections[first].left, sections[last].left);
        f32 right = chord_error_squared(sections[i].right, sections[first].right, sections[last].right);
        f32 error = MAX(left, right);
        if(error > largest_error) {
            largest_error = error;
            split = i;
        }
    }
    if(split != first) {
        emit_road(sections, first, split, signal_id, quads, count);
        emit_road(sections, split, last, signal_id, quads, count);
        return;
    }

    quads[(*count)++] = (TrafficRoadQuad){
        .start_right = sections[first].right,
        .start_left  = sections[first].left,
        .end_right   = sections[last].right,
        .end_left    = sections[last].left,
        .signal_id   = signal_id
    };
}

TrafficRoadQuad* traffic_road_quads(const TrafficMap* map, u32* count) {
    TracyCZoneN(zone, "Build road mesh", 1);
    size_t max_quads = (size_t)map->splines_count * (TRAFFIC_SAMPLES - 1);
    TrafficRoadQuad* quads = mem_alloc(max_quads, sizeof(*quads));
    *count = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        RoadSection sections[TRAFFIC_SAMPLES];
        for(u32 j = 0; j < TRAFFIC_SAMPLES; j++) {
            f32 t = (f32)j / (TRAFFIC_SAMPLES - 1);
            sections[j] = road_section(&map->splines[i], t);
        }
        emit_road(sections, 0, TRAFFIC_SAMPLES - 1, map->splines[i].signal_id, quads, count);
    }
    TracyCZoneEnd(zone);
    return quads;
}

void traffic_cars_seed_overlapping(const TrafficMap* map, TrafficCar* cars, u32 count, u32 seed) {
    TracyCZoneN(zone, "Initialize cars", 1);
    u32* lanes = mem_alloc(map->splines_count, sizeof(u32));
    u32 lanes_count = 0;
    for(u32 i = 0; i < map->splines_count; i++) {
        if(map->splines[i].kind == TRAFFIC_LANE) {
            lanes[lanes_count++] = i;
        }
    }
    u32 random = seed ? seed : 1;
    for(u32 i = 0; i < count; i++) {
        TrafficCar* car = &cars[i];
        memset(car, 0, sizeof(*car));
        car->spline_id = lanes[traffic_random(&random) % lanes_count];
        const TrafficSpline* s = &map->splines[car->spline_id];
        car->random = traffic_random(&random);
        car->next_id = map->outputs[map->offsets[car->spline_id] + traffic_random(&car->random) % s->outputs_count];
        car->distance = (f32)(traffic_random(&random) & 0xFFFFFFu) / 16777216.0f * s->length;
        car->desired_speed = 10.0f + (f32)(traffic_random(&random) % 600) / 100.0f;
        car->speed = MIN(car->desired_speed, s->speed);
    }
    free(lanes);
    TracyCZoneEnd(zone);
}
