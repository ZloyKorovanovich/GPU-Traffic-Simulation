#include "collision.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <errno.h>

static f32 scroll_zoom = 1.0f;

static void scroll_callback(GLFWwindow* window, f64 x, f64 y) {
    (void)window;
    (void)x;
    scroll_zoom *= powf(1.12f, (f32)y);
}

static u32 argument_u32(const char* text, u32 min, u32 max) {
    char* end;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    if(errno || !*text || *text == '-' || *end || value < min || value > max) {
        fatal("invalid numeric argument");
    }
    return (u32)value;
}

static GpuPipelineHandle load_draw_pipeline(GpuContext* gpu, const char* vertex, const char* fragment, GpuPipelineFlags flags) {
    GpuPipelineInfo info = {0};
    info.flags = flags;
    info.vertex = asset_data(vertex, &info.vertex_size);
    info.fragment = asset_data(fragment, &info.fragment_size);
    return gpu_compile_pipeline(gpu, &info);
}

typedef struct {
    char text[HUD_PANELS][HUD_ROWS][HUD_COLUMNS];
    f64  average[HUD_PANELS][HUD_ROWS];
    b32  ready;
} FrameHud;

typedef struct {
    f64 input, simulation, drawing;
    u32 steps;
} CpuTimes;

static void hud_copy_row(char* row, const char* text) {
    memset(row, ' ', HUD_COLUMNS);
    memcpy(row, text, MIN(strlen(text), HUD_COLUMNS));
}

static void hud_count_row(char* row, const char* label, u32 count, u64 bytes) {
    const u64 kib = 1024;
    char memory[16];
    if(bytes >= 1024 * MB) {
        snprintf(memory, sizeof(memory), "%.1f GiB", (f64)bytes / (1024 * MB));
    } else if(bytes >= MB) {
        snprintf(memory, sizeof(memory), "%.1f MiB", (f64)bytes / MB);
    } else if(bytes >= kib) {
        snprintf(memory, sizeof(memory), "%.1f KiB", (f64)bytes / kib);
    } else {
        snprintf(memory, sizeof(memory), "%llu B", (unsigned long long)bytes);
    }

    char text[HUD_COLUMNS + 1];
    snprintf(text, sizeof(text), "%-10.10s%7u %10.10s", label, MIN(count, 9999999u), memory);
    hud_copy_row(row, text);
}

static void hud_timings(FrameHud* hud, f64 interval, CpuTimes cpu, const GpuTimings* gpu) {
    static const char* labels[HUD_PANELS][HUD_ROWS] = {
        {"FRAME", NULL, NULL, NULL, "GPU FRAME", "TICKS", "GPU TICK"},
        {"CPU ms", "INPUT", "FENCE", "ACQUIRE", "SETUP", "SIM REC", "DRAW REC", "SUBMIT", "PRESENT"},
        {"SIM ms", "KEYS", "SORT", "CLR IDX", "RANGES", "CLR REQ", "REQUESTS", "MOVE"},
        {"SORT ms", "COUNT", "SCAN", "ADD", "SCATTER"},
        {"DRAW ms", "ROADS", "SPLINES", "CARS", "HUD"}
    };
    const f64* ms = gpu->ms;
    f64 sample[HUD_PANELS][HUD_ROWS] = {
        {interval * 1000, 0, 0, 0, 0, cpu.steps},
        {0, cpu.input, gpu->fence, gpu->acquire, gpu->setup, cpu.simulation, cpu.drawing, gpu->submit, gpu->present},
        {0, ms[GPU_TIME_KEYS], 0, ms[GPU_TIME_CLEAR_RANGES], ms[GPU_TIME_RANGES],
         ms[GPU_TIME_CLEAR_REQUESTS], ms[GPU_TIME_REQUESTS], ms[GPU_TIME_MOVE]},
        {0, ms[GPU_TIME_RADIX_COUNT], ms[GPU_TIME_SCAN], ms[GPU_TIME_ADD], ms[GPU_TIME_SCATTER]},
        {0, ms[GPU_TIME_ROADS], ms[GPU_TIME_LINES], ms[GPU_TIME_CARS], ms[GPU_TIME_HUD]}
    };
    /* Sort is a subtotal of simulation. Count it only once in the GPU total. */
    for(u32 panel = 1; panel < HUD_PANELS; panel++) {
        for(u32 row = 1; row < HUD_ROWS; row++) {
            sample[panel][0] += sample[panel][row];
        }
    }
    sample[HUD_SIM][2] = sample[HUD_SORT][0];
    sample[HUD_SIM][0] += sample[HUD_SORT][0];
    sample[HUD_SUMMARY][4] = sample[HUD_SIM][0] + sample[HUD_DRAW][0];

    f64 weight = hud->ready ? 1 - exp(-interval / 0.25) : 1;
    hud->ready = interval >= 0;
    if(hud->ready) {
        for(u32 panel = 0; panel < HUD_PANELS; panel++) {
            for(u32 row = 0; row < HUD_ROWS; row++) {
                f64* avg = &hud->average[panel][row];
                *avg += (sample[panel][row] - *avg) * weight;
            }
        }
    }
    f64 ticks = hud->average[HUD_SUMMARY][5];
    hud->average[HUD_SUMMARY][6] = ticks > 0.0005 ? hud->average[HUD_SIM][0] / ticks : 0;
    for(u32 panel = 0; panel < HUD_PANELS; panel++) {
        for(u32 row = 0; row < HUD_ROWS; row++) {
            const char* label = labels[panel][row];
            if(!label) {
                continue;
            }
            b32 device = panel >= HUD_SIM || (panel == HUD_SUMMARY && (row == 4 || row == 6));
            char value[16] = "--";
            if(hud->ready && (!device || gpu->timestamps)) {
                f64 avg = hud->average[panel][row];
                snprintf(value, sizeof(value), "%.*f", avg > 0 && avg < 0.001 ? 5 : 3, MIN(avg, 9999.999));
            }
            const char* unit = panel == 0 && row != 5 ? " ms" : "";
            snprintf(hud->text[panel][row], HUD_COLUMNS, "%-*s%8s%s", panel ? 8 : 10, label, value, unit);
        }
    }
}

int main(int argc, char** argv) {
#ifdef TRACY_ENABLE
    TracyCSetThreadName("Main");
#endif
    const char* map_path     = NULL;
    u32         cars_count   = 1000;
    u32         seed         = 1;
    u32         frames_limit = 0;

    b32 debug     = FALSE;
    b32 hidden    = FALSE;
    b32 fixed     = FALSE;
    b32 check_map = FALSE;
    b32 overlap_stress = FALSE;
    for(i32 i = 1; i < argc; i++) {
        if(!strcmp(argv[i], "--debug")) {
            debug = TRUE;
        } else if(!strcmp(argv[i], "--hidden")) {
            hidden = TRUE;
        } else if(!strcmp(argv[i], "--fixed")) {
            fixed = TRUE;
        } else if(!strcmp(argv[i], "--check-map")) {
            check_map = TRUE;
        } else if(!strcmp(argv[i], "--overlap-stress")) {
            overlap_stress = TRUE;
        } else if(!strcmp(argv[i], "--collision") && i + 1 < argc && !strcmp(argv[i + 1], "sorted")) {
            i++; /* The previous explicit spelling still works. */
        } else if(!strcmp(argv[i], "--map") && i + 1 < argc) {
            map_path = argv[++i];
        } else if(!strcmp(argv[i], "--cars") && i + 1 < argc) {
            cars_count = argument_u32(argv[++i], 1, 1000000);
        } else if(!strcmp(argv[i], "--seed") && i + 1 < argc) {
            seed = argument_u32(argv[++i], 1, U32_MAX);
        } else if(!strcmp(argv[i], "--frames") && i + 1 < argc) {
            frames_limit = argument_u32(argv[++i], 1, U32_MAX);
        } else if(!strcmp(argv[i], "--help")) {
            puts(
                "traffic [--map file] [--cars 1..1000000] [--seed n] [--debug]\n"
                "        [--frames n] [--fixed] [--hidden] [--check-map]\n"
                "        [--overlap-stress]\n"
                "Space pause; R reset; WASD/arrows pan; wheel/+/- zoom; Home fit; Esc close."
            );
            return 0;
        } else {
            fatal("unknown or incomplete argument; use --help");
        }
    }

    TrafficMap map;
    if(!traffic_map_load(&map, map_path)) {
        return 1;
    }
    u32 crossroads = traffic_map_crossroads(&map);
    printf(":: map: %u splines, %u links, %u signals, %u crossroads\n",
           map.splines_count, map.outputs_count, map.signals_count, crossroads);
    if(check_map) {
        traffic_map_destroy(&map);
        return 0;
    }

    u32 capacity = traffic_cars_capacity(&map);
    if(!overlap_stress && cars_count > capacity) {
        fprintf(stderr, ":! Map has %u non-overlapping start slots. Use fewer cars or --overlap-stress.\n", capacity);
        traffic_map_destroy(&map);
        return 1;
    }
    TrafficCollision* collision = traffic_collision_build(&map, cars_count);
    u32 road_quad_count;
    TrafficRoadQuad* roads = traffic_road_quads(&map, &road_quad_count);
    u64 roads_size = (u64)road_quad_count * sizeof(*roads);
    u64 cars_size = (u64)cars_count * sizeof(TrafficCar);
    u64 transforms_size = (u64)cars_count * sizeof(TrafficTransform);
    u64 splines_size = (u64)map.splines_count * sizeof(TrafficSpline);
    u64 distances_size = (u64)map.splines_count * TRAFFIC_SAMPLES * sizeof(f32);
    u64 outputs_size = (u64)map.outputs_count * sizeof(u32);
    u64 signals_size = (u64)map.signals_count * sizeof(TrafficSignal);
    u64 collision_bytes = traffic_collision_bytes(collision);
    u64 junction_index_bytes = traffic_collision_junction_bytes(collision);
    u64 segment_bytes = ALIGN(splines_size, 16) + ALIGN(distances_size, 16) +
                        ALIGN(outputs_size, 16) + ALIGN(roads_size, 16);
    u64 crossroads_bytes = ALIGN(signals_size, 16) + junction_index_bytes;
    u64 car_bytes = 2 * ALIGN(cars_size, 16) + ALIGN(transforms_size, 16) +
                    (collision_bytes - junction_index_bytes);
    FrameHud hud = {0};
    u64 heap_size = segment_bytes + crossroads_bytes + car_bytes;
    if(TRAFFIC_PROFILING) {
        heap_size += sizeof(hud.text);
        hud_count_row(hud.text[0][1], "CARS", cars_count, car_bytes);
        hud_count_row(hud.text[0][2], "SEGMENTS", map.splines_count, segment_bytes);
        hud_count_row(hud.text[0][3], "CROSSROADS", crossroads, crossroads_bytes);
    }
    GpuInitInfo info = {
        .window_name      = "Traffic",
        .window_width     = 1280,
        .window_height    = 800,
        .malloc_heap_size = ALIGN(heap_size, MB),
        .config_flags     = GPU_CONFIG_VSYNC | (debug ? GPU_CONFIG_DEBUG : 0) | (hidden ? GPU_CONFIG_HIDDEN : 0)
    };
    GpuContext* gpu = gpu_init(&info);
    TrafficPushConstants push = {
        .cars_count = cars_count,
        .dt         = TRAFFIC_STEP
    };
    traffic_map_upload(&map, gpu, &push);
    push.geometry_address = gpu_malloc(gpu, roads_size, 16);
    gpu_memcopy(gpu, roads, roads_size, push.geometry_address);
    free(roads);

    u64 initial_cars = gpu_malloc(gpu, cars_size, 16);
    push.cars_address = gpu_malloc(gpu, cars_size, 16);
    push.transforms_address = gpu_malloc(gpu, transforms_size, 16);
    TrafficCar* cars = mem_alloc(cars_count, sizeof(*cars));
    if(!overlap_stress) {
        traffic_cars_seed_packed(&map, cars, cars_count, seed);
    } else {
        traffic_cars_seed_overlapping(&map, cars, cars_count, seed);
    }
    gpu_memcopy(gpu, cars, cars_size, initial_cars);
    free(cars);
    TrafficCollisionPipelines pipelines = traffic_collision_load_pipelines(gpu);
    traffic_collision_upload(collision, gpu, &push, &pipelines);
    HudPush hud_push = {0};

    GpuPipelineHandle draw        = load_draw_pipeline(gpu, "DRAW_V", "DRAW_F", 0);
    GpuPipelineHandle draw_curves = load_draw_pipeline(gpu, "DRAW_V", "DRAW_F", GPU_PIPELINE_FLAG_LINE_LIST);
    GpuPipelineHandle draw_hud = 0;
    if(TRAFFIC_PROFILING) {
        hud_push.text = gpu_malloc(gpu, sizeof(hud.text), 16);
        draw_hud = load_draw_pipeline(gpu, "HUD_V", "HUD_F", 0);
    }
    GLFWwindow*       window      = gpu_get_glfw_window(gpu);
    glfwSetScrollCallback(window, scroll_callback);

    Vec2 center = {(map.bounds_min.x + map.bounds_max.x) * 0.5f, (map.bounds_min.y + map.bounds_max.y) * 0.5f};
    f32 half_width = (map.bounds_max.x - map.bounds_min.x) * 0.55f + 6;
    f32 half_height = (map.bounds_max.y - map.bounds_min.y) * 0.55f + 6;
    push.view_center = center;
    traffic_map_destroy(&map);

    f64 last_rendered_time = -1;
    CpuTimes cpu = {0};
    f64 accumulator = 0;
    u64 tick        = 0;
    u32 frame       = 0;
    b32 paused      = FALSE;
    b32 old_space   = FALSE;
    b32 old_reset   = FALSE;
    b32 reset_pending = TRUE;

    while(!frames_limit || frame < frames_limit) {
        f64 frame_start = glfwGetTime();
        glfwPollEvents();
        if(glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS || glfwWindowShouldClose(window)) {
            break;
        }

        TracyCZoneN(frame_zone, "Frame", 1);
        TracyCZoneN(input_zone, "Input and camera", 1);
        f64 interval = last_rendered_time < 0 ? -1 : frame_start - last_rendered_time;
        /* Discard stalled time beyond two ticks. The first frame after a skip starts fresh. */
        f64 elapsed = interval < 0 ? 0 : MIN(interval, 2.0 * TRAFFIC_STEP);
        b32 space = glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS;
        b32 reset = glfwGetKey(window, GLFW_KEY_R) == GLFW_PRESS;
        if(space && !old_space) {
            paused = !paused;
        }
        if(reset && !old_reset) {
            reset_pending = TRUE;
            tick = 0;
            accumulator = 0;
        }
        old_space = space;
        old_reset = reset;

        f32 pan = (f32)elapsed * half_height / scroll_zoom;
        if(glfwGetKey(window, GLFW_KEY_A) || glfwGetKey(window, GLFW_KEY_LEFT)) {
            push.view_center.x -= pan;
        }
        if(glfwGetKey(window, GLFW_KEY_D) || glfwGetKey(window, GLFW_KEY_RIGHT)) {
            push.view_center.x += pan;
        }
        if(glfwGetKey(window, GLFW_KEY_W) || glfwGetKey(window, GLFW_KEY_UP)) {
            push.view_center.y += pan;
        }
        if(glfwGetKey(window, GLFW_KEY_S) || glfwGetKey(window, GLFW_KEY_DOWN)) {
            push.view_center.y -= pan;
        }
        if(glfwGetKey(window, GLFW_KEY_EQUAL)) {
            scroll_zoom *= expf((f32)elapsed);
        }
        if(glfwGetKey(window, GLFW_KEY_MINUS)) {
            scroll_zoom *= expf(-(f32)elapsed);
        }
        scroll_zoom = MAX(0.05f, MIN(scroll_zoom, 50.0f));
        if(glfwGetKey(window, GLFW_KEY_HOME)) {
            scroll_zoom = 1;
            push.view_center = center;
        }
        TracyCZoneEnd(input_zone);

        f64 input_ms = TRAFFIC_PROFILING ? (glfwGetTime() - frame_start) * 1000 : 0;
        GpuTimings timings;
        GpuResult result = gpu_cmd_screen_begin(gpu, &hud_push.width, &hud_push.height, TRAFFIC_PROFILING ? &timings : NULL);
        if(result == GPU_RESULT_SKIP) {
            accumulator = 0;
            last_rendered_time = -1;
            TracyCZoneEnd(frame_zone);
            continue;
        }

        last_rendered_time = frame_start;
        f64 record_start = TRAFFIC_PROFILING ? glfwGetTime() : 0;
        f32 aspect = (f32)hud_push.width / (f32)hud_push.height;
        f32 visible_height = MAX(half_height, half_width / aspect) / scroll_zoom;
        push.view_scale = (Vec2){1.0f / (visible_height * aspect), -1.0f / visible_height};
        if(!paused) {
            accumulator += fixed ? (f64)TRAFFIC_STEP : elapsed;
        } else {
            accumulator = 0;
        }

        TracyCZoneN(simulation_zone, "Record simulation", 1);
        if(reset_pending) {
            gpu_cmd_copy(gpu, initial_cars, push.cars_address, cars_size);
            gpu_cmd_memory_barrier(gpu);
            push.time = 0;
        }
        gpu_cmd_timestamp(gpu, GPU_TIME_START);
        u32 steps = 0;
        while(accumulator >= (f64)TRAFFIC_STEP) {
            accumulator -= (f64)TRAFFIC_STEP;
            push.time = (f32)((f64)tick * (f64)TRAFFIC_STEP);
            traffic_simulate_tick(collision, gpu, &push, accumulator < (f64)TRAFFIC_STEP);
            tick++;
            steps++;
        }
        if(reset_pending && !steps) {
            traffic_simulate_transforms(collision, gpu, &push);
        }
        reset_pending = FALSE;
        TracyCZoneEnd(simulation_zone);
        TracyCPlotI("Simulation steps", steps);
        TracyCPlotI("Cars", cars_count);

        TracyCZoneN(render_zone, "Record rendering", 1);
        f64 draw_start = TRAFFIC_PROFILING ? glfwGetTime() : 0;
        if(TRAFFIC_PROFILING) {
            hud_timings(&hud, interval, cpu, &timings);
            gpu_cmd_update(gpu, hud.text, sizeof(hud.text), hud_push.text);
            gpu_cmd_memory_barrier(gpu);
            gpu_cmd_timestamp(gpu, GPU_TIME_HUD);
        }
        gpu_cmd_begin_rendering(gpu);
        gpu_cmd_bind_pipeline(gpu, draw);

        gpu_cmd_profile_begin(gpu, GPU_PROFILE_ROADS);
        push.draw_kind = TRAFFIC_DRAW_ROADS;
        gpu_cmd_push_constants(gpu, &push, sizeof(push));
        gpu_cmd_draw(gpu, 6, road_quad_count);
        gpu_cmd_timestamp(gpu, GPU_TIME_ROADS);

        gpu_cmd_bind_pipeline(gpu, draw_curves);
        push.draw_kind = TRAFFIC_DRAW_CURVES;
        gpu_cmd_push_constants(gpu, &push, sizeof(push));
        gpu_cmd_draw(gpu, 2, road_quad_count);
        gpu_cmd_timestamp(gpu, GPU_TIME_LINES);
        gpu_cmd_profile_end(gpu);

        gpu_cmd_profile_begin(gpu, GPU_PROFILE_CARS);
        gpu_cmd_bind_pipeline(gpu, draw);
        push.draw_kind = TRAFFIC_DRAW_CARS;
        gpu_cmd_push_constants(gpu, &push, sizeof(push));
        gpu_cmd_draw(gpu, 3, cars_count);
        gpu_cmd_timestamp(gpu, GPU_TIME_CARS);
        gpu_cmd_profile_end(gpu);

        if(TRAFFIC_PROFILING) {
            gpu_cmd_bind_pipeline(gpu, draw_hud);
            gpu_cmd_push_constants(gpu, &hud_push, sizeof(hud_push));
            gpu_cmd_draw(gpu, 6, HUD_PANELS);
        }
        gpu_cmd_end_rendering(gpu);
        if(TRAFFIC_PROFILING) {
            gpu_cmd_timestamp(gpu, GPU_TIME_HUD);
            cpu = (CpuTimes){input_ms, (draw_start - record_start) * 1000, (glfwGetTime() - draw_start) * 1000, steps};
        }
        TracyCZoneEnd(render_zone);

        gpu_cmd_screen_end(gpu);
        TracyCZoneEnd(frame_zone);
        TracyCFrameMark;
        frame++;
    }

    gpu_wait_idle(gpu);
    u32 errors = gpu_get_validation_errors(gpu);
    printf(":: %u frames, %llu simulation ticks, %u validation errors\n", frame, (unsigned long long)tick, errors);
    traffic_collision_destroy(collision);
    gpu_terminate(gpu);
    return errors ? 1 : 0;
}
