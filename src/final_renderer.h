#pragma once

// Firelight gameplay — D3D11 renderer (merged perf + throw + fire/smoke + r2 light).
//
// 3D adaptation of the legacy renderer renderer:
//   * [splitwood] every live Jolt body is drawn from its own real split
//     log variant (4 OBJ meshes, 30.7k-46.8k tris, 3 material groups each)
//     transformed by its full 3D quaternion pose (VSMain/PSMain);
//   * the right-hand firewood rack boards are drawn as textured boxes with
//     RackVS/RackPS at the exact Jolt static colliders;
//   * the pixel shader includes assets/log_model/log_burn.hlsl unmodified;
//   * NO swap chain: the scene is rendered into a B8G8R8A8 offscreen target,
//     read back through a staging texture, and the GDI+ HUD is composited on
//     top of those pixels by the game host before BitBlt to the window.
//
// That makes the F12 screenshot, the on-screen window and the deterministic
// --capture files come from exactly the same composition path.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <DirectXMath.h>

#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <vector>

#include "final_frame.h"
#include "startup_progress.h"

using Microsoft::WRL::ComPtr;

struct FinalRendererConfig {
    std::filesystem::path objPath;
    // [splitwood] models directory holding the four split OBJ/MTL/maps.
    std::filesystem::path splitwoodDir;
    std::filesystem::path shaderPath;
    std::filesystem::path charPath;
    std::filesystem::path ashPath;
    int width = 1440;
    int height = 810;
    // [hi-res] Requested internal 3D scale for deterministic captures (1 =
    // native). The live path uses setLiveRenderScale() instead; F12/--capture
    // stay native unless --render-scale explicitly asks for a scaled capture.
    float renderScale = 1.0f;
    // [hi-res] Strength of the light unsharp mask applied to the scene when
    // the internal 3D target is smaller than the native output (0 = bilinear).
    float sharpenStrength = 0.30f;
    // [hi-res] Create GPU timestamp queries even without FIRELIGHT_PROFILE:
    // the adaptive live path needs the measured GPU frame cost as its signal.
    bool enableGpuTiming = false;
    // [portable] --software-render: skip hardware and use WARP.
    // (FIRELIGHT_FORCE_WARP=1 is checked inside FinalRenderer::init as well.)
    bool forceWarp = false;
    // [shell] Optional startup progress sink (interactive GUI only;
    // offscreen --capture leaves it null and takes the original inline path).
    firelight::startup::ProgressSink* progress = nullptr;
};

// WIC helpers (shared with the game host for PNG output).
struct FinalImageRGBA {
    int width = 0, height = 0;
    std::vector<uint8_t> px;
};
FinalImageRGBA finalLoadImageWic(IWICImagingFactory* wic, const std::filesystem::path& path);
void finalSavePngWic(IWICImagingFactory* wic, const std::filesystem::path& path,
                     const std::vector<uint8_t>& bgra, int w, int h);

class FinalRenderer {
public:
    void init(IWICImagingFactory* wic, const FinalRendererConfig& cfg);
    void resize(int w, int h);
    // Renders one frame and leaves the BGRA8 top-down pixels in pixels().
    void render(const GameRenderState& st);

    // [perf] Live presentation path (all optional; the offscreen path above is unchanged).
    //   * DXGI flip-model swap chain created for `hwnd`; the composite pass writes straight
    //     into its back buffer, so there is no staging readback, no GDI+ per frame, no BitBlt.
    //   * `hudOverlayPixels` / `hudBasePixels`, when non-null, are full-frame top-down
    //     premultiplied BGRA8 HUD layers (held-log overlay below, static base above) rendered
    //     by GDI+ only when their content changed; both are uploaded and alpha-blended over
    //     the back buffer by a tiny pixel shader (hud_overlay.hlsl).
    //   * F12 / --capture keep using render() + pixels() (the byte-exact reference composition).
    bool initLive(HWND hwnd);
    bool liveReady() const { return swapChain_ != nullptr; }
    void renderLive(const GameRenderState& st, const std::vector<uint8_t>* hudOverlayPixels, const std::vector<uint8_t>* hudBasePixels);
    // [hi-res] Live-only internal 3D scale. width()/height() and the HUD stay
    // native; render() (F12 / --capture) keeps using offscreenScale_.
    void setLiveRenderScale(float scale);
    // [hi-res] Offscreen test override (--capture --render-scale fixed:F).
    void setOffscreenRenderScale(float scale);
    // [hi-res] Adaptive live path: use the cheap trim pass + scale composite
    // even when the scale has climbed back to 1.0 (native), so the composite
    // cost does not jump discontinuously at the cap.
    void setLiveAdaptiveComposite(bool on) { liveAdaptiveComposite_ = on; }
    int renderWidth() const { return renderW_; }
    int renderHeight() const { return renderH_; }
    float liveRenderScale() const { return liveScale_; }
    bool uncapped = false;             // live: Present(0[, ALLOW_TEARING]) instead of vsync Present(1)
    int presentMode = 0;               // 0 = vsync, 1 = uncapped + tearing allowed, 2 = uncapped discard
    bool tearingSupported = false;
    double lastPresentMs = 0.0;
    // Averages of the live GPU timestamp ring since the previous call (outAvgMs[7]: env, logs+rack,
    // fire, bloom, composite, HUD overlay, total GPU frame).  Returns false when profiling is off.
    bool consumeGpuProfile(double outAvgMs[7], int& outSamples);

    const std::vector<uint8_t>& pixels() const { return frame_; }
    int width() const { return width_; }
    int height() const { return height_; }
    float logicalScale() const { return logicalScale_; }
    float logicalOffsetX() const { return logicalOffX_; }
    float logicalOffsetY() const { return logicalOffY_; }

    // Projects a physics world point (metres, core coordinates) into the
    // 1600x900 logical UI canvas using the same matrix the shaders use.
    bool projectWorldToLogical(float x, float y, float z, float& lx, float& ly) const;
    // 3D mouse aim: unprojects a logical-canvas pixel through the game
    // camera and intersects that ray with the horizontal plane y = planeY.
    // Returns false when the ray is parallel to / pointing away from the plane.
    bool screenToWorldPlane(float lx, float ly, float planeY, float& wx, float& wz) const;
    // [gameplay] Point-select: unprojects a logical-canvas pixel through the
    // SAME camera matrices into a world-space ray.  (ox,oy,oz) is the camera eye
    // and (fx-ox, fy-oy, fz-oz) is the ray vector to the far plane; its length is
    // the maximum distance tested by World::raycastLog(id, origin, vector, t).
    bool screenToWorldRay(float lx, float ly, float& ox, float& oy, float& oz, float& fx, float& fy, float& fz) const;
    // World-space camera eye (metres) as used by the current frame.
    void cameraEye(float& x, float& y, float& z) const { x = eye_.x; y = eye_.y; z = eye_.z; }
    // [gameplay] Re-evaluate the view-projection matrices for a framing
    // BEFORE the next render (used by the live host so a pointer raycast made
    // in the same tick uses exactly the camera that frame will present).
    void prepareCameraForFrame(int viewMode) { updateCamera(viewMode); }
    // Screen-right (camera-horizontal) axis in world space, unit length, y = 0.
    // ArrowUp/Down pitch the held log about this axis.
    void cameraRight(float& x, float& y, float& z) const { x = camRight_.x; y = camRight_.y; z = camRight_.z; }

    std::string gpuName;
    UINT featureLevel = 0;
    size_t vramMB = 0;
    // [portable] D3D11 backend actually in use.  softwareRenderer is true only
    // when the device was created with D3D_DRIVER_TYPE_WARP (forced or automatic fallback).
    bool softwareRenderer = false;
    bool softwareForced = false;         // forced by --software-render / FIRELIGHT_FORCE_WARP
    bool hardwareAttemptFailed = false;  // automatic fallback after hardware device creation failed
    unsigned adapterVendorId = 0;
    unsigned adapterDeviceId = 0;
    std::string renderBackendReason;
    double initMs = 0.0;
    int meshTriangles = 0;
    int groupCount = 0;
    size_t vertexCount = 0;
    std::string initLog;

    // [perf] optional GPU pass timing (enabled by FIRELIGHT_PROFILE=1).
    // Milliseconds for the latest frame whose timestamp queries resolved:
    //   0 env backdrop, 1 logs+rack, 2 legacy/volumetric fire, 3 bloom chain,
    //   4 composite, 5 composited copy to staging, 6 whole GPU frame.
    bool profileGpu = false;
    double gpuMs[7] = {};

    struct Material {
        std::string name;
        ComPtr<ID3D11ShaderResourceView> albedo, normal, rough, ao;
    };
    struct Group { std::string material; UINT start = 0, count = 0; int kind = 0; };
    // [splitwood] one geometry buffer set per real split-log variant.
    struct SplitMeshBuffers {
        ComPtr<ID3D11Buffer> vb, ib;
        std::vector<Group> groups;
        int triangles = 0;
        size_t vertices = 0;
        size_t bufferVertices = 0;   // [visual] per-chunk duplicated vertex count
        std::string name;
    };

private:
    // All heavy D3D/OBJ code lives in final_renderer.cpp; these raw handles are
    // kept here as plain pointers so this header stays light for the game host.
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11VertexShader> vs_, bgVS_, rackVS_;
    ComPtr<ID3D11PixelShader> ps_, bgPS_, firePS_, legacyFirePS_, contactFirePS_, bloomPS_, compPS_, rackPS_;
    // [hi-res] cheap composite for reduced internal resolution: 220-tap trim
    // -> 1x1 pass, then a native-output composite with hardware bilinear or a
    // light sharpening resample. Native captures keep compPS_ untouched.
    ComPtr<ID3D11PixelShader> compScalePS_, compTrimPS_;
    ComPtr<ID3D11Texture2D> trimTex_;
    ComPtr<ID3D11RenderTargetView> trimRtv_;
    ComPtr<ID3D11ShaderResourceView> trimSrv_;
    // [environment] fireplace environment backdrop (EnvPS, env_render.hlsl)
    ComPtr<ID3D11PixelShader> envPS_;
    ComPtr<ID3D11InputLayout> layout_, rackLayout_;
    ComPtr<ID3D11RasterizerState> rast_;
    ComPtr<ID3D11SamplerState> samp_, sampClamp_;
    ComPtr<ID3D11BlendState> blendOpaque_, blendAdd_;
    ComPtr<ID3D11DepthStencilState> depthOn_, depthOff_, depthNoWrite_;
    ComPtr<ID3D11Buffer> vb_, ib_, cb_, flameCB_, bounceCB_, rackVB_;
    // [perf] GPU timestamp queries (only created when profileGpu is true).
    ComPtr<ID3D11Query> tsDisjoint_;
    std::vector<ComPtr<ID3D11Query>> tsMarks_;
    // Timestamp ring for the asynchronous live path (resolved when the driver reports the
    // data ready, never stalling the CPU).  Indices 0..6: env, logs+rack, fire, bloom,
    // composite, HUD, total.
    struct GpuTsSlot { ComPtr<ID3D11Query> disjoint; ComPtr<ID3D11Query> marks[7]; };
    static constexpr int kTsRing = 8;
    GpuTsSlot tsRing_[kTsRing];
    int tsRingNext_ = 0;
    bool tsRingPending_[kTsRing] = {};
    double gpuLiveAccumMs_[7] = {};
    int gpuLiveSamples_ = 0;
    void resolveGpuSlot(int slot);
    // Live presentation resources.
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> backbufferRtv_;
    ComPtr<ID3D11Texture2D> hudBaseTex_, hudOverlayTex_;
    ComPtr<ID3D11ShaderResourceView> hudBaseSrv_, hudOverlaySrv_;
    ComPtr<ID3D11VertexShader> hudVS_;
    ComPtr<ID3D11PixelShader> hudPS_;
    ComPtr<ID3D11BlendState> blendPremul_;
    void createHudResources();
    void renderInternal(const GameRenderState& st, bool live, const std::vector<uint8_t>* hudOverlayPixels, const std::vector<uint8_t>* hudBasePixels);
    ComPtr<ID3D11Texture2D> rt_, depthTex_, staging_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID3D11DepthStencilView> dsv_;
    ComPtr<ID3D11ShaderResourceView> depthSrv_;   // R32_FLOAT view of depthTex_, read by FirePS
    ComPtr<ID3D11ShaderResourceView> whiteSrv_, charSrv_, ashSrv_;
    // [environment] 18 CC0 material maps of env_render.hlsl, bound t6..t23 in pass 1 only
    std::vector<ComPtr<ID3D11ShaderResourceView>> envSrvs_;

    // stage3-flame HDR pipeline (see firelight_render.hlsl / reports/stage3-flame).
    //   hdrScene_ : linear HDR radiance of backdrop + logs (R16G16B16A16_FLOAT, full res)
    //   hdrFire_  : volumetric fire emission (R16G16B16A16_FLOAT, full res; occluded
    //               in FirePS by clamping rays at the R32_FLOAT scene depth)
    //   bloomA_/B_: tight fire bloom at 1/4 res (ping-pong), bloomC_/D_: wide at 1/8 res
    ComPtr<ID3D11Texture2D> hdrScene_, hdrFire_, bloomA_, bloomB_, bloomC_, bloomD_;
    ComPtr<ID3D11RenderTargetView> hdrSceneRtv_, hdrFireRtv_, bloomARtv_, bloomBRtv_, bloomCRtv_, bloomDRtv_;
    ComPtr<ID3D11ShaderResourceView> hdrSceneSrv_, hdrFireSrv_, bloomASrv_, bloomBSrv_, bloomCSrv_, bloomDSrv_;
    // Per-frame 3D fuel field voxelised on the CPU from the contact-rooted flame
    // particles of GameRenderState (flamePos/flameData); sampled by the raymarch.
    ComPtr<ID3D11Texture3D> fuelTex_;
    ComPtr<ID3D11ShaderResourceView> fuelSrv_;
    std::vector<float> fuelVol_;
    float lastFuelMax_ = 0.0f;   // max voxel of the last buildFuelVolume() (young-fire normalisation)
    int renderW_ = 0, renderH_ = 0;   // internal 3D size (<= native width_/height_)
    float liveScale_ = 1.0f;
    float offscreenScale_ = 1.0f;
    bool liveAdaptiveComposite_ = false;
    float sharpenStrength_ = 0.30f;   // [hi-res] light unsharp amount for upscaling
    int fireW_ = 0, fireH_ = 0, bloomW_ = 0, bloomH_ = 0, bloomWW_ = 0, bloomWH_ = 0;

    std::vector<Material> materials_;
    std::vector<Group> groups_;
    std::vector<Material> splitMaterials_;
    SplitMeshBuffers splitMeshes_[4];
    // [splitwood] VS b2: one tiny immutable CB per body slot (gDrawBody).
    // Drawing each body separately keeps its original slot for all GPU arrays.
    ComPtr<ID3D11Buffer> drawCB_[kFinalMaxBodies];

    int width_ = 0, height_ = 0;
    DirectX::XMFLOAT4X4 viewProj_{}, invViewProj_{};
    DirectX::XMFLOAT3 eye_{};
    DirectX::XMFLOAT3 camRight_{ 0.997564f, 0.0f, -0.069756f };
    float logicalScale_ = 1.0f, logicalOffX_ = 0.0f, logicalOffY_ = 0.0f;
    float renderLogicalScale_ = 1.0f, renderLogicalOffX_ = 0.0f, renderLogicalOffY_ = 0.0f;
    std::vector<uint8_t> frame_;

    void createTargets(int rw, int rh);
    void retarget(int rw, int rh);
    // viewMode: 0 = wide/default framing (whole rack + hearth), 1 = fire hero
    // close-up (burning / burned-out; hearth fills the frame, rack cropped right).
    void updateCamera(int viewMode = 0);
    // Voxelises the live flame particles into fuelVol_ and returns the world-space
    // box the volume covers.  Deterministic: depends only on the frame state.
    void buildFuelVolume(const GameRenderState& st, int nf,
                         DirectX::XMFLOAT3& boxMin, DirectX::XMFLOAT3& boxMax);
    ComPtr<ID3D11ShaderResourceView> makeSrv(IWICImagingFactory* wic, const std::filesystem::path& path,
                                             const char* label, bool mips, bool compress);
    ComPtr<ID3D11ShaderResourceView> makeWhiteSrv();
    Material* materialFor(const std::string& name);
    Material* splitMaterialFor(const std::string& name);
};
