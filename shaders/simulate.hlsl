#include "collision.hlsl"

[[vk::push_constant]] TrafficPushConstants push_constants;

/* Each invocation updates only its own car. */
void move_car(uint id, inout TrafficCar car, inout TrafficSpline current) {
    uint64_t next_address = push_constants.splines_address + uint64_t(car.next_id) * 80;
    uint signal_id = vk::RawBufferLoad<uint>(next_address + TRAFFIC_SPLINE_SIGNAL_OFFSET);

    float remaining = max(0.0, current.length - car.distance);
    float dt = push_constants.dt;
    float desired = min(car.desired_speed, current.speed);
    bool green = signal_state(signal_id, push_constants.signals_address, push_constants.time) == TRAFFIC_SIGNAL_GREEN;

    TrafficCollisionIndex index = vk::RawBufferLoad<TrafficCollisionIndex>(push_constants.collision_address, 8);
    float leader_speed;
    float gap = forward_gap(index, push_constants.cars_address, car, id, remaining, leader_speed);
    desired = min(desired, sqrt(max(0.0, leader_speed * leader_speed + 12 * gap)));
    float available = max(0.0, gap);

    if(!green) {
        /* Include the next decision interval in the braking envelope. */
        float braking = 6.0;
        desired = min(desired, max(0.0, sqrt(braking * braking * dt * dt + 2 * braking * remaining) - braking * dt));
    }

    car.speed = min(car.speed + 3.0 * dt, desired);
    float travel = car.speed * dt;
    if(travel > available) {
        travel = available;
        car.speed = travel / dt;
    }
    if(!green && remaining < 0.002) {
        travel = min(remaining, available);
        car.speed = 0.0;
    }

    if(travel >= remaining) {
        /* This signal controls entry to the next turn. Cars already on a turn keep their right of way. */
        if(!green || !wins_entry(index, car.next_id, id)) {
            car.distance = current.length;
            car.speed = 0.0;
        } else {
            TrafficSpline next = vk::RawBufferLoad<TrafficSpline>(next_address, 16);
            car.distance = travel - remaining;
            car.spline_id = car.next_id;
            car.next_id = choose_next(next, car.random);
            car.speed = min(car.speed, next.speed);
            car.transitions++;
            current = next;
        }
    } else {
        car.distance += travel;
    }
}

[numthreads(TRAFFIC_SIM_GROUP, 1, 1)]
void cs_main(uint3 id : SV_DispatchThreadID) {
    if(id.x >= push_constants.cars_count) {
        return;
    }

    uint64_t car_address = push_constants.cars_address + uint64_t(id.x) * 32;
    TrafficCar car = vk::RawBufferLoad<TrafficCar>(car_address, 16);
    TrafficSpline spline = load_spline(push_constants.splines_address, car.spline_id);
    if(push_constants.update_flags & TRAFFIC_UPDATE_CARS) {
        move_car(id.x, car, spline);
        uint64_t destination = push_constants.next_cars_address + uint64_t(id.x) * 32;
        vk::RawBufferStore<TrafficCar>(destination, car, 16);
    }

    if(push_constants.update_flags & TRAFFIC_UPDATE_TRANSFORMS) {
        float t = spline_parameter(spline, car.distance);
        TrafficTransform transform;
        transform.position = spline_position(spline, t);
        transform.forward = spline_tangent(spline, t);
        uint64_t address = push_constants.transforms_address + uint64_t(id.x) * 16;
        vk::RawBufferStore<TrafficTransform>(address, transform, 16);
    }
}
