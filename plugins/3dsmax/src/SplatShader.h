// The viewport splat effect, compiled by Nitrous from source (D3D11, technique11).
//
// One instanced quad per splat. The instance stream carries the splat's colour and
// opacity, its centre and its 3D covariance in object space, sorted back to front on the
// CPU. The vertex shader projects the covariance to screen space (EWA splatting, as in 3D
// Gaussian Splatting: Sigma' = J W Sigma W^T J^T) and stretches the quad over three
// standard deviations of the resulting ellipse; the pixel shader evaluates the Gaussian.
// A second pass writes the depth of the splats' nearly opaque cores, so that geometry
// drawn later is hidden behind the capture.
//
// The Jacobian comes from the projection matrix rather than from focal lengths, so
// perspective and orthographic views of either handedness need no special case. Matrices
// follow Max's effect conventions: row vectors, mul(v, M).
#pragma once

namespace vgs {

inline const char *SplatEffectSource = R"HLSL(
float4x4 gWorldView;
float4x4 gProjection;
float4 gViewport;      // width, height in pixels, then 1 / width, 1 / height
float4 gOptions;       // x: anti-aliased capture, y: exposure as a linear gain
float3 srgbToLinear(float3 c) {
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 linearToSrgb(float3 c) {
    return c <= 0.0031308 ? 12.92 * c : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
struct VertexIn {
    float2 corner : POSITION;
    float4 colour : COLOR0;
    float3 centre : TEXCOORD0;
    float3 covA : TEXCOORD1;   // xx xy xz
    float3 covB : TEXCOORD2;   // yy yz zz
};

struct VertexOut {
    float4 position : SV_POSITION;
    float4 colour : COLOR0;
    float2 offset : TEXCOORD0; // where in the ellipse, in standard deviations
};

VertexOut SplatVS(VertexIn IN) {
    VertexOut OUT = (VertexOut)0;
    float4 view = mul(float4(IN.centre, 1.0), gWorldView);
    float4 clip = mul(view, gProjection);
    if (clip.w <= 0.0) {
        OUT.position = float4(0, 0, 2, 1); // behind the eye: clipped away
        return OUT;
    }

    // d(ndc)/d(view position), scaled to pixels.
    float invW = 1.0 / clip.w;
    float3 px = float3(gProjection[0][0], gProjection[1][0], gProjection[2][0]);
    float3 py = float3(gProjection[0][1], gProjection[1][1], gProjection[2][1]);
    float3 pw = float3(gProjection[0][3], gProjection[1][3], gProjection[2][3]);
    float3 jx = (px - clip.x * invW * pw) * invW * (0.5 * gViewport.x);
    float3 jy = (py - clip.y * invW * pw) * invW * (0.5 * gViewport.y);

    float3x3 sigma = float3x3(IN.covA.x, IN.covA.y, IN.covA.z,
                              IN.covA.y, IN.covB.x, IN.covB.y,
                              IN.covA.z, IN.covB.y, IN.covB.z);
    float3x3 W = (float3x3)gWorldView;
    float3x3 sigmaView = mul(transpose(W), mul(sigma, W));

    float3 sx = mul(sigmaView, jx);
    float3 sy = mul(sigmaView, jy);
    float a0 = dot(jx, sx), b = dot(jx, sy), c0 = dot(jy, sy);
    // Low-pass filter of 0.3 pixels, as in the reference rasterizer.
    float a = a0 + 0.3, c = c0 + 0.3;
    float alpha = IN.colour.a;
    if (gOptions.x > 0.5) {
        // Trained with anti-aliasing: keep the integral where the filter widened the splat.
        float before = max(a0 * c0 - b * b, 0.0);
        float after = max(a * c - b * b, 1e-12);
        alpha *= sqrt(before / after);
    }
    if (alpha < 1.0 / 255.0) {
        OUT.position = float4(0, 0, 2, 1);
        return OUT;
    }

    float mid = 0.5 * (a + c);
    float radius = sqrt(max(0.25 * (a - c) * (a - c) + b * b, 0.0));
    float l1 = mid + radius;
    float l2 = max(mid - radius, 0.1);
    float2 axis1 = abs(b) > 1e-8 ? normalize(float2(b, l1 - a)) : (a >= c ? float2(1, 0) : float2(0, 1));
    float2 axis2 = float2(-axis1.y, axis1.x);
    float r1 = min(3.0 * sqrt(l1), 2048.0);
    float r2 = min(3.0 * sqrt(l2), 2048.0);

    float2 pixels = IN.corner.x * r1 * axis1 + IN.corner.y * r2 * axis2;
    float2 ndc = pixels / (0.5 * gViewport.xy);
    OUT.position = float4(clip.xy + ndc * clip.w, clip.z, clip.w);
    OUT.offset = IN.corner * 3.0;
    // Display-referred colours: the gizmo stage shows them unchanged. The exposure scales
    // the light each splat gives off.
    float3 rgb = max(IN.colour.rgb, 0.0);
    if (gOptions.y != 1.0)
        rgb = linearToSrgb(srgbToLinear(rgb) * gOptions.y);
    OUT.colour = float4(saturate(rgb), alpha);
    return OUT;
}

float4 SplatPS(VertexOut IN) : SV_Target {
    float power = -0.5 * dot(IN.offset, IN.offset);
    float alpha = min(0.99, IN.colour.a * exp(power));
    if (alpha < 1.0 / 255.0)
        discard;
    return float4(IN.colour.rgb, alpha);
}

// Depth only, where a splat is nearly opaque.
float4 SplatDepthPS(VertexOut IN) : SV_Target {
    float power = -0.5 * dot(IN.offset, IN.offset);
    if (IN.colour.a * exp(power) < 0.5)
        discard;
    return float4(0, 0, 0, 0);
}

technique11 Splats {
    pass P0 {
        SetVertexShader(CompileShader(vs_5_0, SplatVS()));
        SetGeometryShader(NULL);
        SetPixelShader(CompileShader(ps_5_0, SplatPS()));
    }
    pass P1 {
        SetVertexShader(CompileShader(vs_5_0, SplatVS()));
        SetGeometryShader(NULL);
        SetPixelShader(CompileShader(ps_5_0, SplatDepthPS()));
    }
}
)HLSL";

} // namespace vgs
