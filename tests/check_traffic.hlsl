#include "../shaders/collision_index.hlsl"
#include "traffic_checks.h"

[[vk::push_constant]] TrafficCheck check;

TrafficCar read_car(uint64_t address, uint id) {
    return vk::RawBufferLoad<TrafficCar>(address + uint64_t(id) * 32, 16);
}

TrafficTransform read_transform(uint64_t address, uint id) {
    return vk::RawBufferLoad<TrafficTransform>(address + uint64_t(id) * 16, 16);
}

bool same_car(TrafficCar a, TrafficCar b) {
    return a.spline_id == b.spline_id && a.next_id == b.next_id && a.random == b.random &&
           a.transitions == b.transitions && asuint(a.distance) == asuint(b.distance) &&
           asuint(a.speed) == asuint(b.speed) && asuint(a.desired_speed) == asuint(b.desired_speed) &&
           asuint(a.reserve) == asuint(b.reserve);
}

/* Full binary search independently checks the production lookup. */
float reference_parameter(TrafficSpline spline, float distance) {
    uint lo = 0, hi = TRAFFIC_SAMPLES - 1;
    while(hi - lo > 1) {
        uint mid = (lo + hi) / 2;
        float sample = vk::RawBufferLoad<float>(spline.distances_address + uint64_t(mid) * 4);
        if(sample < distance) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    float a = vk::RawBufferLoad<float>(spline.distances_address + uint64_t(lo) * 4);
    float b = vk::RawBufferLoad<float>(spline.distances_address + uint64_t(hi) * 4);
    return (float(lo) + saturate((distance - a) / max(b - a, 1e-8))) / (TRAFFIC_SAMPLES - 1);
}

bool check_transform(TrafficCar car, uint id) {
    if(car.spline_id >= check.traffic.splines_count) {
        return false;
    }
    TrafficSpline spline = load_spline(check.traffic.splines_address, car.spline_id);
    float t = reference_parameter(spline, car.distance);
    TrafficTransform transform = read_transform(check.traffic.transforms_address, id);
    return all(abs(transform.position - spline_position(spline, t)) < 0.0001) &&
           all(abs(transform.forward - spline_tangent(spline, t)) < 0.0001);
}

bool check_replay(TrafficCar car, uint id) {
    TrafficCar initial = read_car(check.initial_cars, id);
    TrafficCar replay = read_car(check.replay_cars, id);
    if(!same_car(car, replay) || car.next_id >= check.traffic.splines_count ||
       (car.transitions == 0) != (car.random == initial.random)) {
        return false;
    }
    TrafficSpline spline = load_spline(check.traffic.splines_address, car.spline_id);
    if(!(car.distance >= 0 && car.distance <= spline.length && car.speed >= 0 && car.speed <= initial.desired_speed)) {
        return false;
    }

    TrafficTransform a = read_transform(check.traffic.transforms_address, id);
    TrafficTransform b = read_transform(check.replay_transforms, id);
    if(any(asuint(a.position) != asuint(b.position)) || any(asuint(a.forward) != asuint(b.forward))) {
        return false;
    }
    if(id == 0) {
        uint transitions = 0;
        for(uint i = 0; i < check.traffic.cars_count; i++) {
            transitions += read_car(check.traffic.cars_address, i).transitions;
        }
        if(transitions <= check.traffic.cars_count) {
            return false;
        }
    }

    for(uint i = 0; i < spline.outputs_count; i++) {
        uint next_id = vk::RawBufferLoad<uint>(spline.outputs_address + uint64_t(i) * 4);
        if(next_id == car.next_id) {
            return true;
        }
    }
    return false;
}

bool check_collision_index(TrafficCar car, uint id) {
    TrafficCollisionIndex index = vk::RawBufferLoad<TrafficCollisionIndex>(check.traffic.collision_address, 8);
    TrafficCollisionSpline info = collision_spline(index.metadata, car.spline_id);
    uint occurrences = 0;
    uint2 range = vk::RawBufferLoad<uint2>(index.ranges + uint64_t(car.spline_id) * 8, 8);
    if(range.x >= range.y || range.y > check.traffic.cars_count) {
        return false;
    }
    uint rank = vk::RawBufferLoad<uint>(index.ranks + uint64_t(id) * 4);
    if(rank < range.x || rank >= range.y ||
       vk::RawBufferLoad<uint>(index.items + uint64_t(rank) * 8 + 4) != id) {
        return false;
    }
    uint2 previous = uint2(0, 0);
    for(uint i = range.x; i < range.y; i++) {
        uint2 item = vk::RawBufferLoad<uint2>(index.items + uint64_t(i) * 8, 8);
        if(item.y >= check.traffic.cars_count || item.x >> TRAFFIC_KEY_BITS != car.spline_id ||
           item.x < previous.x || (item.x == previous.x && item.y < previous.y)) {
            return false;
        }
        TrafficCar current = read_car(check.traffic.cars_address, item.y);
        if(current.spline_id != car.spline_id ||
           item.x != lane_key(current.spline_id, current.distance, info.length)) {
            return false;
        }
        occurrences += item.y == id;
        previous = item;
    }
    return occurrences == 1;
}

bool check_car(uint id) {
    if(check.kind == CHECK_QUERY) {
        return false;
    }
    if(check.kind == CHECK_SIGNAL_STATE) {
        return signal_state(0, check.traffic.signals_address, check.traffic.time) == uint(check.expected_distance);
    }

    TrafficCar car = read_car(check.traffic.cars_address, id);
    if(check.kind == CHECK_RED && id == check.traffic.cars_count) {
        TrafficTransform sentinel = read_transform(check.traffic.transforms_address, id);
        return same_car(car, read_car(check.initial_cars, id)) &&
               all(sentinel.position == float2(12, 34)) && all(sentinel.forward == float2(56, 78));
    }
    if(check.kind == CHECK_COLLISION_INDEX) {
        return check_collision_index(car, id);
    }
    if(!check_transform(car, id)) {
        return false;
    }

    switch(check.kind) {
        case CHECK_RED: {
            TrafficCar initial = read_car(check.initial_cars, id);
            return car.spline_id == 0 && car.distance == check.expected_distance && car.speed == 0 &&
                   car.next_id == 1 && car.random == initial.random;
        }
        case CHECK_GREEN:
            return car.spline_id == 1 && car.distance > 0 && car.transitions == 1;
        case CHECK_OVERSHOOT:
            return car.spline_id == 2 && abs(car.distance - check.expected_distance) < 0.00001;
        case CHECK_CURVE:
            return car.spline_id == 0 && abs(car.distance - check.expected_distance) < 0.0001;
        case CHECK_BRAKING:
            return car.spline_id == 0 && car.distance <= check.expected_distance &&
                   car.distance > check.expected_distance - 0.01 && car.speed < 0.01;
        case CHECK_REPLAY:
            return check_replay(car, id);
        case CHECK_RESET:
            return same_car(car, read_car(check.initial_cars, id));
        case CHECK_OPPOSITE:
            return car.transitions == 1 && car.spline_id == (id == 0 ? JUNCTION_WEST_TO_EAST : JUNCTION_EAST_TO_WEST);
        case CHECK_COLLISION_CROSS:
            return id == 0 ? car.spline_id == JUNCTION_WEST_TO_NORTH && car.transitions == 1 :
                             car.spline_id == JUNCTION_EAST_APPROACH && car.transitions == 0 && car.speed == 0;
        case CHECK_COLLISION_GAP: {
            TrafficCar leader = read_car(check.traffic.cars_address, 0);
            float gap = leader.distance - car.distance;
            return car.spline_id == JUNCTION_WEST_APPROACH &&
                   (id == 0 || gap >= TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP - 0.0001);
        }
        case CHECK_COLLISION_MERGE:
            return id == 0 ? car.spline_id == JUNCTION_NORTH_EXIT && car.transitions == 1 :
                             car.spline_id == JUNCTION_EAST_TO_NORTH && car.transitions == 0 && car.speed == 0;
        case CHECK_COLLISION_TAIL:
            return id == 0 ? car.spline_id == JUNCTION_NORTH_EXIT :
                             car.spline_id == JUNCTION_EAST_APPROACH && car.transitions == 0 && car.speed == 0;
        case CHECK_COLLISION_CLEAR:
            return id == 0 ? car.spline_id == JUNCTION_NORTH_EXIT :
                             car.spline_id == JUNCTION_EAST_TO_NORTH && car.transitions == 1;
        case CHECK_JUNCTION_QUEUE:
            return id == 0 ? car.spline_id == 2 && car.transitions == 1 :
                             car.spline_id == 0 && car.transitions == 0;
    }
    return false;
}

float4 vs_main(uint vertex : SV_VertexID, uint car : SV_InstanceID) : SV_Position {
    /* Only failures cover samples. The query communicates one result to the test runner. */
    static const float2 corners[] = {float2(-1, -1), float2(1, -1), float2(0, 1)};
    return check_car(car) ? float4(0, 0, 0, 1) : float4(corners[vertex], 0, 1);
}

float4 fs_main() : SV_Target0 {
    return float4(1, 0, 0, 1);
}
