// [stage4-perf] Live HUD overlay for the swap-chain presentation path.
//
// The HUD is still drawn by GDI+ (Hud::Draw, unchanged text/layout/AA) but into a
// cached transparent premultiplied BGRA8 layer that is re-rendered only when the
// displayed values change.  Here the layer is alpha-blended over the final
// swap-chain back buffer, pixel-exact (Load by integer pixel coordinate, so no
// filtering can blur glyphs).  The offscreen F12/--capture path does not use this
// shader; it keeps the original GDI+ directly-over-scene composition.

struct HudOverlayOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

HudOverlayOut HudOverlayVS(uint vid : SV_VertexID) {
    HudOverlayOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

Texture2D<float4> gHudLayer : register(t0);

float4 HudOverlayPS(HudOverlayOut i) : SV_Target {
    int2 px = int2(i.pos.xy);
    // Premultiplied alpha (GDI+ PixelFormat32bppPARGB); the blend state is ONE / INV_SRC_ALPHA.
    return gHudLayer.Load(int3(px, 0));
}
