#include <metal_stdlib>
using namespace metal;

struct VertexOut {
    float4 position [[position]];
    float2 texCoord;
};

struct RenderUniforms {
    uint colorSpace;       // 0=sRGB/Rec709, 1=DisplayP3 SDR, 2=BT2020 PQ HDR10
    uint chromaMode;       // 0=420 biplanar, 1=Dual-Stream HW 4:4:4
    uint fullRange;        // 0=limited (video), 1=full range
    uint oledBlack;        // 1=pure black OLED burn-in protection
    float edrHeadroom;     // iPad screen current EDR headroom (>= 1.0)
    float sdrWhiteNits;    // Reference SDR white nits (e.g. 203.0 or 100.0)
    float2 pixelShift;     // Optional subtle OLED shift in UV space (0 when off)
};

vertex VertexOut fullscreenVertex(uint vertexID [[vertex_id]]) {
    // Full-screen triangle covering clip space [-1, 1] without vertex buffer overhead
    const float2 positions[3] = {
        float2(-1.0, -1.0),
        float2( 3.0, -1.0),
        float2(-1.0,  3.0)
    };
    const float2 texCoords[3] = {
        float2(0.0, 1.0),
        float2(2.0, 1.0),
        float2(0.0, -1.0)
    };
    VertexOut out;
    out.position = float4(positions[vertexID], 0.0, 1.0);
    out.texCoord = texCoords[vertexID];
    return out;
}

// ST.2084 PQ EOTF: normalized [0,1] -> linear nits (0..10000)
static inline float3 pqToLinearNits(float3 pq) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;

    float3 p = pow(clamp(pq, 0.0, 1.0), 1.0 / m2);
    float3 num = max(p - c1, 0.0);
    float3 den = max(c2 - c3 * p, 1e-6);
    return 10000.0 * pow(num / den, 1.0 / m1);
}

// sRGB / Rec.709 EOTF to linear
static inline float3 srgbToLinear(float3 c) {
    c = clamp(c, 0.0, 1.0);
    float3 low = c / 12.92;
    float3 high = pow((c + 0.055) / 1.055, 2.4);
    return select(high, low, c <= 0.04045);
}

// Rec.709 linear -> Display P3 linear
static inline float3 rec709ToDisplayP3(float3 rgb) {
    const float3x3 m = float3x3(
        float3(0.8224621, 0.0331941, 0.0170827), // column 0
        float3(0.1775380, 0.9668058, 0.0723974), // column 1
        float3(0.0000000, 0.0000000, 0.9105199)  // column 2
    );
    return m * rgb;
}

// BT.2020 linear -> Display P3 linear (for extendedLinearDisplayP3 EDR target)
static inline float3 bt2020ToDisplayP3(float3 rgb) {
    const float3x3 m = float3x3(
        float3( 1.34357825, -0.06529745,  0.00282179), // column 0
        float3(-0.28217967,  1.07578792, -0.01959849), // column 1
        float3(-0.06139858, -0.01049046,  1.01677671)  // column 2
    );
    return m * rgb;
}

static inline float3 ycbcrToRgb(float y, float cb, float cr, uint colorSpace, uint fullRange) {
    // x420/xf20 store their 10-bit values MSB-aligned in 16-bit words. Sampling
    // them as r16/rg16Unorm yields the same normalized code-value domain used
    // below, so the video/full-range offsets remain valid for both bit depths.
    float yNorm = fullRange ? y : (y - (16.0 / 255.0)) * (255.0 / 219.0);
    float cbNorm = fullRange ? (cb - 0.5) : (cb - (128.0 / 255.0)) * (255.0 / 224.0);
    float crNorm = fullRange ? (cr - 0.5) : (cr - (128.0 / 255.0)) * (255.0 / 224.0);

    float3 rgb;
    if (colorSpace == 2u) {
        // BT.2020 NCL matrix
        rgb.r = yNorm + 1.47460 * crNorm;
        rgb.g = yNorm - 0.16455 * cbNorm - 0.57135 * crNorm;
        rgb.b = yNorm + 1.88140 * cbNorm;
    } else {
        // BT.709 / Display P3 NCL matrix
        rgb.r = yNorm + 1.57480 * crNorm;
        rgb.g = yNorm - 0.18732 * cbNorm - 0.46812 * crNorm;
        rgb.b = yNorm + 1.85560 * cbNorm;
    }
    return clamp(rgb, 0.0, 1.0);
}

fragment half4 videoFragment(
    VertexOut in [[stage_in]],
    constant RenderUniforms& u [[buffer(0)]],
    texture2d<float> texY      [[texture(0)]],
    texture2d<float> texUV     [[texture(1)]],
    texture2d<float> texChroma [[texture(2)]]
) {
    if (u.oledBlack != 0u) {
        return half4(0.0h, 0.0h, 0.0h, 1.0h);
    }

    constexpr sampler nearestSampler(mag_filter::nearest, min_filter::nearest, address::clamp_to_edge);
    constexpr sampler linearSampler(mag_filter::linear, min_filter::linear, address::clamp_to_edge);

    float2 uv = in.texCoord + u.pixelShift;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return half4(0.0h, 0.0h, 0.0h, 1.0h);
    }

    float y = texY.sample(nearestSampler, uv).r;
    float cb;
    float cr;

    if (u.chromaMode == 1u) {
        // Dual-Stream HW 4:4:4: top half of texChroma is full-res Cb, bottom half is full-res Cr
        float2 uvCb = float2(uv.x, uv.y * 0.5);
        float2 uvCr = float2(uv.x, 0.5 + uv.y * 0.5);
        cb = texChroma.sample(nearestSampler, uvCb).r;
        cr = texChroma.sample(nearestSampler, uvCr).r;
    } else {
        float2 uvVal = texUV.sample(linearSampler, uv).rg;
        cb = uvVal.x;
        cr = uvVal.y;
    }

    float3 rgb = ycbcrToRgb(y, cb, cr, u.colorSpace, u.fullRange);

    // Output is written into extendedLinearDisplayP3 (rgba16Float) CAMetalLayer
    float3 linearP3;
    if (u.colorSpace == 2u) {
        // HDR10 PQ -> linear nits -> normalize to EDR scale (1.0 = SDR reference white)
        float3 nits2020 = pqToLinearNits(rgb);
        float3 linear2020 = nits2020 / max(u.sdrWhiteNits, 80.0);
        linearP3 = bt2020ToDisplayP3(linear2020);
        // Clamp safely within active EDR headroom
        float maxVal = max(u.edrHeadroom, 1.0);
        linearP3 = clamp(linearP3, 0.0, maxVal);
    } else if (u.colorSpace == 1u) {
        // Display P3 SDR
        linearP3 = srgbToLinear(rgb);
    } else {
        // sRGB / Rec.709 -> convert into Display P3 linear accurately without oversaturation
        linearP3 = rec709ToDisplayP3(srgbToLinear(rgb));
    }

    return half4(half3(linearP3), 1.0h);
}
