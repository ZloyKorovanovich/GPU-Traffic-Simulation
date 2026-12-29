#include "common.hlsl"

struct AtomicWord {
    uint value;
};

void atomic_min(uint64_t address, uint value) {
    vk::BufferPointer<AtomicWord, 4> cell = vk::BufferPointer<AtomicWord, 4>(address);
    InterlockedMin(cell.Get().value, value);
}

TrafficCar collision_car(uint64_t cars, uint id) {
    return vk::RawBufferLoad<TrafficCar>(cars + uint64_t(id) * 32, 16);
}

TrafficCollisionSpline collision_spline(uint64_t metadata, uint id) {
    return vk::RawBufferLoad<TrafficCollisionSpline>(metadata + uint64_t(id) * 20, 4);
}

uint lane_key(uint spline, float distance, float length) {
    uint fraction = uint(saturate(distance / length) * ((1u << TRAFFIC_KEY_BITS) - 1));
    return (spline << TRAFFIC_KEY_BITS) | fraction;
}
