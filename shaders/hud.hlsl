#define GPU_SHADER
#include "../src/traffic_shared.h"

[[vk::push_constant]] HudPush hud;

struct HudVertex {
    float4 position : SV_Position;
    float2 local : TEXCOORD0;
    nointerpolation uint id : TEXCOORD1;
};

static const uint padding = 4;
static const uint gap = 3;

uint2 panel_size(uint id) {
    uint columns = id == HUD_SUMMARY ? HUD_COLUMNS : 16;
    uint rows = id == HUD_SUMMARY ? 7 : (id == HUD_CPU ? HUD_ROWS : (id == HUD_SIM ? 8 : 5));
    return uint2(columns * 6, rows * 10 - 3) + 2 * padding;
}

static const float2 corners[] = {
    float2(0, 0), float2(1, 0), float2(1, 1),
    float2(0, 0), float2(1, 1), float2(0, 1)
};

HudVertex vs_main(uint vertex : SV_VertexID, uint id : SV_InstanceID) {
    float2 viewport = float2(hud.width, hud.height);
    uint2 main_size = panel_size(HUD_SUMMARY);
    uint2 stride = panel_size(HUD_CPU) + gap;
    float full_width = main_size.x + (HUD_PANELS - 1) * stride.x;
    float available = viewport.x - 2 * padding;
    float scale = clamp(floor(min(viewport.x / (full_width + 2 * padding), viewport.y / 340.0)), 1.0, 4.0);
    uint2 origin = 0;
    if(id > 0) {
        if(available >= full_width) {
            origin.x = main_size.x + gap + (id - 1) * stride.x;
        } else {
            uint fit = max(1.0, floor((available + gap) / stride.x));
            origin = uint2((id - 1) % fit, (id - 1) / fit) * stride;
            origin.y += main_size.y + gap;
        }
    }
    float2 local = corners[vertex] * float2(panel_size(id));
    float2 screen = (padding + float2(origin) + local) * scale;

    HudVertex result;
    result.position = float4(screen / viewport * 2.0 - 1.0, 0.0, 1.0);
    result.local = local;
    result.id = id;
    return result;
}

/* Each argument encodes one row of a five-pixel-wide glyph. */
#define GLYPH(a, b, c, d, e, f, g) \
    uint2((a) | ((b) << 5) | ((c) << 10) | ((d) << 15) | ((e) << 20) | ((f) << 25), (g))

static const uint2 glyphs[] = {
    GLYPH(14, 17, 19, 21, 25, 17, 14), /* 0 */
    GLYPH( 4, 12,  4,  4,  4,  4, 14),
    GLYPH(14, 17,  1,  2,  4,  8, 31),
    GLYPH(30,  1,  1, 14,  1,  1, 30),
    GLYPH( 2,  6, 10, 18, 31,  2,  2),
    GLYPH(31, 16, 16, 30,  1,  1, 30),
    GLYPH(14, 16, 16, 30, 17, 17, 14),
    GLYPH(31,  1,  2,  4,  8,  8,  8),
    GLYPH(14, 17, 17, 14, 17, 17, 14),
    GLYPH(14, 17, 17, 15,  1,  1, 14), /* 9 */
    GLYPH(14, 17, 17, 31, 17, 17, 17), /* A */
    GLYPH(30, 17, 17, 30, 17, 17, 30),
    GLYPH(14, 17, 16, 16, 16, 17, 14),
    GLYPH(30, 17, 17, 17, 17, 17, 30),
    GLYPH(31, 16, 16, 30, 16, 16, 31),
    GLYPH(31, 16, 16, 30, 16, 16, 16),
    GLYPH(14, 17, 16, 23, 17, 17, 15),
    GLYPH(17, 17, 17, 31, 17, 17, 17),
    GLYPH(14,  4,  4,  4,  4,  4, 14),
    GLYPH( 7,  2,  2,  2, 18, 18, 12),
    GLYPH(17, 18, 20, 24, 20, 18, 17),
    GLYPH(16, 16, 16, 16, 16, 16, 31),
    GLYPH(17, 27, 21, 21, 17, 17, 17),
    GLYPH(17, 25, 21, 19, 17, 17, 17),
    GLYPH(14, 17, 17, 17, 17, 17, 14),
    GLYPH(30, 17, 17, 30, 16, 16, 16),
    GLYPH(14, 17, 17, 17, 21, 18, 13),
    GLYPH(30, 17, 17, 30, 20, 18, 17),
    GLYPH(15, 16, 16, 14,  1,  1, 30),
    GLYPH(31,  4,  4,  4,  4,  4,  4),
    GLYPH(17, 17, 17, 17, 17, 17, 14),
    GLYPH(17, 17, 17, 17, 17, 10,  4),
    GLYPH(17, 17, 17, 21, 21, 21, 10),
    GLYPH(17, 17, 10,  4, 10, 17, 17),
    GLYPH(17, 17, 10,  4,  4,  4,  4),
    GLYPH(31,  1,  2,  4,  8, 16, 31), /* Z */
    GLYPH( 0,  0,  0,  0,  0,  4,  4), /* . */
    GLYPH( 0,  0,  0, 31,  0,  0,  0), /* - */
    GLYPH( 4,  0, 12,  4,  4,  4, 14), /* i */
    GLYPH( 0,  0, 26, 21, 21, 21, 21), /* m */
    GLYPH( 0,  0, 15, 16, 14,  1, 30), /* s */
    GLYPH( 0,  0,  0,  0,  0,  0,  0)  /* space */
};

#undef GLYPH

uint glyph_for_ascii(uint ascii) {
    if(ascii >= 48 && ascii <= 57) {
        return ascii - 48;
    }
    if(ascii >= 65 && ascii <= 90) {
        return 10 + ascii - 65;
    }
    switch(ascii) {
        case 46: return 36;
        case 45: return 37;
        case 105: return 38;
        case 109: return 39;
        case 115: return 40;
        default: return 41;
    }
}

uint character_at(uint id, uint row, uint column) {
    uint offset = (id * HUD_ROWS + row) * HUD_COLUMNS + column;
    uint word = vk::RawBufferLoad<uint>(hud.text + (offset & ~3u));
    return (word >> (8 * (offset % 4))) & 255;
}

float4 fs_main(HudVertex input) : SV_Target0 {
    uint2 panel = panel_size(input.id);
    uint2 pixel = uint2(input.local);
    float4 background = float4(0.04, 0.04, 0.06, 1.0);
    if(any(pixel == 0) || any(pixel + 1 == panel)) {
        return float4(0.19, 0.18, 0.25, 1.0);
    }

    uint2 text_size = panel - 2 * padding;
    if(any(pixel < padding) || any(pixel >= padding + text_size)) {
        return background;
    }

    uint2 text_pixel = pixel - padding;
    uint2 cell = text_pixel / uint2(6, 10);
    uint2 dot = text_pixel % uint2(6, 10);
    if(dot.x >= 5 || dot.y >= 7) {
        return background;
    }

    uint2 glyph = glyphs[glyph_for_ascii(character_at(input.id, cell.y, cell.x))];
    uint bits = dot.y < 6 ? glyph.x >> (dot.y * 5) : glyph.y;
    if((bits & (1u << (4 - dot.x))) == 0) {
        return background;
    }
    if(cell.y == 0) {
        return float4(0.49, 0.89, 0.91, 1.0);
    }
    return cell.x < (input.id == 0 ? 10 : 8) ? float4(0.72, 0.72, 0.78, 1.0) : float4(0.97, 0.96, 1.0, 1.0);
}
