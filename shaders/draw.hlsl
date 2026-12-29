#include "common.hlsl"

[[vk::push_constant]] TrafficPushConstants push_constants;

struct Interpolators {
    float4 position : SV_Position;
    nointerpolation float3 color : TEXCOORD0;
};

/* Tip is the tracked position / front bumper. */
static const float2 arrow[3] = {
    float2( 0,    0),
    float2(-3.5, -1.25),
    float2(-3.5,  1.25)
};

float3 centerline_color(uint signal_id) {
    if(signal_id == TRAFFIC_NO_SIGNAL) {
        return float3(0, 0, 1);
    }
    uint state = signal_state(signal_id, push_constants.signals_address, push_constants.time);
    if(state == TRAFFIC_SIGNAL_GREEN) return float3(0, 1, 0);
    if(state == TRAFFIC_SIGNAL_YELLOW) return float3(1, 1, 0);
    return float3(1, 0, 0);
}

Interpolators vs_main(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID) {
    Interpolators result = (Interpolators)0;
    float2 position;
    if(push_constants.draw_kind == TRAFFIC_DRAW_CARS) {
        uint64_t address = push_constants.transforms_address + uint64_t(instance_id) * 16;
        TrafficTransform transform = vk::RawBufferLoad<TrafficTransform>(address, 16);
        float2 local = arrow[vertex_id];
        float2 lateral = float2(-transform.forward.y, transform.forward.x);
        position = transform.position + transform.forward * local.x + lateral * local.y;
        result.color = float3(1, 1, 1);
    } else {
        uint64_t address = push_constants.geometry_address + uint64_t(instance_id) * sizeof(TrafficRoadQuad);
        TrafficRoadQuad road = vk::RawBufferLoad<TrafficRoadQuad>(address, 8);
        if(push_constants.draw_kind == TRAFFIC_DRAW_CURVES) {
            position = (vertex_id == 0 ? road.start_right + road.start_left : road.end_right + road.end_left) * 0.5;
            result.color = centerline_color(road.signal_id);
        } else {
            float2 corners[6] = {
                road.start_right, road.end_right, road.end_left,
                road.start_right, road.end_left, road.start_left
            };
            position = corners[vertex_id];
            result.color = float3(0.5, 0.5, 0.5);
        }
    }

    result.position = float4((position - push_constants.view_center) * push_constants.view_scale, 0, 1);
    return result;
}

float4 fs_main(Interpolators input) : SV_Target0 {
    return float4(input.color, 1);
}
