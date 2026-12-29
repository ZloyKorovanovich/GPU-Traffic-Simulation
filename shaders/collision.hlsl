#include "collision_index.hlsl"

struct Neighbour {
    uint id;
    float distance;
    float speed;
};

bool consider_car(
    inout Neighbour best, uint64_t cars, uint id, float low, uint self, bool leader
) {
    if(id == self) {
        return false;
    }
    TrafficCar other = collision_car(cars, id);
    bool ahead = other.distance > low || (other.distance == low && (!leader || id < self));
    if(ahead && (other.distance < best.distance || (other.distance == best.distance && id < best.id))) {
        best.id = id;
        best.distance = other.distance;
        best.speed = other.speed;
        return true;
    }
    return false;
}

Neighbour first_car(
    TrafficCollisionIndex index, uint64_t cars, uint spline, float low, float high, uint self, bool leader
) {
    Neighbour best = {0xffffffffu, high, 0};
    if(high < low) {
        return best;
    }
    TrafficCollisionSpline info = collision_spline(index.metadata, spline);
    uint2 range = vk::RawBufferLoad<uint2>(index.ranges + uint64_t(spline) * 8, 8);
    uint min_key = lane_key(spline, low, info.length);
    uint max_key = lane_key(spline, high, info.length);
    uint first = range.x;
    uint end = range.y;
    while(first < end) {
        uint mid = (first + end) / 2;
        uint key = vk::RawBufferLoad<uint>(index.items + uint64_t(mid) * 8);
        if(key < min_key) {
            first = mid + 1;
        } else {
            end = mid;
        }
    }
    for(uint i = first; i < range.y; i++) {
        uint2 item = vk::RawBufferLoad<uint2>(index.items + uint64_t(i) * 8, 8);
        if(item.x > max_key) {
            break;
        }
        if(consider_car(best, cars, item.y, low, self, leader)) {
            max_key = item.x;
        }
    }
    return best;
}

Neighbour same_lane_leader(TrafficCollisionIndex index, uint64_t cars, TrafficCar car, uint id, float high) {
    uint rank = vk::RawBufferLoad<uint>(index.ranks + uint64_t(id) * 4);
    uint2 range = vk::RawBufferLoad<uint2>(index.ranges + uint64_t(car.spline_id) * 8, 8);
    uint64_t address = index.items + uint64_t(rank) * 8;
    uint key = vk::RawBufferLoad<uint>(address);
    uint2 next = uint2(0xffffffffu, 0xffffffffu);
    if(rank + 1 < range.y) {
        next = vk::RawBufferLoad<uint2>(address + 8, 8);
    }
    if(next.x != key && (rank == range.x || vk::RawBufferLoad<uint>(address - 8) != key)) {
        Neighbour best = {0xffffffffu, high, 0};
        if(next.y != 0xffffffffu) {
            consider_car(best, cars, next.y, car.distance, id, true);
        }
        return best;
    }
    return first_car(index, cars, car.spline_id, car.distance, high, id, true);
}

float forward_gap(
    TrafficCollisionIndex index, uint64_t cars, TrafficCar car, uint id, float remaining, out float leader_speed
) {
    const float pitch = TRAFFIC_CAR_LENGTH + TRAFFIC_CAR_GAP;
    float horizon = car.speed * car.speed / 12 + pitch + 3;
    float gap = 1e20;
    leader_speed = 0;
    Neighbour own = same_lane_leader(index, cars, car, id, car.distance + horizon);
    if(own.id != 0xffffffffu) {
        gap = own.distance - car.distance - pitch;
        leader_speed = own.speed;
    }
    if(remaining > horizon || gap < remaining - pitch) {
        return gap;
    }
    Neighbour next = first_car(index, cars, car.next_id, 0, horizon - remaining, id, false);
    if(next.id != 0xffffffffu && next.distance + remaining - pitch < gap) {
        gap = next.distance + remaining - pitch;
        leader_speed = next.speed;
    }

    TrafficCollisionSpline info = collision_spline(index.metadata, car.spline_id);
    for(uint i = info.tails_begin; i < info.tails_end; i++) {
        TrafficTail tail = vk::RawBufferLoad<TrafficTail>(index.tails + uint64_t(i) * 8, 4);
        if(tail.spline == car.next_id && tail.offset == 0) {
            continue;
        }
        Neighbour moved = first_car(index, cars, tail.spline, 0, pitch - tail.offset, id, false);
        if(moved.id != 0xffffffffu && moved.distance + remaining + tail.offset - pitch < gap) {
            gap = moved.distance + remaining + tail.offset - pitch;
            leader_speed = moved.speed;
        }
    }
    return gap;
}

bool remaining_conflict(TrafficCollisionIndex index, uint64_t cars, TrafficConflict conflict, uint self) {
    TrafficCollisionSpline foe = collision_spline(index.metadata, conflict.spline);
    if(first_car(index, cars, conflict.spline, 0, min(foe.length, conflict.clear_distance),
                 self, false).id != 0xffffffffu) {
        return true;
    }

    float beyond = conflict.clear_distance - foe.length;
    for(uint i = foe.tails_begin; beyond > 0 && i < foe.tails_end; i++) {
        TrafficTail tail = vk::RawBufferLoad<TrafficTail>(index.tails + uint64_t(i) * 8, 4);
        if(first_car(index, cars, tail.spline, 0, beyond - tail.offset, self, false).id != 0xffffffffu) {
            return true;
        }
    }
    return false;
}

bool wins_entry(TrafficCollisionIndex index, uint target, uint id) {
    if(vk::RawBufferLoad<uint>(index.requests + uint64_t(target) * 4) != id) {
        return false;
    }
    TrafficCollisionSpline next = collision_spline(index.metadata, target);
    for(uint i = next.conflicts_begin; i < next.conflicts_end; i++) {
        TrafficConflict conflict = vk::RawBufferLoad<TrafficConflict>(index.conflicts + uint64_t(i) * 8, 4);
        if(vk::RawBufferLoad<uint>(index.requests + uint64_t(conflict.spline) * 4) < id) {
            return false;
        }
    }
    return true;
}
