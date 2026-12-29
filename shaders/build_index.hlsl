#include "collision_index.hlsl"

[[vk::push_constant]] TrafficIndexPush args;

groupshared uint histogram[16];
groupshared uint masks[16 * (TRAFFIC_INDEX_GROUP / 32)];
groupshared uint scan_values[TRAFFIC_SCAN_GROUP];

[numthreads(TRAFFIC_INDEX_GROUP, 1, 1)]
void keys(uint id : SV_DispatchThreadID) {
    if(id >= args.count) {
        return;
    }
    TrafficCar car = collision_car(args.cars, id);
    TrafficCollisionSpline info = collision_spline(args.metadata, car.spline_id);
    uint key = lane_key(car.spline_id, car.distance, info.length);
    vk::RawBufferStore<uint2>(args.output + uint64_t(id) * 8, uint2(key, id), 8);
}

[numthreads(TRAFFIC_INDEX_GROUP, 1, 1)]
void radix_count(uint id : SV_DispatchThreadID, uint local : SV_GroupIndex, uint group : SV_GroupID) {
    if(local < 16) {
        histogram[local] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if(id < args.count) {
        uint key = vk::RawBufferLoad<uint>(args.input + uint64_t(id) * 8);
        InterlockedAdd(histogram[(key >> args.shift) & 15], 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if(local < 16) {
        uint offset = local * args.groups + group;
        vk::RawBufferStore<uint>(args.output + uint64_t(offset) * 4, histogram[local]);
    }
}

[numthreads(TRAFFIC_INDEX_GROUP, 1, 1)]
void radix_scatter(uint id : SV_DispatchThreadID, uint local : SV_GroupIndex, uint group : SV_GroupID) {
    const uint words = TRAFFIC_INDEX_GROUP / 32;
    if(local < 16 * words) {
        masks[local] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 item = uint2(0, 0);
    uint digit = 0;
    if(id < args.count) {
        item = vk::RawBufferLoad<uint2>(args.input + uint64_t(id) * 8, 8);
        digit = (item.x >> args.shift) & 15;
        InterlockedOr(masks[digit * words + local / 32], 1u << (local & 31));
    }
    GroupMemoryBarrierWithGroupSync();
    if(id < args.count) {
        uint word = local / 32;
        uint before = countbits(masks[digit * words + word] & ((1u << (local & 31)) - 1));
        for(uint i = 0; i < word; i++) {
            before += countbits(masks[digit * words + i]);
        }
        uint offset = digit * args.groups + group;
        uint start = vk::RawBufferLoad<uint>(args.scratch + uint64_t(offset) * 4);
        vk::RawBufferStore<uint2>(args.output + uint64_t(start + before) * 8, item, 8);
    }
}

[numthreads(TRAFFIC_INDEX_GROUP, 1, 1)]
void mark_ranges(uint id : SV_DispatchThreadID) {
    if(id >= args.count) {
        return;
    }
    uint64_t address = args.input + uint64_t(id) * 8;
    uint2 item = vk::RawBufferLoad<uint2>(address, 8);
    uint spline = item.x >> TRAFFIC_KEY_BITS;
    vk::RawBufferStore<uint>(args.scratch + uint64_t(item.y) * 4, id);
    uint64_t range = args.output + uint64_t(spline) * 8;
    if(id == 0 || (vk::RawBufferLoad<uint>(address - 8) >> TRAFFIC_KEY_BITS) != spline) {
        vk::RawBufferStore<uint>(range, id);
    }
    if(id + 1 == args.count || (vk::RawBufferLoad<uint>(address + 8) >> TRAFFIC_KEY_BITS) != spline) {
        vk::RawBufferStore<uint>(range + 4, id + 1);
    }
}

[numthreads(TRAFFIC_SCAN_GROUP, 1, 1)]
void scan_local(uint id : SV_DispatchThreadID, uint local : SV_GroupIndex, uint group : SV_GroupID) {
    scan_values[local] = id < args.count ? vk::RawBufferLoad<uint>(args.input + uint64_t(id) * 4) : 0;
    GroupMemoryBarrierWithGroupSync();
    for(uint step = 1; step < TRAFFIC_SCAN_GROUP; step <<= 1) {
        uint end = (local + 1) * (step << 1) - 1;
        if(end < TRAFFIC_SCAN_GROUP) {
            scan_values[end] += scan_values[end - step];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(local == 0) {
        if(args.scratch != 0) {
            vk::RawBufferStore<uint>(args.scratch + uint64_t(group) * 4, scan_values[TRAFFIC_SCAN_GROUP - 1]);
        }
        scan_values[TRAFFIC_SCAN_GROUP - 1] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for(uint step = TRAFFIC_SCAN_GROUP / 2; step > 0; step >>= 1) {
        uint end = (local + 1) * (step << 1) - 1;
        if(end < TRAFFIC_SCAN_GROUP) {
            uint left = scan_values[end - step];
            scan_values[end - step] = scan_values[end];
            scan_values[end] += left;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(id < args.count) {
        vk::RawBufferStore<uint>(args.output + uint64_t(id) * 4, scan_values[local]);
    }
}

[numthreads(TRAFFIC_SCAN_GROUP, 1, 1)]
void scan_add(uint id : SV_DispatchThreadID, uint group : SV_GroupID) {
    if(id < args.count) {
        uint block = vk::RawBufferLoad<uint>(args.input + uint64_t(group) * 4);
        uint64_t address = args.output + uint64_t(id) * 4;
        vk::RawBufferStore<uint>(address, vk::RawBufferLoad<uint>(address) + block);
    }
}
