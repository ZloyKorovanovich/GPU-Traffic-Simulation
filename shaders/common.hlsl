#define GPU_SHADER
#include "../src/traffic_shared.h"

TrafficSpline load_spline(uint64_t splines_address, uint id) {
    return vk::RawBufferLoad<TrafficSpline>(splines_address + uint64_t(id) * 80, 16);
}

float2 spline_position(TrafficSpline s, float t) {
    float u = 1.0 - t;
    return u * u * u * s.p0 + 3 * u * u * t * s.p1 + 3 * u * t * t * s.p2 + t * t * t * s.p3;
}

float2 spline_tangent(TrafficSpline s, float t) {
    float u = 1.0 - t;
    float2 tangent = 3 * u * u * (s.p1 - s.p0) + 6 * u * t * (s.p2 - s.p1) + 3 * t * t * (s.p3 - s.p2);
    if(dot(tangent, tangent) < 1e-10) {
        tangent = s.p3 - s.p0;
    }
    return tangent * rsqrt(max(dot(tangent, tangent), 1e-10));
}

float spline_parameter(TrafficSpline s, float distance) {
    const uint last = TRAFFIC_SAMPLES - 1;
    uint lo = min(uint(saturate(distance / s.length) * last), last - 1);
    uint hi = lo + 1;
    float a = vk::RawBufferLoad<float>(s.distances_address + uint64_t(lo) * 4);
    float b = vk::RawBufferLoad<float>(s.distances_address + uint64_t(hi) * 4);

    /* A near-uniform spline needs only two reads. Search only the missed side. */
    if(lo > 0 && distance <= a) {
        hi = lo;
        b = a;
        lo = 0;
        a = 0;
    } else if(hi < last && distance > b) {
        lo = hi;
        a = b;
        hi = last;
        b = s.length;
    }

    while(hi - lo > 1) {
        uint mid = (lo + hi) / 2;
        float sample = vk::RawBufferLoad<float>(s.distances_address + uint64_t(mid) * 4);
        if(sample < distance) {
            lo = mid;
            a = sample;
        } else {
            hi = mid;
            b = sample;
        }
    }
    return (float(lo) + saturate((distance - a) / max(b - a, 1e-8))) / last;
}

uint signal_state(uint signal_id, uint64_t signals_address, float time) {
    if(signal_id == TRAFFIC_NO_SIGNAL) {
        return TRAFFIC_SIGNAL_GREEN;
    }
    TrafficSignal signal = vk::RawBufferLoad<TrafficSignal>(signals_address + uint64_t(signal_id) * 20, 4);
    float phase = fmod(time + signal.offset, signal.period);
    if(phase < signal.green_begin || phase >= signal.yellow_end) {
        return TRAFFIC_SIGNAL_RED;
    }
    return phase < signal.green_end ? TRAFFIC_SIGNAL_GREEN : TRAFFIC_SIGNAL_YELLOW;
}

uint random_next(inout uint state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

uint choose_next(TrafficSpline s, inout uint state) {
    uint id = random_next(state) % s.outputs_count;
    return vk::RawBufferLoad<uint>(s.outputs_address + uint64_t(id) * 4);
}
