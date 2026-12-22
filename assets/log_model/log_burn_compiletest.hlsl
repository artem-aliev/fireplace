// Compile-only SM 5.0 wrapper for log_burn.hlsl (fxc /T ps_5_0).
// Not included by Firelight; used by scripts/validate_hlsl.ps1 to prove that the
// include compiles with the Windows SDK D3DCompiler without the engine shader.
#include "log_burn.hlsl"

cbuffer TestCB : register(b0) {
    float4 gTest;   // x=time, y=contact (-1 auto), z=kind (0/1/2), w=seed
    float4 gTest2;  // x=emberIntensity, y=relief, z=unused, w=unused
};

float4 PSMain(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 P = float3((uv.x - 0.5) * 0.46, (uv.y - 0.5) * 0.16, 0.03 * sin(uv.x * 17.0 + uv.y * 5.0));
    float3 N = normalize(float3(0.25 * (uv.x - 0.5), 0.6 * uv.y, 0.9));
    FLBInput i;
    i.position = P;
    i.normal = N;
    i.albedo = float3(0.25, 0.16, 0.09);
    i.roughness = 0.72;
    i.contact = gTest.y;
    i.kind = gTest.z;
    i.charTexel = float3(0.0, 0.0, 0.0);
    i.ashTexel = float3(0.0, 0.0, 0.0);
    FLBParams pp;
    pp.progress = saturate(uv.x);
    pp.time = gTest.x;
    pp.seed = gTest.w;
    pp.emberIntensity = gTest2.x;
    pp.relief = gTest2.y;
    FLBResult r = flbEvaluate(i, pp);
    // Touch every output field so fxc cannot dead-strip any branch.
    float diag = r.roughness + r.charMask + r.ashMask + r.crackMask + r.emberMask + r.temperatureK * 0.001 + r.contact + dot(abs(r.normal), 1.0);
    return float4(saturate(r.albedo + r.emission * 0.25), saturate(r.burn * 0.5 + diag * 0.05));
}
