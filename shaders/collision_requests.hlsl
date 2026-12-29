#include "collision.hlsl"

[[vk::push_constant]] TrafficPushConstants push_constants;

bool crossing_has_room(TrafficCollisionIndex index, TrafficCar car, uint id, TrafficSpline turn) {
    const float pitch = TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP;
    uint2 crossing = vk::RawBufferLoad<uint2>(index.ranges + uint64_t(car.next_id) * 8, 8);
    float committed_space = float(crossing.y - crossing.x) * pitch;
    if(committed_space > turn.length + pitch) {
        return false;
    }
    /* Leave room for cars already crossing, then let this car's rear clear the turn. */
    float remaining = committed_space + TRAFFIC_CAR_LENGTH + pitch;
    uint random = car.random;
    uint spline = choose_next(turn, random);
    while(true) {
        if(first_car(index, push_constants.cars_address, spline, 0, remaining, id, false).id != 0xffffffffu) {
            return false;
        }
        TrafficSpline road = load_spline(push_constants.splines_address, spline);
        remaining -= road.length;
        if(remaining <= 0) {
            return true;
        }
        /* Preview the same links the car will choose, including short spline pieces. */
        spline = choose_next(road, random);
    }
}

[numthreads(TRAFFIC_INDEX_GROUP, 1, 1)]
void cs_main(uint id : SV_DispatchThreadID) {
    if(id >= push_constants.cars_count) {
        return;
    }
    uint64_t cars = push_constants.cars_address;
    TrafficCar car = collision_car(cars, id);
    TrafficCollisionIndex index = vk::RawBufferLoad<TrafficCollisionIndex>(push_constants.collision_address, 8);
    TrafficCollisionSpline current = collision_spline(index.metadata, car.spline_id);
    float remaining = current.length - car.distance;
    if(remaining > (car.speed + 3.0 * push_constants.dt) * push_constants.dt) {
        return;
    }
    TrafficSpline target = load_spline(push_constants.splines_address, car.next_id);
    if(signal_state(target.signal_id, push_constants.signals_address, push_constants.time) != TRAFFIC_SIGNAL_GREEN) {
        return;
    }

    float leader_speed;
    float gap = forward_gap(index, cars, car, id, remaining, leader_speed);
    if(gap <= remaining) {
        return;
    }

    TrafficCollisionSpline next = collision_spline(index.metadata, car.next_id);
    for(uint i = next.conflicts_begin; i < next.conflicts_end; i++) {
        TrafficConflict conflict = vk::RawBufferLoad<TrafficConflict>(index.conflicts + uint64_t(i) * 8, 4);
        if(remaining_conflict(index, cars, conflict, id)) {
            return;
        }
    }
    if(target.kind == TRAFFIC_TURN && !crossing_has_room(index, car, id, target)) {
        return;
    }
    atomic_min(index.requests + uint64_t(car.next_id) * 4, id);
}
