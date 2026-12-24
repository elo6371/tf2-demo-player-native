// Frame: the per-frame pass sequence (draw), the HUD pass and the HUD primitive lists.
//
// One translation unit of the renderer split: the bodies were moved verbatim out
// of native_renderer.cpp, so pass order, thresholds and trace text are unchanged.

#include "native_renderer.h"
#include "renderer_internal.h"

#include "entity_model.h"
#include "hud_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {

namespace {
void drawModelRange(ID3D11DeviceContext* context, ID3D11Buffer* vertices,
    ID3D11Buffer* instances, ID3D11Buffer* indices, UINT first, UINT count,
    UINT firstInstance, UINT instanceCount) {
  constexpr UINT strides[] = {sizeof(EntityModelGpuVertex), sizeof(EntityModelInstanceGpu)};
  ID3D11Buffer* buffers[] = {vertices, instances};
  const UINT offsets[] = {indices ? 0u : first * strides[0], 0u};
  context->IASetVertexBuffers(0, 2, buffers, strides, offsets);
  if (indices) {
    context->IASetIndexBuffer(indices, DXGI_FORMAT_R32_UINT, 0);
    context->DrawIndexedInstanced(count, instanceCount, first, 0, firstInstance);
  } else {
    context->DrawInstanced(count, instanceCount, 0, firstInstance);
  }
}

// T105: the face order the shader and the struct agree on. Named here so the
// fill below cannot be written in a different order from the one
// ModelLightingConstants documents.
enum ModelCubeFace { CubePosX = 0, CubeNegX = 1, CubePosY = 2, CubeNegY = 3, CubePosZ = 4, CubeNegZ = 5 };

// T105: the bounce shares, and why the brief's two sun coefficients are higher
// than the brief's.
//
// The brief hands the six faces these shares of the map's sun: 0.6 on the sky
// face, 0.25 on the four walls, and none at all on the ground. Measured on the
// reference tick those shares, times the map's own sun and ambient, put the
// away-from-the-sun faces of a body between 0.22 and 0.52 -- BELOW the floor of
// the flat fake arm this replaces (0.62 + 0.38 * dot, i.e. 0.62 worst case).
// The capture showed exactly that: the doorway body's shadow side went from a
// mean of 76.6 to 67.7 and its dark<24 share from 1.9% to 10.5%, while the sun
// side gained 39 luminance. A change that is free to darken a body is not
// closing "back-lit characters are dead black", it is moving the problem.
//
// The missing term is the one a baked lightmap carries and a six-face cube
// cannot: indirect light. A sunlit outdoor map bounces a large fraction of its
// sun off the ground and the walls, which is why TF2 models in shadow still
// read. So the walls and the ground get a share of the sun as bounce, sized by
// one property that can be checked without a capture and is asserted in
// t105-lighting-floor.py:
//
//     min over all surface directions of the new lighting
//       >= min over all directions of the arm it replaces  (0.62)
//
// i.e. NO surface direction can come out darker than the flat fake's darkest
// direction, while every direction facing the sun or the sky comes out brighter.
// On the reference tick's sun (0.5945 per channel after the map's colour and
// intensity, ambient 0.2433) the three faces land at 0.90 (sky), 0.81 (walls)
// and 0.67 (ground) after the exposure below. The ground is the minimum of the
// whole sphere -- the sun term is additive and never subtracts, so a face that
// receives the least sun sets the floor -- and 0.67 clears the old arm's 0.62 by
// 0.05, which is the margin that keeps a floating-point tie off the gate.
constexpr float kModelSideSunShare = 0.58f;
constexpr float kModelGroundSunShare = 0.50f;

// T105: the exposure the six faces and the sun are multiplied by.
//
// This is not a taste knob, and the number is measured rather than chosen. The
// map's own sun and ambient, added up the way the block below adds them, are in
// a 0..1 "how much of the light is here" range -- but a TF2 model texture is
// authored to be multiplied by BAKED LIGHTMAP values, which on an outdoor map
// like this one sit well above 1, because the bake carries bounced light that a
// single sun+ambient pair cannot. Feeding the raw range to the model pass put
// the lit bodies at a mean luminance of 81 where the old hardcoded fake arm --
// a flat 0.62..1.0, i.e. ~0.85 -- put them at 104, and the capture showed it:
// 9928 entity pixels got darker and none got brighter.
//
// 1.5 is what brings the block back onto that scale. It is ONE constant applied
// to the whole block (faces and sun alike -- scaling only one would tilt the
// ambient/sun ratio the distribution above was chosen for), and it is the
// number that puts the ground face a measured 0.05 above the old floor, so a
// reader who moves it can see both ends of the bargain move in the capture
// trace instead of having to re-derive six faces.
constexpr float kModelLightingExposure = 1.5f;

void scaleColour(float colour[3], float scale) {
  colour[0] *= scale;
  colour[1] *= scale;
  colour[2] *= scale;
}
}

// T105: the model lighting block for this frame.
//
// Two regimes, and which one runs is decided by whether the map declared a sun,
// not by whether --world-lights is on: the entity pass never consulted that
// switch (it forces the lightmap intensity to neutral and takes whatever
// direction it is given), so hanging the model block off it would have made
// this feature depend on an unrelated switch.
//
//   DECLARED   the map's own sun and ambient, folded into the six faces. The
//              sun's colour is multiplied in here because the cbuffer carries
//              only its intensity -- the layout is the brief's, and one scalar
//              is enough when the faces are already coloured.
//   DEFAULT    no sun in the BSP, so a warm sky and a cold ground constant. Not
//              a guess from taste: this is the fallback the brief asks for, and
//              every number below is visible in the capture trace so a reader
//              can disagree with it by reading the line rather than the code.
//
// The distribution across the faces is deliberately crude and stated as such:
// a surface facing the sky receives the sun plus the ambient; one facing the
// ground receives the ambient plus the ground's share of the bounced sun; the
// four walls receive most of the ambient plus a larger bounce share. The bounce
// shares are not free parameters -- the constants above fix them with a floor
// that can be read off without a capture. Real irradiance would need a
// prefiltered environment, which is the next step's problem, not this one's.
// task-37/LT-4: the A-column readings, computed from the data this frame hands
// the shader. samples is the size of the de-duplicated leaf table the upload
// path produced (already temporally smoothed when bit0 is armed); darkened
// counts cubes whose six-face mean luminance is under kAmbientMin; boosted
// counts cubes whose continuous lift is actually > 1.0001.
//
// The arithmetic below is a deliberate twin of the shader's boost block in
// native_renderer_shaders.cpp: mean luminance 0.299/0.587/0.114 over the cube's
// six faces, target = min(min, max(sun.w * fraction, avg)), boost = clamp(
// target / max(avg, 1e-4), 1, factor). The constants are the r_ambient* engine
// defaults. A twin that drifted would still print plausible numbers, so the
// OFF/ON capture checks the branch itself moves pixels as well; neither check
// is enough on its own -- that is the LT-3 lesson this column inherits.
Renderer::AmbientSmoothStats Renderer::ambientSmoothStats(
    const ModelLightingConstantsData& lighting) const {
  AmbientSmoothStats stats;
  if (ambientCubeArmMask() == 0) return stats;
  stats.samples = ambientSmoothCubes_.size();
  const float directLightIntensity = lighting.sunDirectionAndIntensity.w;
  const bool boostArmed = ambientBoostEffective();
  for (const auto& cube : ambientSmoothCubes_) {
    float avgAmbient = 0.0f;
    for (int face = 0; face < kLeafAmbientFaces; ++face) {
      const std::array<float, 4>& leaf = cube.rgb[static_cast<std::size_t>(face)];
      avgAmbient += 0.299f * leaf[0] + 0.587f * leaf[1] + 0.114f * leaf[2];
    }
    avgAmbient /= static_cast<float>(kLeafAmbientFaces);
    if (avgAmbient < kAmbientMin) ++stats.darkened;
    if (!boostArmed) continue;
    const float target = std::min(kAmbientMin,
      std::max(directLightIntensity * kAmbientFraction, avgAmbient));
    const float boost = std::clamp(target / std::max(avgAmbient, 1.0e-4f),
      1.0f, kAmbientFactor);
    if (boost > 1.0001f) ++stats.boosted;
  }
  return stats;
}

ModelLightingConstantsData Renderer::buildModelLightingConstants() const {
  ModelLightingConstantsData constants{};
  // LT-3: z is the diffuse-warp arm, and it is written from the LUT's presence
  // rather than from the switch alone. The switch on with no decodable
  // lightwarp texture must leave z at 0, because z = 1 with no texture bound
  // at t13 reads whatever the register happens to hold -- a wrong picture
  // rather than an unchanged one. modelLightwarpEffective() is that
  // conjunction, and buildModelLightingConstants is the one place z is set.
  // task-37/LT-4: w is the ambient-cube arm MASK (bit0 = smooth, bit1 = boost,
  // 0..3, default 0 = inert). The two halves are decoupled: the shader gates the
  // stateless boost on bit1, while bit0 selects the temporally smoothed table
  // uploadLeafAmbientCubes already baked into the rows. z above stays LT-3's
  // diffuse warp untouched.
  constants.lightingParams = DirectX::XMFLOAT4(modelLightingEffective() ? 1.0f : 0.0f,
    settings_.modelLightingTrace ? 1.0f : 0.0f, modelLightwarpEffective() ? 1.0f : 0.0f,
    static_cast<float>(ambientCubeArmMask()));
  if (settings_.daModelLighting) {
    constants.lightingParams.x = 2.0f;
    for (auto& face : constants.ambientCube) face = DirectX::XMFLOAT4(0.35f, 0.35f, 0.35f, 0.0f);
    if (worldLights_.sunPresent) {
      for (int channel = 0; channel < 3; ++channel) {
        constants.ambientCube[channel].w = std::pow(std::max(worldLights_.sunColor[channel], 0.0f), 2.2f)
          * worldLights_.sunIntensity;
      }
      constants.sunDirectionAndIntensity = DirectX::XMFLOAT4(worldLights_.sunDirection[0],
        worldLights_.sunDirection[1], worldLights_.sunDirection[2], 0.0f);
    }
    return constants;
  }

  float sky[3];
  float ground[3];
  float sides[3];
  float sunDirection[3];
  float sunIntensity = 0.0f;
  if (worldLights_.sunPresent) {
    // The map's sun. sunDirection is the direction TO the light, which is what
    // the shader's dot(n, L) wants, and it is the same vector the world pass
    // uploads as sunDirectionAndMode.xyz -- one convention for both passes.
    for (int component = 0; component < 3; ++component) {
      sunDirection[component] = worldLights_.sunDirection[component];
    }
    const float sunScale = worldLights_.sunIntensity;
    for (int component = 0; component < 3; ++component) {
      const float sun = worldLights_.sunColor[component] * sunScale;
      const float ambient = worldLights_.ambientColor[component] * worldLights_.ambientIntensity;
      sky[component] = sun * 0.6f + ambient;
      ground[component] = ambient * 0.6f + sun * kModelGroundSunShare;
      sides[component] = ambient * 0.8f + sun * kModelSideSunShare;
    }
    sunIntensity = sunScale;
  } else {
    // No sun in this map. The direction is the engine's own default light (the
    // one lightDirectionAndMode carries a few hundred lines below), so a model
    // is lit from where the world's directional term thinks the light is.
    sunDirection[0] = 0.35f; sunDirection[1] = -0.45f; sunDirection[2] = 0.82f;
    // Sized so the same floor holds with the exposure below and no map sun to
    // read: ground 0.44 * 1.5 = 0.66 >= 0.62, walls 0.53 * 1.5 = 0.80, sky
    // 0.90 * 1.5 = 1.35. The ground is the cool one, the sky the warm one.
    sky[0] = 0.90f; sky[1] = 0.84f; sky[2] = 0.72f;
    ground[0] = 0.36f; ground[1] = 0.40f; ground[2] = 0.44f;
    sides[0] = 0.53f; sides[1] = 0.52f; sides[2] = 0.50f;
    sunIntensity = 0.55f;
  }
  // The faces and the sun carry the same exposure: scaling only one of them
  // would tilt the ambient/sun ratio the distribution above was chosen for.
  scaleColour(sky, kModelLightingExposure);
  scaleColour(ground, kModelLightingExposure);
  scaleColour(sides, kModelLightingExposure);
  sunIntensity *= kModelLightingExposure;
  auto face = [](DirectX::XMFLOAT4& output, const float colour[3]) {
    output = DirectX::XMFLOAT4(colour[0], colour[1], colour[2], 1.0f);
  };
  face(constants.ambientCube[CubePosX], sides);
  face(constants.ambientCube[CubeNegX], sides);
  face(constants.ambientCube[CubePosY], sides);
  face(constants.ambientCube[CubeNegY], sides);
  face(constants.ambientCube[CubePosZ], sky);
  face(constants.ambientCube[CubeNegZ], ground);
  constants.sunDirectionAndIntensity = DirectX::XMFLOAT4(
    sunDirection[0], sunDirection[1], sunDirection[2], sunIntensity);
  return constants;
}

void Renderer::beginGpuFrameTiming() {
  ++gpuFrameNumber_;
  frameTimingStats_.gpuDrawFrame = 0;
  if (!gpuFrameTimingEnabled_ || !device_ || !context_) return;
  GpuFrameQuery& slot = gpuFrameQueries_[(gpuFrameNumber_ - 1) % gpuFrameQueries_.size()];
  if (!slot.disjoint) {
    D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP, 0};
    if (FAILED(device_->CreateQuery(&desc, slot.begin.ReleaseAndGetAddressOf()))
        || FAILED(device_->CreateQuery(&desc, slot.end.ReleaseAndGetAddressOf()))) return;
    desc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    if (FAILED(device_->CreateQuery(&desc, slot.disjoint.ReleaseAndGetAddressOf()))) return;
  }
  if (slot.frame != 0) {
    constexpr UINT kNoFlush = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
    UINT64 begin = 0;
    UINT64 end = 0;
    const auto status = context_->GetData(slot.disjoint.Get(), &frequency, sizeof(frequency), kNoFlush);
    if (status == S_FALSE) return;
    if (status == S_OK && !frequency.Disjoint && frequency.Frequency != 0) {
      const auto beginStatus = context_->GetData(slot.begin.Get(), &begin, sizeof(begin), kNoFlush);
      const auto endStatus = context_->GetData(slot.end.Get(), &end, sizeof(end), kNoFlush);
      if (beginStatus == S_FALSE || endStatus == S_FALSE) return;
      if (beginStatus == S_OK && endStatus == S_OK && end >= begin) {
        frameTimingStats_.gpuDrawMs = 1000.0 * static_cast<double>(end - begin)
          / static_cast<double>(frequency.Frequency);
        frameTimingStats_.gpuDrawFrame = slot.frame;
      }
    }
  }
  slot.frame = gpuFrameNumber_;
  context_->Begin(slot.disjoint.Get());
  context_->End(slot.begin.Get());
  activeGpuFrameQuery_ = &slot;
}

void Renderer::endGpuFrameTiming() {
  if (!activeGpuFrameQuery_) return;
  context_->End(activeGpuFrameQuery_->end.Get());
  context_->End(activeGpuFrameQuery_->disjoint.Get());
  activeGpuFrameQuery_ = nullptr;
}

void Renderer::resetGpuFrameTiming() {
  activeGpuFrameQuery_ = nullptr;
  gpuFrameQueries_ = {};
}

bool Renderer::draw(float clearRed, float clearGreen, float clearBlue) {
  return draw(clearRed, clearGreen, clearBlue, nullptr);
}

bool Renderer::draw(float clearRed, float clearGreen, float clearBlue, const RECT* viewport) {
  frameTimingStats_.drawTotalMs = 0.0;
  frameTimingStats_.drawD3dMs = 0.0;
  frameTimingStats_.drawD2dMs = 0.0;
  frameTimingStats_.drawCaptureMs = 0.0;
  frameTimingStats_.drawPresentMs = 0.0;
  bool drawn = false;
  {
    FrameScopedTimer totalScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawTotalMs);
    beginGpuFrameTiming();
    paneCountThisDraw_ = 1;
    paneIndexThisDraw_ = 0;
    syncPrimaryPaneCamera();
    drawn = drawPaneInternal(clearRed, clearGreen, clearBlue, 0, 1, viewport);
    endGpuFrameTiming();
  }
  frameTimingStats_.drawD3dMs = (std::max)(0.0, frameTimingStats_.drawTotalMs
    - frameTimingStats_.drawD2dMs - frameTimingStats_.drawCaptureMs - frameTimingStats_.drawPresentMs);
  return drawn;
}

bool Renderer::drawPopout(float clearRed, float clearGreen, float clearBlue) {
  if (!context_ || !popoutSwapChain_ || !popoutTarget_ || !popoutDepthStencilView_
      || popoutWidth_ < 2u || popoutHeight_ < 2u) {
    return false;
  }
  struct PopoutStateGuard {
    Renderer& r;
    Microsoft::WRL::ComPtr<IDXGISwapChain> savedSwapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> savedTarget;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> savedDsv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> savedMsaa;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> savedResolvedTarget;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> savedResolveDest;
    UINT savedWidth = 0;
    UINT savedHeight = 0;
    PrePresentHook savedPrePresentHook = nullptr;
    void* savedPrePresentUser = nullptr;
    std::wstring savedCapturePath;
    std::wstring savedCaptureDepthPath;
    bool savedHudEnabled = false;
    bool savedSniperZoomed = false;
    std::optional<bool> savedMapOverviewBlurOpen;
    bool savedVsync = false;
    DirectX::XMFLOAT4X4 savedFrameView{};
    float savedFrameEye[3] = {};
    float savedFrameForward[3] = {};
    float savedFrameUp[3] = {};
    float savedFrameRight[3] = {};
    decltype(Renderer::paneBoundary_) savedPaneBoundary{};
    std::vector<HudPrimitive> savedProjectedSceneText;
    std::uint32_t savedPaneCountThisDraw = 1u;
    std::uint32_t savedPaneIndexThisDraw = 0u;
    explicit PopoutStateGuard(Renderer& renderer) : r(renderer) {
      savedSwapChain = r.swapChain_;
      savedTarget = r.target_;
      savedDsv = r.depthStencilView_;
      savedMsaa = r.multisampleScene_;
      savedResolvedTarget = r.resolvedTarget_;
      savedResolveDest = r.resolveDestination_;
      savedWidth = r.width_;
      savedHeight = r.height_;
      savedPrePresentHook = r.prePresentHook_;
      savedPrePresentUser = r.prePresentUser_;
      savedCapturePath = r.capturePath_;
      savedCaptureDepthPath = r.captureDepthPath_;
      savedHudEnabled = r.hudEnabled_;
      savedSniperZoomed = r.sniperZoomed_;
      savedMapOverviewBlurOpen = r.mapOverviewBlurOpen_;
      savedVsync = r.settings_.vsync;
      savedFrameView = r.frameView_;
      for (int i = 0; i < 3; ++i) {
        savedFrameEye[i] = r.frameEye_[i];
        savedFrameForward[i] = r.frameForward_[i];
        savedFrameUp[i] = r.frameUp_[i];
        savedFrameRight[i] = r.frameRight_[i];
      }
      savedPaneBoundary = r.paneBoundary_;
      savedProjectedSceneText = std::move(r.projectedSceneText_);
      savedPaneCountThisDraw = r.paneCountThisDraw_;
      savedPaneIndexThisDraw = r.paneIndexThisDraw_;

      r.swapChain_ = r.popoutSwapChain_;
      r.target_ = r.popoutTarget_;
      r.depthStencilView_ = r.popoutDepthStencilView_;
      r.multisampleScene_.Reset();
      r.resolvedTarget_.Reset();
      r.resolveDestination_.Reset();
      r.width_ = r.popoutWidth_;
      r.height_ = r.popoutHeight_;
      r.prePresentHook_ = nullptr;
      r.prePresentUser_ = nullptr;
      r.capturePath_.clear();
      r.captureDepthPath_.clear();
      r.hudEnabled_ = false;
      r.sniperZoomed_ = false;
      r.mapOverviewBlurOpen_.reset();
      r.settings_.vsync = false;
      r.projectedSceneText_.clear();
      r.paneCountThisDraw_ = kPaneMaxPanes;
      r.paneIndexThisDraw_ = 1u;
    }
    ~PopoutStateGuard() {
      if (r.context_) r.context_->OMSetRenderTargets(0, nullptr, nullptr);
      r.swapChain_ = savedSwapChain;
      r.target_ = savedTarget;
      r.depthStencilView_ = savedDsv;
      r.multisampleScene_ = savedMsaa;
      r.resolvedTarget_ = savedResolvedTarget;
      r.resolveDestination_ = savedResolveDest;
      r.width_ = savedWidth;
      r.height_ = savedHeight;
      r.prePresentHook_ = savedPrePresentHook;
      r.prePresentUser_ = savedPrePresentUser;
      r.capturePath_ = savedCapturePath;
      r.captureDepthPath_ = savedCaptureDepthPath;
      r.hudEnabled_ = savedHudEnabled;
      r.sniperZoomed_ = savedSniperZoomed;
      r.mapOverviewBlurOpen_ = savedMapOverviewBlurOpen;
      r.settings_.vsync = savedVsync;
      r.frameView_ = savedFrameView;
      for (int i = 0; i < 3; ++i) {
        r.frameEye_[i] = savedFrameEye[i];
        r.frameForward_[i] = savedFrameForward[i];
        r.frameUp_[i] = savedFrameUp[i];
        r.frameRight_[i] = savedFrameRight[i];
      }
      r.paneBoundary_ = savedPaneBoundary;
      r.projectedSceneText_ = std::move(savedProjectedSceneText);
      r.paneCountThisDraw_ = savedPaneCountThisDraw;
      r.paneIndexThisDraw_ = savedPaneIndexThisDraw;
    }
  };

  PopoutStateGuard guard(*this);
  const float colour[4] = { clearRed, clearGreen, clearBlue, 1.0f };
  context_->OMSetRenderTargets(1, target_.GetAddressOf(), depthStencilView_.Get());
  context_->ClearRenderTargetView(target_.Get(), colour);
  const RECT popoutRect{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
  return drawPaneInternal(clearRed, clearGreen, clearBlue, 1u, kPaneMaxPanes, &popoutRect);
}

// U4 step 2b: two panes, one surface, one clock. The panes are composed by
// running the same draw body twice with disjoint viewports; the demo playback
// clock is shared by design (see docs/U4-PANE-OWNERSHIP-2026-11-16.md), so this
// is a viewport/camera split and not a second simulation.
bool Renderer::drawSplit(float clearRed, float clearGreen, float clearBlue,
                         const RECT* sceneViewport, float splitFraction) {
  if (!context_ || !target_ || !swapChain_) return false;
  frameTimingStats_.drawTotalMs = 0.0;
  frameTimingStats_.drawD3dMs = 0.0;
  frameTimingStats_.drawD2dMs = 0.0;
  frameTimingStats_.drawCaptureMs = 0.0;
  frameTimingStats_.drawPresentMs = 0.0;
  bool drawn = true;
  {
    FrameScopedTimer totalScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawTotalMs);
    beginGpuFrameTiming();
    paneCountThisDraw_ = kPaneMaxPanes;
    syncPrimaryPaneCamera();
    paneDepthClears_ = 0;
    DirectX::XMFLOAT4X4 primaryView{};
    float primaryEye[3] = {};
    float primaryForward[3] = {};
    float primaryUp[3] = {};
    float primaryRight[3] = {};
    RECT splitBounds{};
    if (sceneViewport) splitBounds = *sceneViewport;
    const LONG splitWidth = splitBounds.right - splitBounds.left;
    const bool useSceneSplit = paneLayout_ == PaneLayout::Split && splitWidth >= 2;
    for (std::uint32_t pane = 0; pane < kPaneMaxPanes; ++pane) {
      paneIndexThisDraw_ = pane;
      RECT paneViewport = splitBounds;
      if (useSceneSplit) {
        const LONG divider = splitBounds.left + std::clamp(
          static_cast<LONG>(splitWidth * splitFraction), 1L, splitWidth - 1L);
        if (pane == 0) paneViewport.right = divider;
        else paneViewport.left = divider;
      }
      drawn = drawPaneInternal(clearRed, clearGreen, clearBlue, pane, kPaneMaxPanes,
        useSceneSplit ? &paneViewport : nullptr) && drawn;
      if (useSceneSplit && pane == 0u && drawn) {
        paneBoundary_.sceneX = splitBounds.left;
        paneBoundary_.sceneY = splitBounds.top;
        paneBoundary_.sceneWidth = splitWidth;
        paneBoundary_.sceneHeight = splitBounds.bottom - splitBounds.top;
      }
      if (pane == 0) {
        primaryView = frameView_;
        for (int i = 0; i < 3; ++i) {
          primaryEye[i] = frameEye_[i];
          primaryForward[i] = frameForward_[i];
          primaryUp[i] = frameUp_[i];
          primaryRight[i] = frameRight_[i];
        }
      }
    }
    endGpuFrameTiming();
    // The camera the rest of the program reads after a frame is pane 0's: the
    // single-pane camera, not whichever pane was drawn last.
    frameView_ = primaryView;
    for (int i = 0; i < 3; ++i) {
      frameEye_[i] = primaryEye[i];
      frameForward_[i] = primaryForward[i];
      frameUp_[i] = primaryUp[i];
      frameRight_[i] = primaryRight[i];
    }
  }
  frameTimingStats_.drawD3dMs = (std::max)(0.0, frameTimingStats_.drawTotalMs
    - frameTimingStats_.drawD2dMs - frameTimingStats_.drawCaptureMs - frameTimingStats_.drawPresentMs);
  return drawn;
}

// Pane 0's camera is the orbit/observer state every existing caller drives.
// Copying it once per frame keeps one source of truth: pane 1 is written only by
// setPaneCameraOrbit, so camera input cannot reach it by accident.
void Renderer::syncPrimaryPaneCamera() {
  PaneCameraState& camera = paneCameras_[0];
  camera = PaneCameraState{};
  camera.demoView = observerDemoView_;
  camera.demoEye[0] = observerDemoEyeX_;
  camera.demoEye[1] = observerDemoEyeY_;
  camera.demoEye[2] = observerDemoEyeZ_;
  camera.demoPitchDeg = observerDemoPitchDeg_;
  camera.demoYawDeg = observerDemoYawDeg_;
  camera.focusValid = observerFocusValid_;
  camera.focus[0] = observerFocusX_;
  camera.focus[1] = observerFocusY_;
  camera.focus[2] = observerFocusZ_;
  camera.orbitYaw = cameraYaw_;
  camera.orbitPitch = cameraPitch_;
  camera.orbitDistance = cameraDistance_;
}

void Renderer::setPaneLayout(PaneLayout layout) {
  // A single-pane frame is unaffected: drawPaneInternal only consults the layout
  // when it composes more than one pane, so this cannot move the frame a
  // non-split run draws.
  paneLayout_ = layout;
}

void Renderer::setPaneCameraOrbit(std::uint32_t pane, float yaw, float pitch, float distance) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;  // pane 0 belongs to the orbit camera
  PaneCameraState& camera = paneCameras_[pane];
  camera = PaneCameraState{};
  camera.orbitYaw = yaw;
  camera.orbitPitch = pitch;
  camera.orbitDistance = distance;
}

void Renderer::setPaneCameraFocusWorld(std::uint32_t pane, float x, float y, float z) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;  // pane 0 belongs to the orbit camera
  if (!worldBoundsValid_ || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)
      || !std::isfinite(worldCenterX_) || !std::isfinite(worldCenterY_)
      || !std::isfinite(worldMinZ_) || !std::isfinite(worldSpanZ_)
      || !std::isfinite(worldHorizontalScale_) || worldSpanZ_ <= 0.0f
      || worldHorizontalScale_ <= 0.0f) return;
  // The same three lines as setObserverFocusWorld, deliberately copied instead of
  // factored out of it: the pane-0 conversion every existing capture depends on
  // must not move while a second pane is added.
  const float normalizedX = (x - worldCenterX_) * worldHorizontalScale_;
  const float normalizedY = (y - worldCenterY_) * worldHorizontalScale_;
  const float normalizedZ = (z - worldMinZ_) * worldHorizontalScale_ + 0.1f;
  if (!std::isfinite(normalizedX) || !std::isfinite(normalizedY) || !std::isfinite(normalizedZ)) return;
  PaneCameraState& camera = paneCameras_[pane];
  camera.focus[0] = std::clamp(normalizedX, -1.0e6f, 1.0e6f);
  camera.focus[1] = std::clamp(normalizedY, -1.0e6f, 1.0e6f);
  camera.focus[2] = std::clamp(normalizedZ, -1.0e6f, 1.0e6f);
  camera.focusValid = true;
  // Third person is the orbit around this focus, never a stale demo eye: a pane
  // that kept its eye would ignore the focus it was just handed.
  camera.demoView = false;
}

void Renderer::setPaneCameraDemoViewWorld(std::uint32_t pane, float x, float y, float z,
    float pitchDegrees, float yawDegrees) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;
  if (!std::isfinite(pitchDegrees) || !std::isfinite(yawDegrees)) return;
  if (!worldBoundsValid_ || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)
      || !std::isfinite(worldCenterX_) || !std::isfinite(worldCenterY_)
      || !std::isfinite(worldMinZ_) || !std::isfinite(worldSpanZ_)
      || !std::isfinite(worldHorizontalScale_) || worldSpanZ_ <= 0.0f
      || worldHorizontalScale_ <= 0.0f) return;
  const float normalizedX = (x - worldCenterX_) * worldHorizontalScale_;
  const float normalizedY = (y - worldCenterY_) * worldHorizontalScale_;
  const float normalizedZ = (z - worldMinZ_) * worldHorizontalScale_ + 0.1f;
  if (!std::isfinite(normalizedX) || !std::isfinite(normalizedY) || !std::isfinite(normalizedZ)) return;
  PaneCameraState& camera = paneCameras_[pane];
  camera.demoView = true;
  camera.demoEye[0] = std::clamp(normalizedX, -1.0e6f, 1.0e6f);
  camera.demoEye[1] = std::clamp(normalizedY, -1.0e6f, 1.0e6f);
  camera.demoEye[2] = std::clamp(normalizedZ, -1.0e6f, 1.0e6f);
  camera.demoPitchDeg = pitchDegrees;
  camera.demoYawDeg = yawDegrees;
  // Mirrors setObserverDemoViewWorld: the eye is also the focus, so leaving first
  // person for third has a target rather than jumping back to the origin.
  camera.focusValid = true;
  camera.focus[0] = camera.demoEye[0];
  camera.focus[1] = camera.demoEye[1];
  camera.focus[2] = camera.demoEye[2];
}

void Renderer::clearPaneCameraDemoView(std::uint32_t pane) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;
  paneCameras_[pane].demoView = false;
}

void Renderer::orbitPaneCamera(std::uint32_t pane, float deltaX, float deltaY) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;
  if (!std::isfinite(deltaX) || !std::isfinite(deltaY)) return;
  PaneCameraState& camera = paneCameras_[pane];
  constexpr float kPi = 3.14159265358979323846f;
  const float yaw = std::remainder(camera.orbitYaw + deltaX * 0.008f, kPi * 2.0f);
  const float pitch = camera.orbitPitch + deltaY * 0.008f;
  if (std::isfinite(yaw)) camera.orbitYaw = yaw;
  if (std::isfinite(pitch)) camera.orbitPitch = std::clamp(pitch, 0.25f, 1.45f);
  // Right-dragging is the user taking the camera: it leaves the demo eye, for the
  // same reason orbitCamera clears pane 0's.
  camera.demoView = false;
}

void Renderer::zoomPaneCamera(std::uint32_t pane, float delta) {
  if (pane == 0u || pane >= kPaneMaxPanes) return;
  if (!std::isfinite(delta)) return;
  PaneCameraState& camera = paneCameras_[pane];
  const float distance = camera.orbitDistance * std::exp(-delta * 0.08f);
  if (std::isfinite(distance)) camera.orbitDistance = std::clamp(distance, 0.8f, 12.0f);
}

bool Renderer::drawPaneInternal(float clearRed, float clearGreen, float clearBlue,
                                std::uint32_t paneIndex, std::uint32_t paneCount,
                                const RECT* sceneViewport) {
  if (!context_ || !target_ || !swapChain_) return false;
  // The back-buffer rectangle this pane owns: the whole surface in a single-pane
  // frame, half of it in a split (the remainder goes to the right pane, so an odd
  // width loses no column).
  std::uint32_t paneX = 0;
  std::uint32_t paneY = 0;
  std::uint32_t paneWidth = width_;
  std::uint32_t paneHeight = height_;
  if (sceneViewport && sceneViewport->left >= 0 && sceneViewport->top >= 0
      && sceneViewport->left < sceneViewport->right && sceneViewport->top < sceneViewport->bottom
      && static_cast<std::uint32_t>(sceneViewport->right) <= width_
      && static_cast<std::uint32_t>(sceneViewport->bottom) <= height_) {
    paneX = static_cast<std::uint32_t>(sceneViewport->left);
    paneY = static_cast<std::uint32_t>(sceneViewport->top);
    paneWidth = static_cast<std::uint32_t>(sceneViewport->right - sceneViewport->left);
    paneHeight = static_cast<std::uint32_t>(sceneViewport->bottom - sceneViewport->top);
  } else if (paneCount > 1u && paneLayout_ == PaneLayout::Pip) {
    // N16: picture in picture. Pane 0 keeps the whole surface; every later pane
    // is an inset over it -- here the bottom-right corner, three tenths of the
    // client in each direction, one part in sixteen of the client away from the
    // two edges it touches. The rects are clamped rather than trusted: a 4x4
    // surface must still produce at least one pixel per pane instead of a
    // viewport D3D would reject.
    if (paneIndex != 0u) {
      const std::uint32_t insetWidth = std::max<std::uint32_t>(1u, width_ * 3u / 10u);
      const std::uint32_t insetHeight = std::max<std::uint32_t>(1u, height_ * 3u / 10u);
      const std::uint32_t marginX = std::min<std::uint32_t>(width_ / 16u, width_ - 1u);
      const std::uint32_t marginY = std::min<std::uint32_t>(height_ / 16u, height_ - 1u);
      paneWidth = std::min(insetWidth, width_);
      paneHeight = std::min(insetHeight, height_);
      paneX = width_ - paneWidth - marginX;
      paneY = height_ - paneHeight - marginY;
    }
  } else if (paneCount > 1u) {
    const std::uint32_t leftWidth = width_ / 2u;
    paneWidth = paneIndex == 0u ? leftWidth : width_ - leftWidth;
    paneX = paneIndex == 0u ? 0u : leftWidth;
  }
  const float colour[4] = { clearRed, clearGreen, clearBlue, 1.0f };
  context_->OMSetRenderTargets(1, target_.GetAddressOf(), depthStencilView_.Get());
  // One surface serves both panes through disjoint viewports, so the frame is
  // cleared once, by the pane that starts it. Clearing per pane would erase the
  // half that was already drawn.
  if (paneIndex == 0u) {
    context_->ClearRenderTargetView(target_.Get(), colour);
    if (depthStencilView_) {
      context_->ClearDepthStencilView(depthStencilView_.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
      ++paneDepthClears_;
    }
  } else if (depthStencilView_) {
    // The colour clear above stays pane 0's job -- clearing it again would erase
    // the half that is already drawn. Depth is the opposite: the two panes are
    // disjoint viewports of one surface, so a depth value written by pane 0 says
    // nothing about what pane 1 should occlude. Adding this clear did not change
    // the captured split frame with a weapon (the ViewModel pass clears the same
    // surface first), so it is a correctness fix rather than a visual one: the
    // split frame that draws no weapon used to depth-test pane 1 against pane 0's
    // map. A full-surface clear is safe here because pane 0 has finished drawing
    // and nothing after the panes tests depth against it.
    context_->ClearDepthStencilView(depthStencilView_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    ++paneDepthClears_;
  }
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  // R1: the cleared baseline. Every plane below is measured against it -- if
  // anything but 1.0 shows up here, the dump itself is the suspect.
  noteDepthState("frame-start:write-all");
  capturePassDepth("00-cleared");
  context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                          : worldNoCullRasterizerState_.Get());
  D3D11_VIEWPORT viewport{};
  viewport.TopLeftX = static_cast<float>(paneX);
  viewport.TopLeftY = static_cast<float>(paneY);
  viewport.Width = static_cast<float>(paneWidth);
  viewport.Height = static_cast<float>(paneHeight);
  viewport.MinDepth = 0.0f;
  // Reserve depth precision for the 3D sky while guaranteeing it sits behind
  // every foreground fragment. The cube and sky props share the sky viewport.
  const bool reserveSkyDepth = worldSky3d_.enabled && worldSky3d_.present && worldDebugView_ == 0;
  constexpr float kSkyDepthStart = 0.875f;
  viewport.MaxDepth = reserveSkyDepth ? kSkyDepthStart : 1.0f;
  D3D11_VIEWPORT skyViewport = viewport;
  skyViewport.MinDepth = reserveSkyDepth ? kSkyDepthStart : 0.0f;
  skyViewport.MaxDepth = 1.0f;
  context_->RSSetViewports(1, &viewport);
  // The world shader interprets b1 as a material proxy. The viewmodel uses
  // that slot for lighting and can leave it bound from the previous pane.
  ID3D11Buffer* noMaterialProxy = nullptr;
  context_->PSSetConstantBuffers(1, 1, &noMaterialProxy);
  // U4 step 1: record the bindings this draw just made against the
  // single-surface pane contract (pane_boundary.h). Taken here, at the point the
  // bindings are made, so the reading cannot describe a different frame; the
  // camera and HUD fields are filled where those decisions are made below.
  if (paneIndex == 0u) {
    RECT paneClientRect{};
    if (window_) GetClientRect(window_, &paneClientRect);
    paneBoundary_ = PaneBoundaryReadings{};
    paneBoundary_.drawOrdinal = ++paneDrawOrdinal_;
    paneBoundary_.renderTargets = target_ ? 1u : 0u;
    paneBoundary_.depthViews = depthStencilView_ ? 1u : 0u;
    paneBoundary_.viewports = paneCount;
    paneBoundary_.viewportWidth = paneWidth;
    paneBoundary_.viewportHeight = paneHeight;
    paneBoundary_.paneCount = paneCount;
    paneBoundary_.layout = paneLayout_;
    paneBoundary_.clientWidth = window_
      ? static_cast<std::uint32_t>(paneClientRect.right - paneClientRect.left) : 0u;
    paneBoundary_.clientHeight = window_
      ? static_cast<std::uint32_t>(paneClientRect.bottom - paneClientRect.top) : 0u;
  }
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  // Per-frame counters are reset by the pane that starts the frame; later panes
  // keep counting into the same frame totals, which is what makes the budget
  // trace's pass count a frame number rather than a pane number.
  if (paneIndex == 0u) {
    framePassOrdinal_ = 0;
    viewModelWorldPassOrdinal_ = 0;
  }
  // T51: the HUD readings are per-frame, reset here for the reason the ordinal
  // above is: a drawHudPass that did not run this frame must read as "nothing was
  // drawn", not as "the last frame that drew something". Without this, turning the
  // HUD off would leave drawn=<the previous count> on the trace and a gate would
  // read a HUD that no longer exists. U4 step 2b: once per frame, at pane 0, for
  // the same reason -- a split frame's HUD reading describes the frame, not pane 1.
  if (paneIndex == 0u) {
    hudDrawnRects_ = 0;
    hudDrawnPrimitives_ = 0;
    hudTextQuads_ = 0;
    hudGlyphCount_ = 0;
    hudUnmappedGlyphs_ = 0;
    hudImageQuads_ = 0;
    hudUiTextQuads_ = 0;
    hudUiGlyphs_ = 0;
    hudUiMissing_ = 0;
    hudUiFromFallback_ = 0;
    hudUiBitmapFallbacks_ = 0;
    hudUiRelayouts_ = 0;
    hudPassOrdinal_ = 0;
    hudScissorApplied_ = false;
    hudLastRegion_ = HudPixelRectLast{};
    // Both readings below are written by the draw calls themselves and read back
    // by worldMaterialSampleState(). They are reset here, once per frame, so that
    // "the sky drew" and "the world drew indexed" are statements about this frame
    // and cannot survive on a frame where the corresponding call did not run.
    worldSkyDrewThisFrame_ = false;
    worldSkyFarPlane_ = false;
    worldSkyDedicatedShader_ = false;
    // T105: the sky-3d draw count is per frame too, for the same reason.
    worldSky3dDrewThisFrame_ = false;
    worldSky3dDrawnTriangles_ = 0;
    worldVisDrewIndexed_ = false;
    // N05 step 3: the clip capture describes one draw, so it is cleared once per
    // frame for the same reason the two readings above are: a frame where the
    // capture did not run must read as "not attempted", never as the previous
    // frame's vertices.
    worldClipCaptureValid_ = false;
    worldClipCaptureAttempted_ = false;
  }
  // Defaults for the case where worldConstants_ is missing: a Z-up camera
  // looking down +X, so the ViewModel pass always has a camera to place against.
  frameView_ = {};
  frameView_.m[0][0] = 1.0f; frameView_.m[1][1] = 1.0f; frameView_.m[2][2] = 1.0f; frameView_.m[3][3] = 1.0f;
  frameEye_[0] = 0.0f; frameEye_[1] = 0.0f; frameEye_[2] = 0.0f;
  frameForward_[0] = 1.0f; frameForward_[1] = 0.0f; frameForward_[2] = 0.0f;
  frameUp_[0] = 0.0f; frameUp_[1] = 0.0f; frameUp_[2] = 1.0f;
  frameRight_[0] = 0.0f; frameRight_[1] = 1.0f; frameRight_[2] = 0.0f;
  // T11 diagnostic: the frame's world constants live outside the
  // `worldConstants_` block so the world draw (which is outside it) can
  // re-upload a debug variant and put the frame's own values back afterwards.
  // The struct is spelled once, here, so the upload sites cannot drift apart.
  struct WorldConstantsData {
    DirectX::XMFLOAT4X4 mvp;
    DirectX::XMFLOAT4 lightDirectionAndMode;
    DirectX::XMFLOAT4 cameraPositionAndSpecular;
    DirectX::XMFLOAT4 materialFeatures;
    DirectX::XMFLOAT4 lightmapFeatures;
    DirectX::XMFLOAT4 envFeatures;
    // T101: environment fog. fogParams = (start, end, maxDensity, enabled) in
    // MAP units; fogScale converts a box-space delta to map-space so the shader
    // measures distance in the units the map authored. See WorldFogState.
    DirectX::XMFLOAT4 fogParams;
    DirectX::XMFLOAT4 fogColor;
    DirectX::XMFLOAT4 fogScale;
    // N21: the map's lights, appended AFTER every field above so the offsets
    // the existing shader arithmetic uses do not move. `sunDirectionAndMode.w`
    // is the switch: at 0 the pixel shader never reads past this vector, and
    // everything below is uploaded as zeros, so a run without --world-lights
    // cannot differ by an uninitialised term.
    DirectX::XMFLOAT4 sunDirectionAndMode;      // xyz surface->light, w enabled
    DirectX::XMFLOAT4 sunColorAndIntensity;     // rgb, w brightness/1000
    DirectX::XMFLOAT4 ambientColorAndIntensity; // rgb, w brightness/1000
    DirectX::XMFLOAT4 lightCountAndParams;      // x = lights uploaded this pane
    // 16 is the per-pane cap the renderer applies (see the fill below): a TF2
    // map declares ~200 lights and a fragment shader loop is the wrong place to
    // find out which of them matter, so the nearest sixteen are chosen on the
    // CPU and the shader loop has a fixed trip count it can unroll.
    DirectX::XMFLOAT4 lightPositionRadius[16];    // xyz box position, w radius
    DirectX::XMFLOAT4 lightColorIntensity[16];    // rgb colour*intensity, w cosOuter
    DirectX::XMFLOAT4 lightDirectionAndCone[16];  // xyz spot axis, w cosInner
    DirectX::XMFLOAT4 lightConeParams[16];        // x exponent, y isSpot
    // task-37/LT-2: the BSP arm's Top-4 block, appended AFTER N21's so every
    // offset above is unmoved and an OFF run uploads 21 zero float4s that the
    // shader's own switch (bspWorldLightParams.y) never reads. The layout is
    // one parameters vector then five float4s a light:
    //   posType     xyz box position, w emittype (0 surface, 1 point,
    //               2 spotlight, 3 skylight, 4 quakelight)
    //   dirRadius   xyz unit direction, w radius cutoff in MAP units (0 = none)
    //   colorStop   rgb Source intensity, w stopdot  (spotlight inner cosine)
    //   attnStop2   xyz constant/linear/quadratic, w stopdot2 (outer cosine)
    //   cone        x exponent, yzw reserved (zero)
    // Distances and attenuation are authored per MAP unit; the shader converts
    // its box-space distance with bspWorldLightParams.z (box -> map) before
    // applying them, so the record's numbers are used unscaled.
    DirectX::XMFLOAT4 bspWorldLightParams;             // x count, y arm, z box->map
    DirectX::XMFLOAT4 bspWorldLightPosType[4];
    DirectX::XMFLOAT4 bspWorldLightDirRadius[4];
    DirectX::XMFLOAT4 bspWorldLightColorStop[4];
    DirectX::XMFLOAT4 bspWorldLightAttnStop2[4];
    DirectX::XMFLOAT4 bspWorldLightCone[4];
  };
  // T101: the constant buffer's ByteWidth (native_renderer.cpp) must equal this
  // size exactly -- UpdateSubresource copies ByteWidth bytes and says nothing
  // about the rest. It was 160 against this 144-byte struct, so every frame read
  // 16 bytes past the end. The comment that asked for the two to match was
  // already beside that number and did not hold; this assertion does.
  // 192 before N21; the N21 light block adds four float4 headers (64) and four
  // 16-float4 arrays (1024), so 1280 = 192 + 64 + 1024. task-37/LT-2 appends one
  // float4 header and five 4-float4 arrays (336), so 1616 = 1280 + 336. Keep the
  // ByteWidth in native_renderer.cpp held to this number by the assertion, not
  // by a copied literal.
  static_assert(sizeof(WorldConstantsData) == 1616,
    "WorldConstantsData must be exactly the world constant buffer's ByteWidth");
  struct ModelMaterialProxyConstantsData {
    DirectX::XMFLOAT4 texture2Scroll;
    DirectX::XMFLOAT4 color;
    DirectX::XMFLOAT4 flags;
  };
  static_assert(sizeof(ModelMaterialProxyConstantsData) == 48,
    "ModelMaterialProxy constants must match their D3D11 buffer");
  WorldConstantsData frameConstants{};
  bool frameConstantsValid = false;
  WorldConstantsData sky3dConstants{};
  bool sky3dConstantsValid = false;
  // W-1 perf (A/B): the sky's DRAW is deferred to the end of the opaque world
  // pass. The constants upload below stays where it was; only the draw moves.
  // Same 12 triangles, same rasterizer and depth states -- the difference is
  // that the depth buffer is now full of world pixels, so the part of the
  // screen the world covers rejects the sky in the depth test instead of the
  // sky shading that area and the world overdrawing it.
  //
  // Moving the draw alone was not enough: with the world's pixel shader bound
  // the sky still shaded every frame pixel, because that shader contains
  // `discard` and a shader that can discard forfeits early depth rejection
  // (measured in the A/B: 38.8 fps sky first vs 37.3 fps sky last). The draw
  // therefore binds skyPixelShader_, the same branch with no discard and no
  // depth output, which is the state early-z needs. That is also why this is a
  // separate shader rather than a mode switch in the world one.
  bool skyDrawPending = false;
  auto drawWorldSkyBox = [this, &viewport, &skyViewport]() {
    context_->RSSetViewports(1, &skyViewport);
    const UINT skyStride = sizeof(WorldVertex), skyOffset = 0;
    auto* skyBuffer = worldSkyVertexBuffer_.Get();
    auto* skyCube = worldSkyView_.Get();
    auto* skyConstantsBuffer = worldSkyConstants_.Get();
    context_->RSSetState(worldSkyRasterizerState_.Get());
    context_->OMSetDepthStencilState(worldSkyDepthStencilState_.Get(), 0);
    noteDepthState("sky:write-off");
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &skyBuffer, &skyStride, &skyOffset);
    context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &skyConstantsBuffer);
    // W-1 perf: the discard-free shader, not the world one -- see the note on
    // skyDrawPending above. The vertex shader and input layout stay the world's,
    // because the box is built from the same vertex format.
    context_->PSSetShader(skyPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &skyConstantsBuffer);
    context_->PSSetShaderResources(5, 1, &skyCube);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->Draw(worldSkyVertexCount_, 0);
    context_->RSSetViewports(1, &viewport);
    worldSkyDrewThisFrame_ = true;
    // W-1 perf: two facts a gate can assert from the trace, recorded by the
    // draw itself -- the box is pinned to the far plane (clip.z == clip.w) and
    // the discard-free sky shader is the one bound. If either is lost the pass
    // is back to a small box shaded by the world shader, which the picture can
    // hide (it is depth-rejected either way) but the trace cannot.
    worldSkyFarPlane_ = true;
    worldSkyDedicatedShader_ = true;
    capturePassDepth("10-sky");
    // The next world draw must not inherit the sky's cube or its cull state.
    // T10: "the world's cull state" is the one the caller configured -- the
    // no-cull diagnostic must survive the sky's restore, or the capture's
    // world triangles would rasterise culled while the reading says they did
    // not.
    context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                            : worldNoCullRasterizerState_.Get());
    context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    noteDepthState("world:write-all");
    // The world's own slot 5 is its reflection cubemap, and its vertex and
    // constant-buffer bindings are the ones the batch loop expects to still be
    // in place: the sky borrowed all three, so all three go straight back.
    ID3D11ShaderResourceView* cubeView = worldCubemapView_.Get();
    context_->PSSetShaderResources(5, 1, &cubeView);
    auto* worldBuffer = worldVertexBuffer_.Get();
    auto* worldConstantsBuffer = worldConstants_.Get();
    const UINT worldStride = sizeof(WorldVertex), worldOffset = 0;
    context_->IASetVertexBuffers(0, 1, &worldBuffer, &worldStride, &worldOffset);
    context_->VSSetConstantBuffers(0, 1, &worldConstantsBuffer);
    context_->PSSetConstantBuffers(0, 1, &worldConstantsBuffer);
    // The sky borrowed the pixel shader too: every later world draw in this
    // frame expects the map shader bound, so it goes back here and not at the
    // next bind site.
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
  };
  // ---- T105: the map's 3D skybox -----------------------------------------
  // Drawn straight after the box, in the same deferred flush: the sky is behind
  // everything, so it has to be in the colour buffer before the blended world
  // geometry is composited over it -- a sky drawn after the alpha batches would
  // paint over glass the world had already blended.
  bool sky3dDrawPending = false;
  auto drawWorldSkyGeometry3d = [this, &viewport, &skyViewport]() {
    int drawnTriangles = 0;
    if (worldSky3dVertexBuffer_ && worldSky3dIndexBuffer_ && worldSky3dConstants_
        && worldSky3dVertexCount_ > 0 && !worldSky3dBatches_.empty()
        && worldVertexShader_ && worldPixelShader_ && worldInputLayout_
        && worldSkyRasterizerState_ && worldSkyDepthStencilState_) {
      const UINT skyStride = sizeof(WorldVertex), skyOffset = 0;
      auto* skyBuffer = worldSky3dVertexBuffer_.Get();
      auto* skyIndexBuffer = worldSky3dIndexBuffer_.Get();
      auto* skyConstantsBuffer = worldSky3dConstants_.Get();
      // Sky brushes and props share the reserved depth band at the far plane.
      context_->RSSetViewports(1, &skyViewport);
      context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                              : worldNoCullRasterizerState_.Get());
      context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
      noteDepthState("sky3d:write-all");
      context_->IASetInputLayout(worldInputLayout_.Get());
      context_->IASetVertexBuffers(0, 1, &skyBuffer, &skyStride, &skyOffset);
      context_->IASetIndexBuffer(skyIndexBuffer, DXGI_FORMAT_R32_UINT, 0);
      context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
      context_->VSSetConstantBuffers(0, 1, &skyConstantsBuffer);
      // The world's pixel shader, not the box's: these are the map's own brushes
      // and need the map's atlas, feature mask and uv handling. That shader can
      // discard, so this pass gives up early-z -- it is rejected by the depth the
      // world just wrote, which is the whole point of drawing it last.
      context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
      context_->PSSetConstantBuffers(0, 1, &skyConstantsBuffer);
      context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
      context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
      // One draw per sub-batch, each with the atlas and feature views that batch
      // was built with -- the world loop does the same and for the same reason:
      // one draw binds one atlas, so a sky spanning batches would otherwise be
      // sampled with the first batch's tile rectangles.
      for (const auto& range : worldSky3dBatches_) {
        if (range.indexCount == 0) continue;
        if (range.subBatch < 0
            || static_cast<std::size_t>(range.subBatch) >= worldDrawBatches_.size()) continue;
        const auto& batch = worldDrawBatches_[static_cast<std::size_t>(range.subBatch)];
        ID3D11ShaderResourceView* albedoView = batch.albedoView;
        ID3D11ShaderResourceView* blendView = batch.blendView;
        ID3D11ShaderResourceView* blendModulateView = batch.modulateView;
        ID3D11ShaderResourceView* bumpAtlasView = batch.bumpView;
        ID3D11ShaderResourceView* bump2AtlasView = batch.bump2View;
        ID3D11ShaderResourceView* detailView = batch.detailView;
        bindSlot0(albedoView, "world-sky3d");
        context_->PSSetShaderResources(6, 1, &blendView);
        context_->PSSetShaderResources(7, 1, &blendModulateView);
        context_->PSSetShaderResources(8, 1, &bumpAtlasView);
        context_->PSSetShaderResources(9, 1, &bump2AtlasView);
        context_->PSSetShaderResources(10, 1, &detailView);
        context_->DrawIndexed(range.indexCount, range.firstIndex, 0);
        drawnTriangles += static_cast<int>(range.indexCount / 3u);
      }
      context_->RSSetViewports(1, &viewport);
      capturePassDepth("11-sky3d");
    }
    // Written by the draw, like worldSkyDrewThisFrame_: a frame the pass skipped
    // reads as 0 rather than as the previous frame's count.
    worldSky3dDrewThisFrame_ = drawnTriangles > 0;
    worldSky3dDrawnTriangles_ = drawnTriangles;
    // The next draw must not inherit the sky's index buffer or its states. Same
    // restore as the box's, because this pass borrowed the same slots.
    ID3D11Buffer* noIndex = nullptr;
    context_->IASetIndexBuffer(noIndex, DXGI_FORMAT_R32_UINT, 0);
    context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                            : worldNoCullRasterizerState_.Get());
    context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    noteDepthState("world:write-all");
    ID3D11ShaderResourceView* cubeView = worldCubemapView_.Get();
    context_->PSSetShaderResources(5, 1, &cubeView);
    auto* worldBuffer = worldVertexBuffer_.Get();
    auto* worldConstantsBuffer = worldConstants_.Get();
    const UINT worldStride = sizeof(WorldVertex), worldOffset = 0;
    context_->IASetVertexBuffers(0, 1, &worldBuffer, &worldStride, &worldOffset);
    context_->VSSetConstantBuffers(0, 1, &worldConstantsBuffer);
    context_->PSSetConstantBuffers(0, 1, &worldConstantsBuffer);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
  };
  // The two sky passes are flushed together, in that order, wherever the frame
  // used to flush the box alone. One helper keeps the ordering claim in one
  // place: the box first, the geometry straight after it. Returns true when the
  // 3D skybox pass ran and unbound the active index buffer.
  auto flushSkyPasses = [&]() -> bool {
    bool ranSky3d = false;
    if (skyDrawPending) {
      drawWorldSkyBox();
      skyDrawPending = false;
    }
    if (sky3dDrawPending) {
      drawWorldSkyGeometry3d();
      sky3dDrawPending = false;
      ranSky3d = true;
    }
    return ranSky3d;
  };
  if (worldConstants_) {
    using namespace DirectX;
    // U4 step 2b: this pane's camera, not the frame's. Pane 0's state was copied
    // from the orbit/observer members at frame start; pane 1's is whatever
    // setPaneCameraOrbit wrote, and camera input never touches it.
    const PaneCameraState& paneCamera = paneCameras_[paneIndex];
    XMVECTOR target = XMVectorSet(
      paneCamera.focusValid ? paneCamera.focus[0] : 0.0f,
      paneCamera.focusValid ? paneCamera.focus[1] : 0.0f,
      paneCamera.focusValid ? paneCamera.focus[2] : 0.5f, 1.0f);
    XMVECTOR eye;
    XMVECTOR up = XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
    if (paneCamera.demoView) {
      float forward[3] = {};
      demoViewForward(paneCamera.demoPitchDeg, paneCamera.demoYawDeg, forward);
      eye = XMVectorSet(paneCamera.demoEye[0], paneCamera.demoEye[1], paneCamera.demoEye[2], 1.0f);
      // The debug eye is stored in the same normalized unit box as the world
      // vertex buffer. Its angles are authored in map units, so the direction
      // must pass through the same map-to-buffer scale as the eye; adding a
      // raw one-unit map vector here makes the camera look almost parallel to
      // the map and turns otherwise ordinary faces into giant screen shards.
      const float normalizedForwardX = forward[0] * worldHorizontalScale_;
      const float normalizedForwardY = forward[1] * worldHorizontalScale_;
      const float normalizedForwardZ = forward[2] * worldHorizontalScale_;
      target = XMVectorSet(paneCamera.demoEye[0] + normalizedForwardX,
        paneCamera.demoEye[1] + normalizedForwardY,
        paneCamera.demoEye[2] + normalizedForwardZ, 1.0f);
      // Continuous Source Engine AngleVectors up vector: avoids the 71.8-deg pitch
      // singularity snap when looking straight down (e.g. Soldier rocket jumps) in 1P/3P.
      constexpr float kDegToRad = 0.01745329251994329577f;
      const float pRad = paneCamera.demoPitchDeg * kDegToRad;
      const float yRad = paneCamera.demoYawDeg * kDegToRad;
      const float sinP = std::sin(pRad);
      const float cosP = std::cos(pRad);
      up = XMVectorSet(sinP * std::cos(yRad), sinP * std::sin(yRad), cosP, 0.0f);
    } else {
      const float horizontal = std::cos(paneCamera.orbitPitch) * paneCamera.orbitDistance;
      eye = XMVectorSet(
        XMVectorGetX(target) + std::cos(paneCamera.orbitYaw) * horizontal,
        XMVectorGetY(target) + std::sin(paneCamera.orbitYaw) * horizontal,
        XMVectorGetZ(target) + std::sin(paneCamera.orbitPitch) * paneCamera.orbitDistance, 1.0f);
    }
    // U4 step 1/2b: name the camera the view matrix below is built from. This is
    // THIS pane's camera, not the one a caller requested; a pane reading
    // "demo-view" here while its own request said otherwise is the defect the
    // pane trace exists to surface.
    const PaneCameraSource paneCameraSource = paneCamera.demoView
      ? PaneCameraSource::DemoView : PaneCameraSource::Orbit;
    const XMMATRIX view = XMMatrixLookAtLH(eye, target, up);
    // Publish the frame camera for the ViewModel pass. The pass places the
    // weapon in this camera's space and reuses this view matrix, so the two
    // passes cannot drift apart.
    XMStoreFloat4x4(&frameView_, view);
    // U4 step 2b: record THIS pane in the pane-aware readings. The fingerprint is
    // the camera input set the view above was built from and the view hash is the
    // matrix that was actually stored, so the predicate can tell "two panes
    // reported one matrix" from "two panes asked for one camera". The slot is the
    // state array index: two panes quoting one slot is the shared-camera defect,
    // whatever their matrices say.
    paneBoundary_.panes[paneIndex].x = paneX;
    paneBoundary_.panes[paneIndex].y = paneY;
    paneBoundary_.panes[paneIndex].width = paneWidth;
    paneBoundary_.panes[paneIndex].height = paneHeight;
    paneBoundary_.panes[paneIndex].camera = paneCameraSource;
    paneBoundary_.panes[paneIndex].viewHash = paneHashFloats(&frameView_.m[0][0], 16u);
    paneBoundary_.panes[paneIndex].cameraFingerprint = paneCameraFingerprint(paneCamera);
    paneBoundary_.panes[paneIndex].cameraSlot = paneIndex;
    if (paneIndex == 0u) paneBoundary_.camera = paneCameraSource;
    const XMVECTOR forwardVector = XMVector3Normalize(XMVectorSubtract(target, eye));
    // Left-handed basis: right = up x forward.
    const XMVECTOR rightVector = XMVector3Normalize(XMVector3Cross(up, forwardVector));
    frameEye_[0] = XMVectorGetX(eye); frameEye_[1] = XMVectorGetY(eye); frameEye_[2] = XMVectorGetZ(eye);
    frameForward_[0] = XMVectorGetX(forwardVector); frameForward_[1] = XMVectorGetY(forwardVector); frameForward_[2] = XMVectorGetZ(forwardVector);
    frameUp_[0] = XMVectorGetX(up); frameUp_[1] = XMVectorGetY(up); frameUp_[2] = XMVectorGetZ(up);
    frameRight_[0] = XMVectorGetX(rightVector); frameRight_[1] = XMVectorGetY(rightVector); frameRight_[2] = XMVectorGetZ(rightVector);
    // U4 step 2b: the pane's aspect, not the window's -- a half-width viewport
    // projected with the window's aspect would stretch every pane of a split.
    const float aspect = paneHeight == 0u ? 1.0f
      : static_cast<float>(paneWidth) / static_cast<float>(paneHeight);
    // T29: THE WORLD IS NOT IN METRES. uploadWorldGeometry scales the map into
    // a normalized box at worldHorizontalScale_ map units per box unit, so a
    // near plane written in box units is a clip distance in MAP units:
    // 0.05 box units is 0.05 / worldHorizontalScale_ = 611 map units on the
    // reference map. The room the reference camera stands in is ~183 map units
    // away (a CPU ray cast from the demo eye hits a front face at a median of
    // 183 units), so the world pass was clipping out the entire space around
    // the camera and drawing only what lay beyond it -- the frame was a
    // dollhouse of distant walls rather than a first-person scene.
    //
    // The near plane is now stated in map units and converted through the same
    // transform the vertices went through, with the old box-unit value kept as
    // the fallback for a tree that has no valid transform yet. 4 map units is
    // the usual Source first-person near distance and is far enough in front of
    // the viewpoint that the camera's own geometry is inside the frame. The far
    // plane is box units too, but it is 100 box units, which is ~55 map spans
    // and also contains the sky box (halfExtent 40 box units), so it stays.
    const float kWorldNearMapUnits = 7.0f;
    const float worldNearPlane = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
      ? std::max(worldHorizontalScale_ * kWorldNearMapUnits, 1.0e-6f) : 0.05f;
    const float worldFarPlane = 100.0f;
    worldNearPlaneNormalized_ = worldNearPlane;
    worldFarPlaneNormalized_ = worldFarPlane;
    constexpr float kSniperZoomFov = 20.0f;
    const bool scopedPane = sniperZoomed_ && paneIndex == 0u;
    const float worldHorizontalFov = scopedPane ? kSniperZoomFov : settings_.worldFov;
    const float worldVerticalFov = sourceHorizontalFovToVertical(worldHorizontalFov);
    // N17 item 5: state the projection this frame actually used. 5a599d1e fixed
    // the world FOV conversion; this line is what makes the fix readable in a
    // capture log (horizontal 90 -> vertical 73.7398 through the 4:3 Source
    // reference) instead of something a reader has to verify in the source.
    if (!capturePath_.empty()) {
      // C2: name the origin as well as the value -- "horizontal 90" from a gate's
      // settings file and the same 90 from --world-fov are different claims about
      // what was asked for.
      std::printf("capture: fov source=%s horizontal=%.4f vertical=%.4f"
        " rule=sourceHorizontalFovToVertical aspect=%.6f near=%.4f far=%.4f\n",
        scopedPane ? "demo.sniperZoom" : (worldFovFromCli_ ? "cli.worldFov" : "settings.worldFov"),
        worldHorizontalFov, worldVerticalFov, aspect, worldNearPlane, worldFarPlane);
      // T105/task-37 Half B acceptance: the eye and the forward axis this
      // frame actually used. A leaf trace names a world origin; without
      // these two vectors that origin maps to no pixel, and "one player
      // indoors, one outdoors" stays an eyeball claim instead of a crop
      // that can be checked. Printed on the capture path only, like the
      // fov line it follows.
      // The world->box constants ride along because eye/forward are BOX
      // space while a leaf trace names MAP space: box = ((x - centreX) *
      // scale, (y - centreY) * scale, (z - minZ) * scale + 0.1). Printing
      // both ends is what lets a reader project a traced origin onto this
      // capture instead of guessing which player on screen is which entity.
      std::printf("capture: camera eye=(%.4f,%.4f,%.4f) forward=(%.6f,%.6f,%.6f)"
        " hflip=%d vfov=%.4f aspect=%.6f worldCenter=(%.4f,%.4f) worldMinZ=%.4f worldScale=%.6f\n",
        XMVectorGetX(eye), XMVectorGetY(eye), XMVectorGetZ(eye),
        frameForward_[0], frameForward_[1], frameForward_[2],
        horizontalFlipCorrectionEnabled() ? 1 : 0, worldVerticalFov, aspect,
        worldCenterX_, worldCenterY_, worldMinZ_, worldHorizontalScale_);
    }
    XMMATRIX projection = XMMatrixPerspectiveFovLH(XMConvertToRadians(worldVerticalFov), aspect, worldNearPlane, worldFarPlane);
    // The view basis puts game LEFT on screen right (see the proof in
    // renderer_internal.h's horizontalFlipCorrectionEnabled); negating clip-space
    // X is what puts the world back the way the game shows it. The matching cull
    // flip lives in native_renderer.cpp's rasterizer states -- the two are one
    // change and must never be applied separately.
    if (horizontalFlipCorrectionEnabled()) projection.r[0] = XMVectorNegate(projection.r[0]);
    const XMMATRIX mvp = view * projection;
    WorldConstantsData& constants = frameConstants;
    XMStoreFloat4x4(&constants.mvp, mvp);
    // T24: the `preset == Standard` conjunct is gone. The flag is the statement
    // -- a caller that sets `dynamicLighting` (or `specular`, or `bumpMapping`)
    // is the thing being measured, and gating it on a preset name meant the
    // single-semantic switches produced no constant at all. The Performance
    // preset still leaves all three false, because fromPreset() and
    // loadSettings() zero-initialise before assigning.
    constants.lightDirectionAndMode = XMFLOAT4(0.35f, -0.45f, 0.82f,
      worldDynamicLightingEffective() ? 1.0f : 0.0f);
    constants.cameraPositionAndSpecular = XMFLOAT4(
      XMVectorGetX(eye), XMVectorGetY(eye), XMVectorGetZ(eye),
      worldSpecularEffective() ? 1.0f : 0.0f);
    const bool standardSelfIllum = settings_.preset == QualityPreset::Standard && worldMaterialParams_.selfIllum;
    constants.materialFeatures = XMFLOAT4(
      worldMaterialParams_.selfIllumR,
      worldMaterialParams_.selfIllumG,
      worldMaterialParams_.selfIllumB,
      standardSelfIllum ? 1.0f : 0.0f);
    constants.lightmapFeatures = XMFLOAT4(
      worldLightmapEnabled_
        ? (worldLightmapStatus_ == WorldLightmapStatus::Unavailable ? 1.0f : worldLightmapIntensity_)
        : 1.0f,
      worldBumpEffective() ? 1.0f : 0.0f,
      // CA-03: lightmapFeatures.z was unused; it now carries the gamma/OVERBRIGHT
      // decode arm so the constant buffer layout does not change.
      worldLightmapLinearFloat_ ? 2.0f : (worldLightmapGammaEncoded_ ? 1.0f : 0.0f),
      worldLightmapEnabled_ && worldLightmapTexture_.view() ? 1.0f : 0.0f);
    // The cube wins when it is there: it is the map's own environment rather
    // than a 2D projection of whatever $envmap named, and the capability layer
    // only builds it when all six faces decoded.
    constants.envFeatures = XMFLOAT4(static_cast<float>(worldEnvMode()), 0.0f,
      worldBump2Diagnostic_ ? 1.0f : 0.0f, 0.0f);
    // T101: the fog, converted into the spaces the shader needs in one place
    // so the scales cannot drift from the vertex convert (which uses the same
    // two members, native_renderer_world.cpp:93-101). When the pass was uploaded
    // unfogged every value here is a no-op: enabled 0 keeps the shader branch
    // closed, and scale 1.0 is finite even if something read a distance anyway.
    // A disabled pass therefore uploads (0,0,0,0)/(1,1,1,0) and not garbage.
    const float fogBoxToMapXZ = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
      ? 1.0f / worldHorizontalScale_ : 1.0f;
    const float fogBoxToMapZ = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
      ? 1.0f / worldHorizontalScale_ : 1.0f;
    constants.fogParams = worldFog_.enabled
      ? XMFLOAT4(worldFog_.start, worldFog_.end, worldFog_.maxDensity, 1.0f)
      : XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    constants.fogColor = worldFog_.enabled
      ? XMFLOAT4(worldFog_.color[0], worldFog_.color[1], worldFog_.color[2], 1.0f)
      : XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
    constants.fogScale = XMFLOAT4(fogBoxToMapXZ, fogBoxToMapXZ, fogBoxToMapZ, 0.0f);
    // ---- N21: the map's lights -------------------------------------------
    // Filled HERE, per pane, because the selection is per pane: the cap is
    // sixteen and the sixteen are the ones nearest THIS pane's eye, so the two
    // halves of a split screen do not light each other's rooms.
    //
    // The conversion is the one uploadWorldGeometry applied
    // (native_renderer_world.cpp:93-101): x/y scaled by worldHorizontalScale_
    // about the map's centre, z by the same scale from worldMinZ_ + 0.1. It is
    // a uniform scale with no rotation, so a direction survives it unchanged
    // and a radius scales with it -- which is why only position and radius are
    // converted below.
    //
    // Off (the default) uploads zeros for the whole block and leaves
    // sunDirectionAndMode.w at 0: the pixel shader's switch is that w, so a
    // map-light block that was never filled cannot change a pixel.
    // task-37/LT-2: the BSP arm is a different selector over the same buffer,
    // not an addition to N21's sixteen. `sunDirectionAndMode.w` stays 0 when the
    // BSP arm owns the frame, so the N21 branch in the pixel shader cannot also
    // run; the sun/ambient colours are still uploaded because the BSP branch
    // uses them for a non-lightmapped surface's base term.
    // The BSP arm keeps the sun's DIRECTION in xyz (its base term uses it) but
    // leaves w at 0 so the N21 branch cannot run on the same frame.
    constants.sunDirectionAndMode = worldLights_.bspWorldLights
      ? XMFLOAT4(worldLights_.sunDirection[0], worldLights_.sunDirection[1],
        worldLights_.sunDirection[2], 0.0f)
      : (worldLights_.enabled
        ? XMFLOAT4(worldLights_.sunDirection[0], worldLights_.sunDirection[1],
          worldLights_.sunDirection[2], 1.0f)
        : XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f));
    constants.sunColorAndIntensity = XMFLOAT4(worldLights_.sunColor[0],
      worldLights_.sunColor[1], worldLights_.sunColor[2], worldLights_.sunIntensity);
    constants.ambientColorAndIntensity = XMFLOAT4(worldLights_.ambientColor[0],
      worldLights_.ambientColor[1], worldLights_.ambientColor[2], worldLights_.ambientIntensity);
    constants.lightCountAndParams = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    for (std::size_t slot = 0; slot < 16u; ++slot) {
      constants.lightPositionRadius[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.lightColorIntensity[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.lightDirectionAndCone[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.lightConeParams[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    // Same rule for the Top-4 block: off uploads zeros, and the shader switch is
    // bspWorldLightParams.y, so an unarmed frame reads none of it.
    constants.bspWorldLightParams = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    for (std::size_t slot = 0; slot < 4u; ++slot) {
      constants.bspWorldLightPosType[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.bspWorldLightDirRadius[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.bspWorldLightColorStop[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.bspWorldLightAttnStop2[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      constants.bspWorldLightCone[slot] = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    std::size_t uploadedLights = 0;
    // LT-2 readings, declared out here so an arm that is off reports zeros
    // instead of the other arm's numbers.
    std::size_t bspKept = 0;
    std::size_t bspSelected = 0;
    std::size_t bspPvsRejected = 0;
    std::size_t bspSkyAmbient = 0;
    if (worldLights_.bspWorldLights) {
      // ---- task-37/LT-2: the top four of the map's compiled world lights ---
      // Ranked by the ENGINE's figure of merit rather than by distance:
      // lightcache.cpp:1401 puts illum = falloff(distance) * dot(intensity,
      // grayscale) on each record, and :1398-1429 keeps the brightest
      // min(MaxNumLights(), r_worldlights) of them. Distance alone would rank a
      // dim lamp in the next room above a bright one across a doorway.
      //
      // The eye is in RENDER space and the records are in MAP space, so the eye
      // is converted back through the transform the fill below applies
      // (native_renderer_world.cpp:93-101). Converting the records forward
      // instead would put the distance in scaled units while the record's
      // attenuation terms are authored per map unit.
      const float lightScale = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
        ? worldHorizontalScale_ : 1.0f;
      const float boxToMap = 1.0f / lightScale;
      const float eyeMapX = worldCenterX_ + XMVectorGetX(eye) * boxToMap;
      const float eyeMapY = worldCenterY_ + XMVectorGetY(eye) * boxToMap;
      const float eyeMapZ = worldMinZ_ + (XMVectorGetZ(eye) - 0.1f) * boxToMap;
      // [S] r_worldlights and r_worldlightmin are fixed constants here, not
      // cvars, so a capture can never describe a different cap from the one the
      // line it printed was made with.
      constexpr std::size_t kBspWorldLightCap = 4;
      constexpr float kBspWorldLightMin = 0.0002f;
      struct BspCandidate {
        float illumination = 0.0f;
        std::size_t index = 0;
      };
      // The same fixed-size max-heap shape the N21 arm below uses: no
      // allocation in the frame, the dimmest kept light on top, one comparison
      // to replace it. Four slots, so the shader's loop stops at four.
      std::array<BspCandidate, kBspWorldLightCap> best{};
      std::size_t bestCount = 0;
      const auto dimmerFirst = [](const BspCandidate& a, const BspCandidate& b) {
        return a.illumination > b.illumination;
      };
      const bool havePvs = !worldLights_.bspVisibleClusters.empty();
      for (std::size_t index = 0; index < worldLights_.lights.size(); ++index) {
        const auto& light = worldLights_.lights[index];
        // A record the entity lump supplied has bspType -1; it is not part of
        // this arm and cannot be ranked by the engine's falloff.
        if (light.bspType < 0) continue;
        if (light.bspType == 5) { ++bspSkyAmbient; continue; }  // ambient cube owns it
        // PVS: a skylight is directional and has no room to be hidden in; every
        // other record is rejected when the map's verdict exists and its cluster
        // is not visible. A negative cluster is "no cluster" and is not filtered.
        if (havePvs && light.bspType != 3 && light.bspCluster >= 0) {
          const bool inRange = static_cast<std::size_t>(light.bspCluster) < worldLights_.bspVisibleClusters.size();
          const bool visible = inRange && worldLights_.bspVisibleClusters[static_cast<std::size_t>(light.bspCluster)] != 0;
          if (!visible) { ++bspPvsRejected; continue; }
        }
        const float dx = light.position[0] - eyeMapX;
        const float dy = light.position[1] - eyeMapY;
        const float dz = light.position[2] - eyeMapZ;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        float ratio = bspWorldLightFalloff(light.bspType, distance,
          light.bspRadiusCutoff, light.bspAttenuation);
        // The directional half of surface and spotlight records, mirroring
        // evaluateBspWorldLights() in the pixel shader: a surface emits along
        // its normal, a spotlight inside stopdot2 of its axis. Skipping this
        // here would rank a lamp the shader then cannot light anything with.
        if ((light.bspType == 0 || light.bspType == 2) && ratio > 0.0f && distance > 1e-6f) {
          float dirLengthSq = light.direction[0] * light.direction[0]
            + light.direction[1] * light.direction[1] + light.direction[2] * light.direction[2];
          if (dirLengthSq > 1e-8f) {
            const float invDir = 1.0f / std::sqrt(dirLengthSq);
            const float cosAngle = -(dx * light.direction[0] + dy * light.direction[1]
              + dz * light.direction[2]) * invDir / distance;
            if (light.bspType == 0) {
              if (cosAngle <= 0.0f) ratio = 0.0f;
              else ratio *= cosAngle;
            } else {
              const float stopInner = light.coneCosInner;
              const float stopOuter = light.coneCosOuter;
              if (stopInner > stopOuter) {
                if (cosAngle <= stopOuter) ratio = 0.0f;
                else if (cosAngle < stopInner) {
                  const float t = (cosAngle - stopOuter) / std::max(stopInner - stopOuter, 1e-5f);
                  ratio *= std::pow(std::clamp(t, 0.0f, 1.0f), std::max(light.exponent, 1.0f));
                }
              }
            }
          }
        }
        if (!(ratio > 0.0f)) continue;
        // lightcache.cpp:875: the minimum applies to brightness * falloff, and a
        // record below it is not a candidate at all. Deleting this comparison is
        // LT-2's M2 mutation: every record then survives, so kept equals the
        // record count and the capture says so.
        const float peak = std::max(std::max(light.bspIntensity[0], light.bspIntensity[1]),
          light.bspIntensity[2]);
        if (!(peak * ratio >= kBspWorldLightMin)) continue;
        ++bspKept;
        const float illumination = ratio * (light.bspIntensity[0] * 0.299f
          + light.bspIntensity[1] * 0.587f + light.bspIntensity[2] * 0.114f);
        BspCandidate candidate;
        candidate.illumination = illumination;
        candidate.index = index;
        if (bestCount < best.size()) {
          best[bestCount++] = candidate;
          std::push_heap(best.begin(), best.begin() + bestCount, dimmerFirst);
        } else if (!best.empty() && illumination > best.front().illumination) {
          std::pop_heap(best.begin(), best.end(), dimmerFirst);
          best.back() = candidate;
          std::push_heap(best.begin(), best.end(), dimmerFirst);
        }
      }
      bspSelected = bestCount;
      for (std::size_t slot = 0; slot < bestCount; ++slot) {
        const auto& light = worldLights_.lights[best[slot].index];
        const float boxX = (light.position[0] - worldCenterX_) * lightScale;
        const float boxY = (light.position[1] - worldCenterY_) * lightScale;
        const float boxZ = (light.position[2] - worldMinZ_) * lightScale + 0.1f;
        // A unit axis; a record with none (an omnidirectional point light) still
        // needs a finite vector in the slot and evaluates to no cone.
        float dir[3] = {0.0f, 0.0f, -1.0f};
        const float dirLengthSq = light.direction[0] * light.direction[0]
          + light.direction[1] * light.direction[1] + light.direction[2] * light.direction[2];
        if (std::isfinite(dirLengthSq) && dirLengthSq > 1e-8f) {
          const float invDir = 1.0f / std::sqrt(dirLengthSq);
          dir[0] = light.direction[0] * invDir;
          dir[1] = light.direction[1] * invDir;
          dir[2] = light.direction[2] * invDir;
        }
        // Intensity is Source's, unscaled. bspIntensity is the record's rgb; a
        // set built by an older caller that filled only colour*intensity falls
        // back to that product rather than uploading black.
        float rgb[3] = {light.bspIntensity[0], light.bspIntensity[1], light.bspIntensity[2]};
        if (!(rgb[0] > 0.0f || rgb[1] > 0.0f || rgb[2] > 0.0f)) {
          for (int component = 0; component < 3; ++component) {
            rgb[component] = light.color[component] * light.intensity;
          }
        }
        float stopInner = 0.0f;
        float stopOuter = 0.0f;
        if (light.bspType == 2 && light.coneCosInner > light.coneCosOuter) {
          stopInner = light.coneCosInner;
          stopOuter = light.coneCosOuter;
        }
        const float exponent = light.bspType == 2 ? std::max(light.exponent, 1.0f) : 0.0f;
        constants.bspWorldLightPosType[slot] = XMFLOAT4(boxX, boxY, boxZ,
          static_cast<float>(light.bspType));
        constants.bspWorldLightDirRadius[slot] = XMFLOAT4(dir[0], dir[1], dir[2],
          light.bspRadiusCutoff);
        constants.bspWorldLightColorStop[slot] = XMFLOAT4(rgb[0], rgb[1], rgb[2], stopInner);
        constants.bspWorldLightAttnStop2[slot] = XMFLOAT4(light.bspAttenuation[0],
          light.bspAttenuation[1], light.bspAttenuation[2], stopOuter);
        constants.bspWorldLightCone[slot] = XMFLOAT4(exponent, 0.0f, 0.0f, 0.0f);
      }
      constants.bspWorldLightParams = XMFLOAT4(static_cast<float>(bestCount), 1.0f,
        boxToMap, 0.0f);
      uploadedLights = bestCount;
    } else if (worldLights_.enabled && !worldLights_.lights.empty()) {
      const float lightScale = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
        ? worldHorizontalScale_ : 1.0f;
      const float eyeX = XMVectorGetX(eye);
      const float eyeY = XMVectorGetY(eye);
      const float eyeZ = XMVectorGetZ(eye);
      struct LightCandidate {
        float distanceSq = 0.0f;
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        std::size_t index = 0;
      };
      // A fixed-size max-heap: sixteen slots, no allocation in the frame, and
      // the farthest kept light sits at the top, so a nearer one replaces it in
      // one comparison. order_of_key style bookkeeping is not needed -- the
      // shader's loop bound is lightCountAndParams.x and the order within the
      // sixteen is irrelevant to the sum.
      std::array<LightCandidate, 16> nearest{};
      std::size_t nearestCount = 0;
      const auto fartherFirst = [](const LightCandidate& a, const LightCandidate& b) {
        return a.distanceSq < b.distanceSq;
      };
      for (std::size_t index = 0; index < worldLights_.lights.size(); ++index) {
        const auto& light = worldLights_.lights[index];
        LightCandidate candidate;
        candidate.x = (light.position[0] - worldCenterX_) * lightScale;
        candidate.y = (light.position[1] - worldCenterY_) * lightScale;
        candidate.z = (light.position[2] - worldMinZ_) * lightScale + 0.1f;
        const float dx = candidate.x - eyeX;
        const float dy = candidate.y - eyeY;
        const float dz = candidate.z - eyeZ;
        candidate.distanceSq = dx * dx + dy * dy + dz * dz;
        candidate.index = index;
        if (nearestCount < nearest.size()) {
          nearest[nearestCount++] = candidate;
          std::push_heap(nearest.begin(), nearest.begin() + nearestCount, fartherFirst);
        } else if (candidate.distanceSq < nearest.front().distanceSq) {
          std::pop_heap(nearest.begin(), nearest.end(), fartherFirst);
          nearest.back() = candidate;
          std::push_heap(nearest.begin(), nearest.end(), fartherFirst);
        }
      }
      for (std::size_t slot = 0; slot < nearestCount; ++slot) {
        const auto& candidate = nearest[slot];
        const auto& light = worldLights_.lights[candidate.index];
        constants.lightPositionRadius[slot] = XMFLOAT4(candidate.x, candidate.y,
          candidate.z, light.radius * lightScale);
        // Colour premultiplied by intensity so the shader's loop is one
        // multiply; w carries cosOuter, which the cone's smoothstep needs and
        // which the colour slot is otherwise not using.
        constants.lightColorIntensity[slot] = XMFLOAT4(
          light.color[0] * light.intensity, light.color[1] * light.intensity,
          light.color[2] * light.intensity, light.coneCosOuter);
        constants.lightDirectionAndCone[slot] = XMFLOAT4(
          light.direction[0], light.direction[1], light.direction[2], light.coneCosInner);
        constants.lightConeParams[slot] = XMFLOAT4(light.exponent,
          light.coneCosOuter >= 0.0f ? 1.0f : 0.0f, 0.0f, 0.0f);
      }
      uploadedLights = nearestCount;
      constants.lightCountAndParams = XMFLOAT4(static_cast<float>(nearestCount),
        0.0f, 0.0f, 0.0f);
    }
    worldLightsUploaded_ = uploadedLights;
    // N21: state the lighting the frame actually uploaded. A run with the
    // switch off prints the same line with enabled=0, so "the map's lights
    // changed nothing" and "they were never on" are different readings instead
    // of one silence. Printed after the fill, so `uploaded` is this pane's
    // post-cap count and not the previous frame's.
    if (!capturePath_.empty()) {
      std::printf("capture: lights enabled=%d sun=%d uploaded=%zu declared=%zu rejected=%zu "
        "sunIntensity=%.3f ambientIntensity=%.3f\n",
        worldLights_.enabled ? 1 : 0, worldLights_.sunPresent ? 1 : 0, uploadedLights,
        worldLights_.lightsDeclared, worldLights_.lightsRejected,
        worldLights_.sunIntensity, worldLights_.ambientIntensity);
    }
    // task-37/LT-2: the arm's own line. Printed only when the arm ran, so a
    // default or `--worldlights-bsp off` run's stdout keeps the baseline's
    // bytes. `lump` is the page decodeWorldLights() actually used (15 LDR, 54
    // HDR), `active` what reached the Top-4 block and is read by the shader --
    // a gate greps this line, so the numbers are the ones the upload carried,
    // not the settings. `pvs` is the selection's PVS verdict: none when the
    // caller supplied no cluster set (the arm then keeps in-range candidates
    // rather than pretending it has a verdict).
    if (!capturePath_.empty() && worldLights_.bspWorldLights) {
      std::printf("capture: worldlights: arm=%d lump=%d parsed=%zu "
        "skyambient=%zu pvs=%s pvs_rejected=%zu kept=%zu active=%zu "
        "cap=4 min=0.0002\n",
        worldLights_.bspWorldLights ? 1 : 0, worldLights_.bspLump,
        worldLights_.lightsDeclared, bspSkyAmbient,
        worldLights_.bspVisibleClusters.empty() ? "none" : "map",
        bspPvsRejected, bspKept, bspSelected);
    }
    context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &constants, 0, 0);
    frameConstantsValid = true;
    // T105: the model lighting block, filled from the same worldLights_ the
    // four lines above read, and uploaded here so every pass that binds it
    // describes the frame the world buffer describes. The print is
    // capture-guarded for the reason the lights line above is: a default run's
    // stdout stays byte-identical, and a reader of a capture gets the six face
    // colours rather than having to trust that the fill did what it says.
    if (modelLightingConstants_) {
      const ModelLightingConstantsData lighting = buildModelLightingConstants();
      context_->UpdateSubresource(modelLightingConstants_.Get(), 0, nullptr, &lighting, 0, 0);
      if (!capturePath_.empty()) {
        std::printf("capture: model-lighting arm=%d trace=%d sunPresent=%d sun=(%.3f,%.3f,%.3f) intensity=%.3f "
          "sky=(%.3f,%.3f,%.3f) ground=(%.3f,%.3f,%.3f) side=(%.3f,%.3f,%.3f)\n",
          lighting.lightingParams.x > 0.5f ? 1 : 0, lighting.lightingParams.y > 0.5f ? 1 : 0,
          worldLights_.sunPresent ? 1 : 0,
          lighting.sunDirectionAndIntensity.x, lighting.sunDirectionAndIntensity.y, lighting.sunDirectionAndIntensity.z,
          lighting.sunDirectionAndIntensity.w,
          lighting.ambientCube[4].x, lighting.ambientCube[4].y, lighting.ambientCube[4].z,
          lighting.ambientCube[5].x, lighting.ambientCube[5].y, lighting.ambientCube[5].z,
          lighting.ambientCube[0].x, lighting.ambientCube[0].y, lighting.ambientCube[0].z);
        // LT-3: the A-column line, inside the same capture guard because a
        // default run's stdout has to stay byte-identical. arm is read back out
        // of the z that was just uploaded rather than out of the settings, so
        // it reports what the shader was told; path/state/uploads come from the
        // material read, because "switch on, this weapon names no lightwarp"
        // and "switch on, the weapon's LUT is resident" have to be
        // distinguishable from a capture alone.
        std::printf(
          "capture: model-lightwarp arm=%d path=%s state=%s uploads=%u size=%ux%u\n",
          lighting.lightingParams.z > 0.5f ? 1 : 0, modelLightwarpPath_.c_str(),
          modelLightwarpState_.c_str(), modelLightwarpLutUploads_,
          modelLightwarpLutWidth_, modelLightwarpLutHeight_);
        // LT-4: the A-column line, in the same capture guard for the same
        // reason (a default run's stdout stays byte-identical). smooth/boost are
        // the REQUESTED switches; arm is the w MASK actually uploaded (bit0 =
        // smooth, bit1 = boost), read back out of the constant rather than
        // recomputed, so the trace reports what the shader was told. samples/
        // darkened/boosted come from ambientSmoothStats(), i.e. from the leaf
        // rows this frame uploads -- not from the switches -- so a frame with
        // no leaf cubes honestly reads samples=0.
        const AmbientSmoothStats ambient = ambientSmoothStats(lighting);
        std::printf(
          "capture: ambient-cube smooth=%d boost=%d samples=%zu darkened=%zu boosted=%zu arm=%d\n",
          settings_.ambientSmooth ? 1 : 0, settings_.ambientBoost ? 1 : 0,
          ambient.samples, ambient.darkened, ambient.boosted,
          static_cast<int>(lighting.lightingParams.w));
      }
    }
    // T105/task-37 Half B: the per-leaf account for the instance update this
    // frame draws. Same capture guard as the two lines above, and the same
    // shape as task-36's "capture: lights ..." line: one line per frame, every
    // number on it a counter that was actually incremented this update.
    //
    // The four absences are printed apart and always, even in off/basic mode
    // where all of them are zero because no instance was asked -- a zero that
    // means "not measured" and a zero that means "measured, none found" are
    // different readings, and this line exists so they cannot be confused.
    if (!capturePath_.empty()) {
      // instances / requests / identity are the three fields that turn the
      // five bucket counts into a checkable statement rather than five numbers
      // a reader has to add up: instances is what the walk accepted (entity +
      // map-static), requests is the sum of the buckets, and identity is the
      // verdict the renderer already enforced by setting lastError_. "n/a"
      // means the arm is on but no update produced these counters -- it is not
      // a pass, and it is not a zero.
      std::printf("capture: leaf-ambient arm=%d slots=%zu instances=%zu withCube=%zu "
        "withCubeEmpty=%zu noCubeInLeaf=%zu outsideLeaf=%zu noLump=%zu notAsked=%zu "
        "requests=%zu identity=%s "
        "traceTick=%lld tracePrinted=%zu traceSkipped=%zu\n",
        leafAmbientEffective() ? 1 : 0, leafAmbientSlotCount_,
        entityModelInstanceCount_ + mapStaticPropInstanceCount_,
        leafAmbientWithCube_, leafAmbientWithCubeEmpty_, leafAmbientNoCubeInLeaf_,
        leafAmbientOutsideLeaf_,
        leafAmbientNoLump_, leafAmbientNotAsked_, leafAmbientRequests_,
        !leafAmbientIdentityChecked_ ? "n/a" : (leafAmbientIdentityOk_ ? "ok" : "MISMATCH"),
        static_cast<long long>(leafAmbientTraceTick_),
        leafAmbientTracePrinted_, leafAmbientTraceSkipped_);
    }
    // T21: publish the same numbers for the face trace. Copied field by field
    // from the struct that was just uploaded, so the trace cannot describe a
    // camera or a lighting mode the draw did not use.
    worldShaderConstants_ = WorldShaderConstants{};
    worldShaderConstants_.valid = true;
    worldShaderConstants_.mvp[0] = constants.mvp.m[0][0];
    worldShaderConstants_.mvp[1] = constants.mvp.m[0][1];
    worldShaderConstants_.mvp[2] = constants.mvp.m[0][2];
    worldShaderConstants_.mvp[3] = constants.mvp.m[0][3];
    worldShaderConstants_.mvp[4] = constants.mvp.m[1][0];
    worldShaderConstants_.mvp[5] = constants.mvp.m[1][1];
    worldShaderConstants_.mvp[6] = constants.mvp.m[1][2];
    worldShaderConstants_.mvp[7] = constants.mvp.m[1][3];
    worldShaderConstants_.mvp[8] = constants.mvp.m[2][0];
    worldShaderConstants_.mvp[9] = constants.mvp.m[2][1];
    worldShaderConstants_.mvp[10] = constants.mvp.m[2][2];
    worldShaderConstants_.mvp[11] = constants.mvp.m[2][3];
    worldShaderConstants_.mvp[12] = constants.mvp.m[3][0];
    worldShaderConstants_.mvp[13] = constants.mvp.m[3][1];
    worldShaderConstants_.mvp[14] = constants.mvp.m[3][2];
    worldShaderConstants_.mvp[15] = constants.mvp.m[3][3];
    worldShaderConstants_.lightDirection[0] = constants.lightDirectionAndMode.x;
    worldShaderConstants_.lightDirection[1] = constants.lightDirectionAndMode.y;
    worldShaderConstants_.lightDirection[2] = constants.lightDirectionAndMode.z;
    worldShaderConstants_.lightMode = constants.lightDirectionAndMode.w;
    worldShaderConstants_.cameraPosition[0] = constants.cameraPositionAndSpecular.x;
    worldShaderConstants_.cameraPosition[1] = constants.cameraPositionAndSpecular.y;
    worldShaderConstants_.cameraPosition[2] = constants.cameraPositionAndSpecular.z;
    worldShaderConstants_.specular = constants.cameraPositionAndSpecular.w > 0.5f;
    worldShaderConstants_.selfIllumTint[0] = constants.materialFeatures.x;
    worldShaderConstants_.selfIllumTint[1] = constants.materialFeatures.y;
    worldShaderConstants_.selfIllumTint[2] = constants.materialFeatures.z;
    worldShaderConstants_.selfIllum = constants.materialFeatures.w;
    worldShaderConstants_.lightmapFactor = constants.lightmapFeatures.x;
    worldShaderConstants_.bumpMode = constants.lightmapFeatures.y;
    worldShaderConstants_.lightmapEnabled = constants.lightmapFeatures.w > 0.5f;
    worldShaderConstants_.envMode = constants.envFeatures.x;
    worldShaderConstants_.debugView = worldDebugView_;
    worldShaderConstants_.width = static_cast<int>(width_);
    worldShaderConstants_.height = static_cast<int>(height_);
    // T101: the fog readings, copied from the struct that was just uploaded.
    worldShaderConstants_.fogEnabled = constants.fogParams.w > 0.5f;
    worldShaderConstants_.fogStart = constants.fogParams.x;
    worldShaderConstants_.fogEnd = constants.fogParams.y;
    worldShaderConstants_.fogMaxDensity = constants.fogParams.z;
    worldShaderConstants_.fogColor[0] = constants.fogColor.x;
    worldShaderConstants_.fogColor[1] = constants.fogColor.y;
    worldShaderConstants_.fogColor[2] = constants.fogColor.z;
    // N21: the light readings, copied from the same uploaded struct.
    worldShaderConstants_.worldLightsEnabled = constants.sunDirectionAndMode.w > 0.5f;
    worldShaderConstants_.sunDirection[0] = constants.sunDirectionAndMode.x;
    worldShaderConstants_.sunDirection[1] = constants.sunDirectionAndMode.y;
    worldShaderConstants_.sunDirection[2] = constants.sunDirectionAndMode.z;
    worldShaderConstants_.worldLightCount = static_cast<int>(uploadedLights);
    worldShaderConstants_.fogBoxToMapXZ = constants.fogScale.x;
    worldShaderConstants_.fogBoxToMapZ = constants.fogScale.z;
    // The sky box, with its own mvp: the same view and projection with the
    // translation removed, so the box stays centred on the camera and a
    // vertex's own direction is the direction the cube is sampled at. The
    // constants are uploaded here; the DRAW is deferred to the end of the
    // opaque world pass (drawWorldSkyBox above), under the sky's rasterizer
    // state because the box is seen from the inside, so the world's depth
    // already rejects the pixels it will paint (W-1 perf A/B).
    const bool hasSkyBox = worldSkyEnabled_ && worldSkyVertexBuffer_ && worldSkyVertexCount_ > 0
      && worldSkyView_ && worldSkyConstants_ && worldSkyRasterizerState_ && skyPixelShader_;
    if (hasSkyBox) {
      struct SkyConstantsData {
        XMFLOAT4X4 mvp;
        XMFLOAT4 lightDirectionAndMode;
        XMFLOAT4 cameraPositionAndSpecular;
        XMFLOAT4 materialFeatures;
        XMFLOAT4 lightmapFeatures;
        XMFLOAT4 envFeatures;
        XMFLOAT4 fogParams;
        XMFLOAT4 fogColor;
        XMFLOAT4 fogScale;
      } skyConstants{};
      // T101: the sky's copy is uploaded into the SAME buffer, so it has the same
      // required size -- see the note beside WorldConstantsData. The three fog
      // blocks are written with explicit no-fog sentinels rather than left at
      // whatever the initialiser left: the sky branch returns before the fog arm
      // today, but a struct member that is "probably not read" is how the
      // 144/160 over-read got in, and a zeroed fog params block is the same value
      // the disabled world pass uploads.
      static_assert(sizeof(SkyConstantsData) == 192,
        "SkyConstantsData must be exactly the world constant buffer's ByteWidth");
      XMMATRIX skyView = view;
      skyView.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
      XMStoreFloat4x4(&skyConstants.mvp, skyView * projection);
      // Q6 (external evidence, engine gl_rsurf.cpp Shader_WorldEnd ->
      // gl_warp.cpp R_DrawSkyBox): the engine draws the sky AFTER the opaque
      // world, as up to six quads anchored at the far plane, so the pass is a
      // background and not a small box the map happens to be drawn over. This
      // box becomes that far plane here: XMFLOAT4X4 is row-major and the shader
      // multiplies a row vector, so output component j is sum_i p_i * m[i][j] --
      // column 3 is the w result and copying it into column 2 makes clip.z ==
      // clip.w for every vertex, i.e. z_ndc = 1 for the whole box at any
      // half-extent. The depth test (LESS_EQUAL, writes off) then reads a world
      // pixel -- always nearer than the far plane -- as a reject, and a pixel no
      // world draw touched as 1.0 against the cleared 1.0, which passes on
      // "equal". The colour is what the box produced before; what changes is
      // that the depth test now means what the pass order says it means.
      // The pin is a hair INSIDE the far plane, not on it. The exact pin is
      // measurable too: geometry whose clip.z is exactly clip.w lies on the
      // clip plane, and there the boundary is decided by float rounding. The
      // two variants move the same number of pixels (4 of ~861k, 1 LSB each,
      // across the three pinned poses) but not the same ones: the exact pin
      // puts all 4 at pr600 and none at up0, this inset spreads them 2 + 2.
      // What the inset buys is therefore not a smaller count but not sitting
      // on the clip plane; what it must not do is get wider -- see below.
      // A wider inset fails in the other direction: at 1e-3 the box is deep
      // enough inside the depth range that distant world surfaces stop
      // rejecting it, and 681 px of world were painted over by sky in the up0
      // pose. At 1e-6 the three pinned poses differ from the green frames by
      // 4 px total (2 at up0, 2 at pr600, 0 at up1800), all 1 LSB in one
      // channel, and all of them pixels no world draw touches (checked with
      // --capture-pass-depth: d24 = 16777215 at every one). See
      // docs/WORLD-HOLES-2026-11-17.md for the attribution table.
      const float farPlanePin = 1.0f - 1.0e-6f;
      for (int row = 0; row < 4; ++row)
        skyConstants.mvp.m[row][2] = skyConstants.mvp.m[row][3] * farPlanePin;
      // Mode 3 is the sky branch in the pixel shader, and it is the only field
      // the branch reads: the box is lit by nothing and carries no lightmap uv.
      skyConstants.envFeatures = XMFLOAT4(3.0f, 0.0f, 0.0f, 0.0f);
      // T101: explicit no-fog sentinels -- the same values a disabled world pass
      // uploads. Nothing here is left to the zero-initialiser's accident.
      skyConstants.fogParams = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      skyConstants.fogColor = XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
      skyConstants.fogScale = XMFLOAT4(1.0f, 1.0f, 1.0f, 0.0f);
      context_->UpdateSubresource(worldSkyConstants_.Get(), 0, nullptr, &skyConstants, 0, 0);
      // W-1 perf A/B: the constants are uploaded, but the draw waits for the
      // opaque batches -- see the flush points and drawWorldSkyBox above.
      skyDrawPending = true;
    }
    // ---- T105: the 3D skybox's constants ---------------------------------
    // Its own WorldConstantsData block in the world's own layout, because the world's
    // shaders read it: only the numbers differ. The camera is moved into the
    // skybox the way the game does it -- eye_sky = skyOrigin + (eye - skyOrigin)
    // / scale, i.e. the same rotation and projection from a point that is one
    // scale closer to the sky camera -- and the geometry itself is drawn
    // unscaled. Translating the mvp by (eye - eye_sky) is that camera move, and
    // it keeps the parallax an eye that walks around the map must have. The z
    // row is then pinned to the far plane exactly as the box's is.
    const bool sky3dReady = worldSky3d_.enabled && worldSky3d_.present
      && worldSky3dVertexBuffer_ && worldSky3dIndexBuffer_ && worldSky3dConstants_
      && worldSky3dVertexCount_ > 0 && !worldSky3dBatches_.empty();
    if (worldSky3d_.enabled && worldSky3d_.present) {
      const float sky3dScale = worldSky3d_.scale > 0.0f ? worldSky3d_.scale : 16.0f;
      const float skyOriginBox[3] = {
        (worldSky3d_.origin[0] - worldCenterX_) * worldHorizontalScale_,
        (worldSky3d_.origin[1] - worldCenterY_) * worldHorizontalScale_,
        (worldSky3d_.origin[2] - worldMinZ_) * worldHorizontalScale_ + 0.1f};
      XMFLOAT3 eyeBox{};
      XMStoreFloat3(&eyeBox, eye);
      // Source uses sky_camera + eyeMap / scale. Subtract box-space map zero
      // before dividing so the translation is independent of the map bounds.
      const float eyeSky[3] = {
        skyOriginBox[0] + (eyeBox.x + worldCenterX_ * worldHorizontalScale_) / sky3dScale,
        skyOriginBox[1] + (eyeBox.y + worldCenterY_ * worldHorizontalScale_) / sky3dScale,
        skyOriginBox[2] + (eyeBox.z + worldMinZ_ * worldHorizontalScale_ - 0.1f) / sky3dScale};
      XMMATRIX sky3dMvp = XMMatrixTranslation(eyeBox.x - eyeSky[0], eyeBox.y - eyeSky[1],
        eyeBox.z - eyeSky[2]) * mvp;
      XMStoreFloat4x4(&sky3dConstants.mvp, sky3dMvp);
      // T6.9: skyViewport [0.875, 1.0] already separates 3D skybox depth from
      // foreground world [0.0, 0.875]; keep full [0, 1] NDC depth precision
      // inside skyViewport when reserveSkyDepth is active.
      if (!reserveSkyDepth) {
        constexpr float skyDepthSpan = 1.0f / 64.0f;
        for (int row = 0; row < 4; ++row) {
          sky3dConstants.mvp.m[row][2] = sky3dConstants.mvp.m[row][2] * skyDepthSpan
            + sky3dConstants.mvp.m[row][3] * (1.0f - skyDepthSpan);
        }
      }
      sky3dConstantsValid = true;
      // The shaded values: no sun path and no diffuse term (w = 0 makes lighting
      // exactly 1), no specular, no fog, no env, no self-illum, and a lightmap
      // factor of 1 with the lightmap sample disabled but the uv left on the
      // vertex -- these are the map's own brushes, so they carry the albedo and
      // the uv the atlas was built for, and nothing else about the world's
      // lighting is true inside the skybox.
      sky3dConstants.lightDirectionAndMode = XMFLOAT4(0.35f, -0.45f, 0.82f, 0.0f);
      sky3dConstants.cameraPositionAndSpecular = XMFLOAT4(eyeBox.x, eyeBox.y, eyeBox.z, 0.0f);
      sky3dConstants.materialFeatures = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      sky3dConstants.lightmapFeatures = XMFLOAT4(1.0f, 0.0f, 0.0f, 0.0f);
      sky3dConstants.envFeatures = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      // I5 (2026-11-23): the sky gets the SAME fog the world has, and only when
      // --world-sky-3d-fog was given and the world pass is fogged. The vertex half
      // of the condition is already in the buffer (the sky's vertices are copies of
      // the world's own, native_renderer_world.cpp, and they carry the fog bit when
      // the world pass is fogged); what was missing was the pass-level half: the
      // shader's fogged arm needs fogParams.w > 0.5 as well as the vertex bit. The
      // disabled branch keeps the (0,0,0,0)/(1,1,1,0) sentinels, so an unfogged sky
      // is bit-identical to the frame before this existed.
      //
      // The scale is the world's own box-to-map conversion, for the same reason the
      // world uses it: fog distance is measured in MAP units, and the skybox's
      // brushes stand in fake map positions around sky_camera -- which is the metric
      // the game fogs them in too.
      const float sky3dFogBoxToMap = (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f)
        ? 1.0f / worldHorizontalScale_ : 1.0f;
      const bool sky3dFog = worldSky3d_.fog && worldFog_.enabled;
      sky3dConstants.fogParams = sky3dFog
        ? XMFLOAT4(worldFog_.start, worldFog_.end, worldFog_.maxDensity, 1.0f)
        : XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      sky3dConstants.fogColor = sky3dFog
        ? XMFLOAT4(worldFog_.color[0], worldFog_.color[1], worldFog_.color[2], 1.0f)
        : XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f);
      sky3dConstants.fogScale = sky3dFog
        ? XMFLOAT4(sky3dFogBoxToMap, sky3dFogBoxToMap, sky3dFogBoxToMap, 0.0f)
        : XMFLOAT4(1.0f, 1.0f, 1.0f, 0.0f);
      sky3dConstants.sunDirectionAndMode = XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f);
      sky3dConstants.lightCountAndParams = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
      if (sky3dReady) {
        context_->UpdateSubresource(worldSky3dConstants_.Get(), 0, nullptr, &sky3dConstants, 0, 0);
        sky3dDrawPending = true;
      }
    }
  }
  // The sky's draw is deferred: it runs at the end of the opaque world pass
  // (drawWorldSkyBox above), under its own rasterizer state and with depth
  // writes off, and under the discard-free sky shader, so every pixel the world
  // covers is rejected by the early depth test rather than shaded and then
  // covered.
  auto* lightView = worldLightmapTexture_.view();
  context_->PSSetShaderResources(3, 1, &lightView);
  // DB-4b: the moving brushes are the world pass's geometry, drawn with its
  // vertices, shaders and constants. They go after the static world so the
  // depth buffer it wrote culls them exactly as it culls the map; an empty
  // buffer (the default/off arm) makes this a no-op, which is what keeps the
  // off frame byte-identical.
  const auto drawDynamicBrushPass = [this]() {
    if (worldDiagnosticIsolation_) return;
    if (!worldDynamicBrushVertexBuffer_ || worldDynamicBrushDrawEntries_.empty()) return;
    if (!worldDynamicBrushVertexShader_ || !worldPixelShader_
        || !worldInputLayout_ || !worldConstants_ || !worldDynamicBrushConstants_) return;
    const UINT stride = sizeof(WorldVertex), offset = 0;
    auto* buffer = worldDynamicBrushVertexBuffer_.Get();
    auto* constants = worldConstants_.Get();
    auto* brushConstants = worldDynamicBrushConstants_.Get();
    ID3D11Buffer* noIndex = nullptr;
    context_->IASetIndexBuffer(noIndex, DXGI_FORMAT_R32_UINT, 0);
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    context_->VSSetShader(worldDynamicBrushVertexShader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &constants);
    context_->VSSetConstantBuffers(1, 1, &brushConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &constants);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                            : worldNoCullRasterizerState_.Get());
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    noteDepthState("world:dynamic-brush");
    struct DynamicBrushCbData {
      DirectX::XMFLOAT4 row0;
      DirectX::XMFLOAT4 row1;
      DirectX::XMFLOAT4 row2;
      DirectX::XMFLOAT4 worldBoxOriginScale;
      DirectX::XMFLOAT4 dynamicFeatureFlags;
    };
    static_assert(sizeof(DynamicBrushCbData) == 80, "DynamicBrushCbData must match b1 CB ByteWidth");
    DynamicBrushCbData cb{};
    cb.worldBoxOriginScale = DirectX::XMFLOAT4(
      worldCenterX_, worldCenterY_, worldMinZ_, worldHorizontalScale_);
    cb.dynamicFeatureFlags = DirectX::XMFLOAT4(worldFog_.enabled ? 32.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    for (const auto& entry : worldDynamicBrushDrawEntries_) {
      cb.row0 = DirectX::XMFLOAT4(entry.rows[0], entry.rows[1], entry.rows[2], entry.rows[3]);
      cb.row1 = DirectX::XMFLOAT4(entry.rows[4], entry.rows[5], entry.rows[6], entry.rows[7]);
      cb.row2 = DirectX::XMFLOAT4(entry.rows[8], entry.rows[9], entry.rows[10], entry.rows[11]);
      context_->UpdateSubresource(brushConstants, 0, nullptr, &cb, 0, 0);
      context_->Draw(entry.vertexCount, entry.vertexStart);
      ++worldDynamicBrushDrawCalls_;
    }
    ID3D11Buffer* nullCb = nullptr;
    context_->VSSetConstantBuffers(1, 1, &nullCb);
  };
  const bool hasWorldGeometry = worldVertexBuffer_ && worldVertexCount_ > 0;
  if (worldVertexShader_ && worldPixelShader_ && worldInputLayout_ && hasWorldGeometry) {
    const UINT stride = sizeof(WorldVertex), offset = 0;
    auto* buffer = worldVertexBuffer_.Get();
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
    auto* worldConstants = worldConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &worldConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &worldConstants);
    ID3D11ShaderResourceView* bumpView = worldBumpTexture_.view();
    ID3D11ShaderResourceView* envView = worldEnvTexture_.view();
    ID3D11ShaderResourceView* cubeView = worldCubemapView_.Get();
    context_->PSSetShaderResources(1, 1, &bumpView);
    context_->PSSetShaderResources(2, 1, &envView);
    context_->PSSetShaderResources(5, 1, &cubeView);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    // The pvs clip, where it can be seen: with a draw list the pass draws
    // indexed, so the triangles the pvs hid are not rasterised at all. Without
    // one it draws the whole buffer, which is what it did before the clip
    // existed -- and `worldVisClipApplied_` says which of the two happened, so
    // a clip that silently stops being handed a list reads as off rather than
    // as working.
    // T11 diagnostic: the debug view is a property of THIS draw only. The
    // constants buffer is shared with the water and entity passes, so the
    // override is written for the world draw and the frame's own mode is
    // restored immediately after it -- otherwise a flat capture would also
    // flatten the water and the markers and the diagnosis would be about the
    // wrong pass.
    // N06 probe hook: the command line's debug view is a giant if/else chain in
    // main.cpp that MSVC refuses to grow (C1061 block nesting too deep), so the
    // two probe views are selected by environment instead. It is a diagnostic,
    // read once, and it only ever overrides a view the caller already asked for.
    static const int probeViewEnv = [] {
      const char* raw = std::getenv("TF2_NATIVE_WORLD_VIEW");
      return raw != nullptr ? std::atoi(raw) : 0;
    }();
    const int debugViewNow = probeViewEnv != 0 ? probeViewEnv : worldDebugView_;
    if (debugViewNow != 0 && frameConstantsValid) {
      WorldConstantsData debugConstants = frameConstants;
      // 1/2 are the flat/depth views and ride envFeatures.x (0 is the product
      // path); the albedo view rides envFeatures.y because x > 3.5 is already
      // claimed by the flat/depth block, and a mode 6 in x would be caught
      // there first -- measured: the first albedo capture was a depth frame.
      // T26 adds mode 4 = face id, which deliberately rides that same block at
      // 6.0 and is therefore a third member of it rather than a new sweep.
      debugConstants.envFeatures.x = debugViewNow == 2 ? 5.0f
        : debugViewNow == 3 ? 0.0f
        : debugViewNow == 4 ? 6.0f
        : debugViewNow == 5 ? 1.0f
        : debugViewNow == 6 ? 8.0f
        : debugViewNow == 7 ? 9.0f
        // N05 step 2: mode 10 is the magenta isolation view -- one flat opaque
        // colour, so "did this triangle paint this pixel" is a colour equality
        // rather than a difference from a background that other passes also fill.
        : debugViewNow == 10 ? 12.0f
        // N06 probe views: 11 rides 16.0 and 12 rides 17.0, both above the
        // magenta arm, and both are read in the shared pixel shader where the
        // albedo terms exist. They are diagnostics, not product modes.
        : debugViewNow == 11 ? 1.9f
        : debugViewNow == 12 ? 2.4f
        : debugViewNow == 13 ? 1.7f
        // N06 probe 4/5: 14 returns the composed colour the product path is
        // about to write (albedo * lighting, before fog), 15 returns the terms
        // that make it (diffuse, |normal|, lighting). Both ride values no other
        // arm claims (1.5-1.65, below the 1.65 lightmap probe).
        : debugViewNow == 14 ? 1.62f
        : debugViewNow == 15 ? 1.52f
        // N06 probe 6/7: the albedo's terms at one pixel (16) and the sample's
        // alpha next to the blend weight and the vertex colour (17).
        : debugViewNow == 16 ? 1.59f
        : debugViewNow == 17 ? 1.57f
        : debugViewNow == 18 ? 1.55f
        // Coverage mode (8) knowingly falls through to 4.0 so the world
        // never wears the sentinel; only the entity pass sits above it.
        // The id view (9) falls through for the same reason: the world is
        // background there, and a world pixel in an id colour would join a
        // per-entity mask it does not belong to.
        : 4.0f;
      debugConstants.envFeatures.y = debugViewNow == 3 ? 1.0f : 0.0f;
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &debugConstants, 0, 0);
    }
    // ---- T19: one draw per batch, each with its own atlas -----------------
    // A batch is a contiguous index range and the atlas it was laid out in, so
    // "which texture covers this triangle" is answered by the draw call rather
    // than by a 64-tile ceiling. The single-texture overload builds no batches
    // and no index buffer; it keeps the old one-texture path below.
    worldBatchDrawCalls_ = 0;
    worldBatchTexturedDrawCalls_ = 0;
    const bool batchesIndexed = worldIndexBuffer_ && worldIndexCount_ > 0 && !worldDrawBatches_.empty();
    worldBatchesIndexedAtDraw_ = batchesIndexed ? 1 : 0;
    worldIndexCountAtDraw_ = worldIndexCount_;
    if (batchesIndexed) {
      context_->IASetIndexBuffer(worldIndexBuffer_.Get(), DXGI_FORMAT_R32_UINT, 0);
      bool blendedStateSet = false;
      bool decalStateSet = false;
      int worldBatchOrdinal = 0;
      for (const auto& batch : worldDrawBatches_) {
        if (batch.indexCount == 0) continue;
        // T96 / T6.5: the blended and decal sub-batches switch device state.
        // Decals ($decal 1) draw after opaque and blended batches with a depth
        // bias and depth writes disabled so coplanar wall signs never z-fight.
        if (batch.alphaMode == 2) {
          if (flushSkyPasses()) {
            context_->IASetIndexBuffer(worldIndexBuffer_.Get(), DXGI_FORMAT_R32_UINT, 0);
          }
          context_->OMSetBlendState(worldAlphaBlendState_.Get(), nullptr, 0xffffffffu);
          if (worldDecalDepthStencilState_) {
            context_->OMSetDepthStencilState(worldDecalDepthStencilState_.Get(), 0);
            noteDepthState("world-decal:bias-nowrite");
          } else {
            context_->OMSetDepthStencilState(worldBlendedDepthStencilState_.Get(), 0);
          }
          if (worldDecalRasterizerState_) {
            context_->RSSetState(worldDecalRasterizerState_.Get());
          }
          decalStateSet = true;
          blendedStateSet = true;
        } else if (batch.alphaMode == 3) {
          // $additive world brushes (e.g. cp_gullywash glasswindow002c) draw
          // after opaque geometry and sky passes with depth writes off.
          if (flushSkyPasses()) {
            context_->IASetIndexBuffer(worldIndexBuffer_.Get(), DXGI_FORMAT_R32_UINT, 0);
          }
          context_->OMSetBlendState(
            mapAdditiveBlendState_ ? mapAdditiveBlendState_.Get() : worldAlphaBlendState_.Get(),
            nullptr, 0xffffffffu);
          context_->OMSetDepthStencilState(worldBlendedDepthStencilState_.Get(), 0);
          context_->RSSetState((batch.noCull || !worldBackfaceCull_)
            ? (worldTranslucentNoCullRasterizerState_ ? worldTranslucentNoCullRasterizerState_.Get() : worldNoCullRasterizerState_.Get())
            : (worldTranslucentRasterizerState_ ? worldTranslucentRasterizerState_.Get() : rasterizerState_.Get()));
          noteDepthState("world-additive:write-off");
          blendedStateSet = true;
        } else if (batch.alphaMode == 1) {
          // W-1 perf A/B: every opaque batch has written depth and the blended
          // ones are about to composite over it -- the sky belongs between
          // them, or a translucent surface would be over-painted by it.
          if (flushSkyPasses()) {
            context_->IASetIndexBuffer(worldIndexBuffer_.Get(), DXGI_FORMAT_R32_UINT, 0);
          }
          context_->OMSetBlendState(worldAlphaBlendState_.Get(), nullptr, 0xffffffffu);
          context_->OMSetDepthStencilState(worldBlendedDepthStencilState_.Get(), 0);
          context_->RSSetState((batch.noCull || !worldBackfaceCull_)
            ? (worldTranslucentNoCullRasterizerState_ ? worldTranslucentNoCullRasterizerState_.Get() : worldNoCullRasterizerState_.Get())
            : (worldTranslucentRasterizerState_ ? worldTranslucentRasterizerState_.Get() : rasterizerState_.Get()));
          noteDepthState("world-blended:write-off");
          blendedStateSet = true;
        } else {
          context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
          context_->RSSetState((batch.noCull || !worldBackfaceCull_)
            ? worldNoCullRasterizerState_.Get() : rasterizerState_.Get());
        }
        ID3D11ShaderResourceView* albedoView = batch.albedoView;
        bindSlot0(albedoView, "world-batch");
        // The second layer and its mask are per batch: a batch that holds no
        // blended tile has no blend atlas, and binding the previous batch's
        // would let a terrain tile bleed into a batch with no terrain.
        ID3D11ShaderResourceView* blendView = batch.blendView;
        ID3D11ShaderResourceView* blendModulateView = batch.modulateView;
        context_->PSSetShaderResources(6, 1, &blendView);
        context_->PSSetShaderResources(7, 1, &blendModulateView);
        // T27: the material's own normal maps and the detail layer. The detail
        // texture is the same for every batch (it is one forced resource, see
        // the member's comment); the two normal atlases are per batch.
        ID3D11ShaderResourceView* bumpAtlasView = batch.bumpView;
        ID3D11ShaderResourceView* bump2AtlasView = batch.bump2View;
        ID3D11ShaderResourceView* detailView = batch.detailView;
        context_->PSSetShaderResources(8, 1, &bumpAtlasView);
        context_->PSSetShaderResources(9, 1, &bump2AtlasView);
        context_->PSSetShaderResources(10, 1, &detailView);
        // The cross-pass question, measured where it can go wrong: a world
        // draw that happens while a weapon's albedo is the bound t0.
        if (isWeaponMaterialView(lastSlot0View_)) ++worldDrawsWithWeaponTexture_;
        // N05 step 3: the clip capture, bound for exactly this draw.
        //
        // The vertex shader is not touched: this geometry shader declares that
        // shader's own output struct as its input signature, copies every field
        // through, and streams position out to a buffer. The matrices, the
        // viewport and the constant block are the ones this frame already bound,
        // so a value read back is this draw's vertex stage and not a second
        // transform computed beside it.
        //
        // Bounded to the isolated draw on purpose. Under --world-triangle the
        // index buffer holds three indices, so exactly three vertices arrive and
        // the target (three clip quads) cannot overrun. On a batched draw with
        // more indices the stream output would silently stop at capacity, which
        // is a truncated sample being read as a whole one -- so the capture is
        // refused rather than truncated, and says so.
        bool clipCaptureBound = false;
        if (worldClipCaptureRequested_ && worldClipCaptureGeometryShader_ && worldClipCaptureBuffer_
            && worldIsolatedTriangle_ >= 0 && batch.indexCount == 3u) {
          worldClipCaptureAttempted_ = true;
          context_->GSSetShader(worldClipCaptureGeometryShader_.Get(), nullptr, 0);
          ID3D11Buffer* clipTargets[1] = { worldClipCaptureBuffer_.Get() };
          const UINT clipOffsets[1] = { 0u };
          context_->SOSetTargets(1, clipTargets, clipOffsets);
          clipCaptureBound = true;
        } else if (worldClipCaptureRequested_ && worldIsolatedTriangle_ < 0) {
          worldClipCaptureAttempted_ = true;
          worldClipCaptureFailure_ = "the clip capture needs --world-triangle: a batched draw "
            "would fill the three-vertex target and read back as a whole sample";
        }
        context_->DrawIndexed(batch.indexCount, batch.firstIndex, 0);
        // R1: this batch's OWN depth, beside the state it was drawn with. The alpha
        // mode is the batch's, read here rather than assumed, so "the blended batch
        // wrote nothing" is a reading and not a claim.
        if (!passDepthPrefix_.empty() && !capturePath_.empty()) {
          char passName[48];
          std::snprintf(passName, sizeof(passName), "20-world-batch%02d-alpha%d",
            worldBatchOrdinal, batch.alphaMode);
          capturePassDepth(passName);
        }
        ++worldBatchOrdinal;
        if (clipCaptureBound) {
          // Unbind before anything else can draw: the water, entity and viewmodel
          // passes follow this one and none of them has a geometry shader, so a
          // stream output target left bound would make every later draw in the
          // frame write into it (and, at three vertices, refuse the rest).
          ID3D11Buffer* noTargets[1] = { nullptr };
          context_->SOSetTargets(1, noTargets, nullptr);
          context_->GSSetShader(nullptr, nullptr, 0);
          // The read-back. CopyResource into the staging twin and map it once;
          // this runs only on a capture frame, and only around the isolated
          // draw, so a normal frame pays nothing for the channel existing.
          context_->CopyResource(worldClipCaptureReadback_.Get(), worldClipCaptureBuffer_.Get());
          D3D11_MAPPED_SUBRESOURCE clipMapped{};
          if (SUCCEEDED(context_->Map(worldClipCaptureReadback_.Get(), 0, D3D11_MAP_READ, 0, &clipMapped)) && clipMapped.pData) {
            const auto* clipQuads = static_cast<const float*>(clipMapped.pData);
            for (int v = 0; v < 12; ++v) worldClipCaptureVertex_[v] = clipQuads[v];
            context_->Unmap(worldClipCaptureReadback_.Get(), 0);
            // The index values and the viewport the draw used. Read off the
            // same draw rather than recomputed: an index buffer that disagreed
            // with the mapping the triangle table assumes is exactly the kind
            // of defect that would otherwise be attributed to the vertices.
            const std::uint32_t clipBase = worldIsolatedTriangle_ >= 0
              ? static_cast<std::uint32_t>(worldIsolatedTriangle_ * 3) : 0u;
            for (int j = 0; j < 3; ++j) worldClipCaptureIndex_[j] = clipBase + static_cast<std::uint32_t>(j);
            worldClipCaptureViewport_[0] = 0.0f;
            worldClipCaptureViewport_[1] = 0.0f;
            worldClipCaptureViewport_[2] = static_cast<float>(width_);
            worldClipCaptureViewport_[3] = static_cast<float>(height_);
            // A hash of the 64 bytes the vertex stage actually reads (the mvp)
            // plus the viewport, not of the whole 192-byte block: the other
            // blocks feed the pixel stage, and folding them in would let a
            // lighting edit look like a vertex-stage difference. FNV-1a, on the
            // frame's own constants -- the debug-view override that may have
            // re-uploaded them changes envFeatures only, which the VS never reads.
            const auto* clipMvpBytes = reinterpret_cast<const unsigned char*>(&frameConstants.mvp);
            unsigned int clipHash = 2166136261u;
            for (std::size_t b = 0; b < sizeof(frameConstants.mvp); ++b) {
              clipHash ^= clipMvpBytes[b];
              clipHash *= 16777619u;
            }
            for (int j = 0; j < 4; ++j) {
              const float extent = worldClipCaptureViewport_[j];
              const auto* extentBytes = reinterpret_cast<const unsigned char*>(&extent);
              for (std::size_t b = 0; b < sizeof(float); ++b) {
                clipHash ^= extentBytes[b];
                clipHash *= 16777619u;
              }
            }
            worldClipCaptureConstantsHash_ = clipHash;
            worldClipCaptureValid_ = true;
            worldClipCaptureFailure_ = "";
          } else {
            worldClipCaptureFailure_ = "Map refused the clip read-back buffer";
          }
        }
        ++worldBatchDrawCalls_;
        if (albedoView) ++worldBatchTexturedDrawCalls_;
      }
      flushSkyPasses();
      // Put the state back before the water and entity passes: an
      // OMSetBlendState is device state, not a per-draw argument.
      context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
      if (blendedStateSet) context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
      context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                              : worldNoCullRasterizerState_.Get());
      drawDynamicBrushPass();
      worldVisDrewIndexed_ = !worldDiagnosticIsolation_ && worldVisClipApplied_;
    capturePassDepth("30-world-done");
      ID3D11Buffer* noIndex = nullptr;
      context_->IASetIndexBuffer(noIndex, DXGI_FORMAT_R32_UINT, 0);
    } else {
      auto* worldView = worldTexture_.view() ? worldTexture_.view() : texture_.view();
      bindSlot0(worldView, "world-single");
      ID3D11ShaderResourceView* blendView = worldBlendTexture_.view();
      ID3D11ShaderResourceView* blendModulateView = worldBlendModulateTexture_.view();
      context_->PSSetShaderResources(6, 1, &blendView);
      context_->PSSetShaderResources(7, 1, &blendModulateView);
      if (isWeaponMaterialView(lastSlot0View_)) ++worldDrawsWithWeaponTexture_;
      context_->Draw(worldVertexCount_, 0);
      ++worldBatchDrawCalls_;
      flushSkyPasses();
      drawDynamicBrushPass();
    capturePassDepth("30-world-done");
    }
    if (worldDebugView_ != 0 && frameConstantsValid) {
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &frameConstants, 0, 0);
    }
  } else if (!worldDiagnosticIsolation_) {
    // W-1 perf A/B: this quad is painted OVER the sky, so the sky still has to
    // run first here -- exactly the order the whole pass used to have.
    flushSkyPasses();
    // T12: this placeholder is a full-screen textured quad, so a `none` frame
    // drawn through it is a picture of the map's display texture rather than
    // the background. The isolation switch skips it; the clear colour then is
    // the whole frame, which is exactly the control the region proof needs.
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(vertexShader_.Get(), nullptr, 0);
    context_->PSSetShader(pixelShader_.Get(), nullptr, 0);
    auto* view = texture_.view();
    context_->PSSetShaderResources(0, 1, &view);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->Draw(6, 0);
  }
  // W-1 perf A/B: a frame that reached here without any world draw (no world
  // vertex buffer at all) still owes its sky -- the old code drew it
  // unconditionally inside the constants block.
  flushSkyPasses();
  // The world pass is ordinal 1. The ViewModel pass takes the next ordinal after
  // the passes below, so "the weapon draws after the world" is a number the
  // runtime can print rather than a claim about the order of these statements.
  // T105: what the sky passes drew for THIS frame. Printed here, after the
  // draws, because the counts are written by the draws themselves -- the same
  // rule the box's own readings follow.
  if (!capturePath_.empty()) {
    std::printf("capture: sky drew=%d farplane=%d dedicated=%d sky3d_enabled=%d"
      " sky3d_present=%d sky3d_triangles=%d sky3d_drawn=%d cluster=%d\n",
      worldSkyDrewThisFrame_ ? 1 : 0, worldSkyFarPlane_ ? 1 : 0,
      worldSkyDedicatedShader_ ? 1 : 0, worldSky3d_.enabled ? 1 : 0,
      worldSky3d_.present ? 1 : 0, static_cast<int>(worldSky3dTriangleCount_),
      worldSky3dDrawnTriangles_, worldSky3d_.cluster);
  }
  viewModelWorldPassOrdinal_ = ++framePassOrdinal_;

  // ---- T2 (2026-10-14): the water surface, as its own pass ----------------
  // Drawn immediately after the world pass, over the same triangles, with its
  // own biased rasterizer state and its own texture at t0. It reuses the world's
  // vertex shader, input layout and constant buffer deliberately: the mvp and
  // the light direction the world pass just uploaded are the ones the water
  // should be drawn with, and a second copy of either would be a second thing
  // that could disagree.
  //
  // What this pass must NOT do is change what the world pass drew. It reads its
  // own vertex buffer and its own texture, and the only state it writes is its
  // own draw flag -- so `worldVisDrawnTriangles_` and `worldLightmappedVertexCount_`
  // are untouched by switching water on or off, which is the property that keeps
  // T1's VIS identity and this round's water switch independent.
  worldWaterDrewThisFrame_ = false;
  if (worldWaterEnabled_ && worldWaterVertexBuffer_ && worldWaterVertexCount_ > 0
      && worldVertexShader_ && worldPixelShader_ && worldInputLayout_
      && worldWaterRasterizerState_) {
    const UINT waterStride = sizeof(WorldVertex), waterOffset = 0;
    auto* waterBuffer = worldWaterVertexBuffer_.Get();
    auto* waterConstants = worldConstants_.Get();
    // No bump, no env texture and no cube: the water's own material decides
    // those, and leaving the world's bound would sample the map's textures with
    // the water's uv and call the result water.
    ID3D11ShaderResourceView* waterTexture = worldWaterTexture_.view();
    // T78: the material's normal map, or nothing. t1 stays at nullptr when the
    // material named none (see the neutral-constants block below, which also
    // clears the shader's bump flag so a null slot is never sampled as if it
    // were a normal).
    ID3D11ShaderResourceView* waterBump = worldWaterBumpBound_ ? worldWaterBumpTexture_.view() : nullptr;
    ID3D11ShaderResourceView* noBump = nullptr;
    ID3D11ShaderResourceView* noEnv = nullptr;
    ID3D11ShaderResourceView* noCube = nullptr;
    ID3D11ShaderResourceView* noLightmap = nullptr;
    context_->RSSetState(worldWaterRasterizerState_.Get());
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &waterBuffer, &waterStride, &waterOffset);
    context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &waterConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &waterConstants);
    context_->PSSetShaderResources(0, 1, &waterTexture);
    context_->PSSetShaderResources(1, 1, &waterBump);
    context_->PSSetShaderResources(2, 1, &noEnv);
    context_->PSSetShaderResources(3, 1, &noLightmap);
    context_->PSSetShaderResources(5, 1, &noCube);
    // T12: water carries the blend sentinel, so these are never sampled; the
    // bind is cleared so a stale terrain atlas cannot be read by a later pass
    // that forgets to set its own.
    context_->PSSetShaderResources(6, 1, &noBump);
    context_->PSSetShaderResources(7, 1, &noBump);
    context_->PSSetShaderResources(8, 1, &noBump);
    context_->PSSetShaderResources(9, 1, &noBump);
    context_->PSSetShaderResources(10, 1, &noBump);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    // T78: the water pass draws with the world's constant buffer, and two of its
    // fields state something about a LIGHTMAPPED WORLD FACE that a water surface
    // is not. Both are neutralised here, not in the shader, for the reason the
    // T62 entity block below records: the world pass has to keep reading these
    // fields as what they are.
    //
    // (1) AMBIENT. `lightmapFeatures.x` is the map's lightmap intensity, a
    // per-map compensation for faces whose pixels sample the atlas. A water
    // vertex carries lightUv = (-1,-1) -- WorldWaterVertex's own comment says
    // why -- so its pixels never reach that sample and would keep the intensity
    // as their ambient colour. On cp_snakewater_final1 (intensity 0.439) the
    // whole surface was multiplied by 0.439 before the directional term, which
    // turns any water colour into a dark band. 1.0 is the neutral ambient the
    // directional term then shapes.
    // (2) ENV. `envFeatures.x` is the world's env mode (0 none, 1 the 2D
    // approximation, 2 a real cube). This pass binds t2 and t5 to nullptr -- it
    // has no env map of its own -- so on a map that has one the water would
    // sample an unbound slot and lerp 22% of nothing into its colour. Zero is
    // the mode this pass is actually in.
    //
    // Written for THIS pass only and restored below: the buffer is shared with
    // the world pass that just drew, and a world frame that inherited a neutral
    // ambient would be a picture of a map with no lightmap on it.
    //
    // (3) BUMP. `lightmapFeatures.y` is the shader's "this surface has a normal
    // map at t1" flag. It is inherited from whichever world draw ran last, and
    // neither answer is this pass's: 0 would throw away the water material's own
    // normal map (the ripples the surface is supposed to have) and 1 with no
    // texture bound would tilt every normal by a null sample. The flag is
    // therefore written from what this pass actually bound, and the bind above
    // reads the same flag, so the shader cannot be told to sample a slot this
    // pass left empty.
    const float waterBumpFlag = worldWaterBumpBound_ ? 1.0f : 0.0f;
    const bool waterConstantsDiffer = frameConstantsValid
      && (settings_.daModelLighting || frameConstants.lightmapFeatures.x != 1.0f
          || frameConstants.lightmapFeatures.y != waterBumpFlag
          || frameConstants.envFeatures.x != 0.0f);
    if (waterConstantsDiffer) {
      WorldConstantsData waterOnlyConstants = frameConstants;
      waterOnlyConstants.lightmapFeatures.x = 1.0f;
      waterOnlyConstants.lightmapFeatures.y = waterBumpFlag;
      waterOnlyConstants.envFeatures.x = 0.0f;
      if (settings_.daModelLighting) waterOnlyConstants.lightmapFeatures.z = 3.0f;
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &waterOnlyConstants, 0, 0);
    }
    if (settings_.daModelLighting) {
      context_->OMSetBlendState(worldAlphaBlendState_.Get(), nullptr, 0xffffffffu);
      context_->OMSetDepthStencilState(worldBlendedDepthStencilState_.Get(), 0);
    }
    context_->Draw(worldWaterVertexCount_, 0);
    if (settings_.daModelLighting) {
      context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
      context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    }
    worldWaterDrewThisFrame_ = true;
  capturePassDepth("40-water");
    // The passes below must not inherit the water's bias or its texture. Same
    // T10 rule as the sky's restore: the diagnostic cull state survives.
    context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                            : worldNoCullRasterizerState_.Get());
    ID3D11ShaderResourceView* noWater = nullptr;
    context_->PSSetShaderResources(0, 1, &noWater);
    context_->PSSetShaderResources(1, 1, &noBump);
    context_->PSSetShaderResources(2, 1, &noEnv);
    context_->PSSetShaderResources(3, 1, &noLightmap);
    context_->PSSetShaderResources(5, 1, &noCube);
    if (waterConstantsDiffer) {
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &frameConstants, 0, 0);
    }
  }
  // The water surface is ordinal 2 and the entity markers 3, so that the
  // overlay slot number below is the contract ordinal (6) rather than
  // whichever ++ happens to come fourth in this function.
  ++framePassOrdinal_;

  if (!worldDiagnosticIsolation_ && entityMarkerVertexBuffer_ && entityMarkerVertexCount_ > 0
      && worldVertexShader_ && worldPixelShader_ && worldInputLayout_ && worldConstants_) {
    const UINT markerStride = sizeof(WorldVertex), markerOffset = 0;
    auto* markerBuffer = entityMarkerVertexBuffer_.Get();
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &markerBuffer, &markerStride, &markerOffset);
    context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
    auto* worldConstants = worldConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &worldConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &worldConstants);
    // T19: batch 0 is the atlas an untiled pass samples. The markers, the
    // projectiles, the entity instances and the legacy model path bind their
    // own view below where they have one; this is what they use when they do
    // not, and it is a world tile rather than the map's display texture.
    auto* worldView = worldAtlasTextures_.empty()
      ? (worldTexture_.view() ? worldTexture_.view() : texture_.view())
      : worldAtlasTextures_.front().view();
    context_->PSSetShaderResources(0, 1, &worldView);
    ID3D11ShaderResourceView* bumpView = worldBumpTexture_.view();
    ID3D11ShaderResourceView* envView = worldEnvTexture_.view();
    context_->PSSetShaderResources(1, 1, &bumpView);
    context_->PSSetShaderResources(2, 1, &envView);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    context_->Draw(entityMarkerVertexCount_, 0);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  }
  ++framePassOrdinal_;
  // T12: entity instances are content, not background; a diagnostic frame has
  // none of them, or the mask would include whatever model happened to be near
  // the camera.
  if (!worldDiagnosticIsolation_ && !entityModelDrawRanges_.empty() && entityModelInstanceBuffer_
      && (entityModelInstanceCount_ + mapStaticPropInstanceCount_) > 0
      && entityModelVertexShader_ && entityModelInputLayout_ && worldPixelShader_ && worldConstants_) {
    context_->IASetInputLayout(entityModelInputLayout_.Get());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(entityModelVertexShader_.Get(), nullptr, 0);
    auto* worldConstants = worldConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &worldConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &worldConstants);
    // T105: THIS pass is the one the model lighting block exists for -- entity
    // and prop instances, whose vertex shader hands the pixel shader a
    // world-space normal. b2, because b0 is the world block above and b1 is the
    // material proxy bound per range below.
    //
    // It is bound only here and unbound at the end of the pass, and that is
    // load-bearing rather than tidy: every other draw that uses this pixel
    // shader binds b0 alone, so a slot left set here would be read by the world
    // geometry of a later pass -- whose lightingParams.x is 1 -- and
    // --lighting basic would relight the lightmapped BSP through a block
    // computed for models.
    ID3D11Buffer* lightingBuffer = modelLightingConstants_.Get();
    context_->PSSetConstantBuffers(2, 1, &lightingBuffer);
    // T19: batch 0 is the atlas an untiled pass samples. The markers, the
    // projectiles, the entity instances and the legacy model path bind their
    // own view below where they have one; this is what they use when they do
    // not, and it is a world tile rather than the map's display texture.
    auto* worldView = worldAtlasTextures_.empty()
      ? (worldTexture_.view() ? worldTexture_.view() : texture_.view())
      : worldAtlasTextures_.front().view();
    context_->PSSetShaderResources(0, 1, &worldView);
    ID3D11ShaderResourceView* bumpView = worldBumpTexture_.view();
    ID3D11ShaderResourceView* envView = worldEnvTexture_.view();
    context_->PSSetShaderResources(1, 1, &bumpView);
    context_->PSSetShaderResources(2, 1, &envView);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    // t4 is the per-instance bone buffer. An unbound SRV would make a skinned
    // draw read garbage, so the slot is always set here, even when empty.
    auto* boneView = entityBoneView_.Get();
    context_->VSSetShaderResources(4, 1, &boneView);
    // T105/task-37 Half B: t12 is the de-duplicated leaf cube table the world
    // pixel shader reads when an instance's slot is not the sentinel. Bound
    // unconditionally, like t4 above, because a slot-bearing draw with no view
    // bound reads a resource it was never given -- the failure that looks like
    // a lighting bug and is really an unbound register. When leaf mode is off
    // the shader never reads it (the b2 branch is gated on lightingParams.x and
    // then on the slot), and an out-of-bounds read here is not reachable: the
    // slot is only written by setEntityModelInstances, which also fills it.
    auto* leafView = leafAmbientCubeView_.Get();
    context_->PSSetShaderResources(12, 1, &leafView);
    // LT-3: t13 is the diffuse-warp LUT, bound here for the entity and prop
    // draws this pass makes. Bound unconditionally like t12 above -- the shader
    // reads it only when lightingParams.z is set, and z is only set while the
    // view is resident, but a z-bearing draw with nothing bound would sample an
    // unset register, which is a wrong picture instead of a missing one.
    auto* lightWarpView = modelLightwarpLutView_.Get();
    context_->PSSetShaderResources(13, 1, &lightWarpView);
    auto* modelLights = modelWorldLightCount_ > 0 ? modelWorldLightView_.Get() : nullptr;
    context_->PSSetShaderResources(14, 1, &modelLights);
    auto* lightWarpSampler = lightwarpClampSampler_.Get();
    context_->PSSetSamplers(3, 1, &lightWarpSampler);
    auto* instanceBuffer = entityModelInstanceBuffer_.Get();
    // T62: this pass re-uploads the frame constants for ITS OWN draws, for two
    // reasons, and both live here so the pass has one upload site.
    //
    // (1) AMBIENT. `lightmapFeatures.x` is the map's lightmap intensity, a
    // per-map compensation for lightmapped WORLD faces. An entity vertex
    // writes lightUv = (-1,-1), so its pixels never reach the lightmap sample
    // and would keep that intensity as their ambient colour. On
    // koth_bagel_rc11 (intensity 0.386) every player body was multiplied by
    // 0.386 before the directional term and a BLU Pyro's suit landed at mean
    // luma 8/255 -- a black silhouette that was not a texture, mesh or bone
    // defect. 1.0 is the neutral ambient the directional term then shapes,
    // and it is written HERE rather than in the shader so the world pass keeps
    // reading `lightmapFeatures.x` as the factor it is.
    //
    // (2) T61 DIAGNOSTICS. The same flat/albedo/face-id views the world pass
    // has, applied to the entity pass. Without them the entity pixels can only
    // be read as the product's own shading, so a black body cannot be told
    // apart from a body whose albedo sample is black. Written for THIS pass
    // only and restored below, for the reason the world block records: the
    // constants buffer is shared, and a debug frame that also flattens the
    // world would be a picture of the wrong pass.
    const bool entityConstantsDiffer = frameConstantsValid
      && (worldDebugView_ != 0 || frameConstants.lightmapFeatures.x != 1.0f);
    WorldConstantsData entityConstants = frameConstants;
    if (entityConstantsDiffer) {
      entityConstants.lightmapFeatures.x = 1.0f;
      if (worldDebugView_ != 0) {
        entityConstants.envFeatures.x = worldDebugView_ == 2 ? 5.0f
          : worldDebugView_ == 3 ? 0.0f
          : worldDebugView_ == 4 ? 6.0f
          : worldDebugView_ == 5 ? 1.0f
          : worldDebugView_ == 6 ? 8.0f
          : worldDebugView_ == 7 ? 9.0f
          // T61.1: mode 9 (per-entity id) is 11.0, one step above the
          // coverage sentinel, because its arm tests x > 10.5.
          // D-21 Step 28: the prop-id view (kWorldDebugViewPropId) is the same
          // arm -- the entity pass hands it a colour that IS the id -- while the
          // world pass keeps the flat arm (4.0) so no world pixel can decode as
          // a prop id. The renderer narrows the instance set to mapStaticProp
          // and writes the ids in native_renderer_entity.cpp.
          : worldDebugView_ == 8 ? 10.0f
          : (worldDebugView_ == 9 || worldDebugView_ == kWorldDebugViewPropId) ? 11.0f : 4.0f;
        entityConstants.envFeatures.y = worldDebugView_ == 3 ? 1.0f : 0.0f;
      }
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &entityConstants, 0, 0);
    }
    // R1b: the depth the entity pass starts from, so the first drawn range is
    // measured against the world pass rather than against nothing.
    captureRangeDepth("entity-start", -1, -1, -1);
    int entityRangeOrdinal = 0;
    unsigned skyPropRanges = 0;
    const bool drawSkyProps = sky3dConstantsValid && worldDebugView_ == 0;
    ID3D11Buffer* proxyBuffer = worldMaterialProxyConstants_.Get();
    if (proxyBuffer) {
      context_->PSSetConstantBuffers(1, 1, &proxyBuffer);
    }
    ID3D11RasterizerState* boundRs = nullptr;
    ID3D11BlendState* boundBlend = reinterpret_cast<ID3D11BlendState*>(static_cast<std::uintptr_t>(1));
    ID3D11DepthStencilState* boundDepth = nullptr;
    ID3D11ShaderResourceView* boundTex0 = reinterpret_cast<ID3D11ShaderResourceView*>(static_cast<std::uintptr_t>(1));
    ID3D11ShaderResourceView* boundTex11 = reinterpret_cast<ID3D11ShaderResourceView*>(static_cast<std::uintptr_t>(1));
    ID3D11Buffer* boundVb = nullptr;
    UINT boundVbOffset = (std::numeric_limits<UINT>::max)();
    ID3D11Buffer* boundIb = reinterpret_cast<ID3D11Buffer*>(static_cast<std::uintptr_t>(1));
    bool hasProxyConstants = false;
    ModelMaterialProxyConstantsData lastProxyConstants{};
    for (int pass = drawSkyProps ? 0 : 2; pass < 4; ++pass) {
    const bool skybox = pass < 2;
    const int blended = pass % 2;
    if (pass == 0 || (pass == 2 && drawSkyProps)) {
      const auto& constants = skybox ? sky3dConstants : entityConstants;
      context_->RSSetViewports(1, skybox ? &skyViewport : &viewport);
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &constants, 0, 0);
    }
    for (const auto& range : entityModelDrawRanges_) {
      if (range.skybox != skybox) continue;
      if (range.translucent != (blended != 0)) continue;
      if (!range.vertexBuffer || range.vertexCount < 3 || range.instanceCount == 0) continue;
      // Entity meshes have their own material domain. Binding the world atlas
      // when that material is missing paints characters with unrelated map
      // tiles and makes a resource failure look like a valid draw.
      if (!range.textureView) continue;
      // R1b negative control: drop one drawn range on purpose to show the
      // footprint follows the DRAW and not the tick. It changes the picture by
      // design; it is a control, never a mode. N17: the gate reads the skip index
      // alone -- requiring the depth prefix too meant a skip-only run silently
      // rendered the unchanged frame, which is a control that cannot fail.
      // N17 item 1: the per-range account the window was missing. Guarded by an
      // environment variable (the same way TF2_NATIVE_TRACE is armed) so a normal
      // run prints nothing; with TF2_NATIVE_RANGE_LIST=1 each numbered range names
      // its model, run window and material, and a skip index can be checked
      // against the geometry instead of being believed.
      static const bool rangeListDump = std::getenv("TF2_NATIVE_RANGE_LIST") != nullptr;
      if (rangeListDump) {
        std::printf("range: ordinal=%d blended=%d slot=%u body=%u key=%s vertexStart=%u vertexCount=%u instanceStart=%u instanceCount=%u translucent=%d textured=%d dbg=%d\n",
          entityRangeOrdinal, blended, range.materialSlot, range.body,
          range.cacheKey.empty() ? "(unknown)" : range.cacheKey.c_str(),
          range.vertexStart, range.vertexCount, range.instanceStart, range.instanceCount,
          range.translucent ? 1 : 0, 1, worldDebugView_);
      }
      if (rangeDepthSkipIndex_ >= 0 && entityRangeOrdinal == rangeDepthSkipIndex_) {
        // R1b: name what is being dropped. "skip 97" is not a finding; the model,
        // the material run and the vertex window are. Printed once per frame,
        // and only when a skip is armed.
        std::printf("range-skip: ordinal=%d blended=%d slot=%u body=%u key=%s vertexStart=%u vertexCount=%u instanceStart=%u instanceCount=%u translucent=%d dbg=%d\n",
          entityRangeOrdinal, blended, range.materialSlot, range.body,
          range.cacheKey.empty() ? "(unknown)" : range.cacheKey.c_str(),
          range.vertexStart, range.vertexCount, range.instanceStart, range.instanceCount,
          range.translucent ? 1 : 0, worldDebugView_);
        ++entityRangeOrdinal;
        continue;
      }
      ID3D11RasterizerState* wantRs = range.noCull ? worldNoCullRasterizerState_.Get() : rasterizerState_.Get();
      if (wantRs != boundRs) {
        context_->RSSetState(wantRs);
        boundRs = wantRs;
      }
      ID3D11BlendState* materialBlend = range.translucent ? worldAlphaBlendState_.Get() : nullptr;
      if (!range.cloaked && (range.materialFlags & 64u) != 0u) materialBlend = mapAdditiveBlendState_.Get();
      if (!range.cloaked && (range.materialFlags & 1024u) != 0u) materialBlend = (range.materialFlags & 2048u) != 0u
        ? mapModulate2xBlendState_.Get() : mapModulateBlendState_.Get();
      if (materialBlend != boundBlend) {
        context_->OMSetBlendState(materialBlend, nullptr, 0xffffffffu);
        boundBlend = materialBlend;
      }
      ID3D11DepthStencilState* wantDepth = range.translucent
        ? worldBlendedDepthStencilState_.Get() : depthStencilState_.Get();
      if (wantDepth != boundDepth) {
        context_->OMSetDepthStencilState(wantDepth, 0);
        boundDepth = wantDepth;
        noteDepthState(range.translucent ? "entity-blended:write-off" : "entity:write-all");
      }
      auto* rangeView = range.textureView;
      if (rangeView != boundTex0) {
        context_->PSSetShaderResources(0, 1, &rangeView);
        boundTex0 = rangeView;
      }
      auto* secondView = range.secondTextureView;
      if (secondView != boundTex11) {
        context_->PSSetShaderResources(11, 1, &secondView);
        boundTex11 = secondView;
      }
      ModelMaterialProxyConstantsData proxyConstants{};
      proxyConstants.texture2Scroll = DirectX::XMFLOAT4(range.proxyScrollU,
        range.proxyScrollV, range.proxy.color2[0], range.proxy.color2[1]);
      proxyConstants.color = DirectX::XMFLOAT4(range.proxyColor,
        range.proxyColor, range.proxyColor, range.proxy.color2[2]);
      proxyConstants.flags = DirectX::XMFLOAT4(
        range.proxy.textureScroll ? 1.0f : 0.0f,
        range.proxy.sineColor ? 1.0f : 0.0f, range.cloaked ? 1.0f : 0.0f, skybox ? 1.0f : 0.0f);
      if (proxyBuffer && (!hasProxyConstants
          || std::memcmp(&proxyConstants, &lastProxyConstants, sizeof(proxyConstants)) != 0)) {
        context_->UpdateSubresource(proxyBuffer, 0, nullptr, &proxyConstants, 0, 0);
        lastProxyConstants = proxyConstants;
        hasProxyConstants = true;
      }
      {
        constexpr UINT strides[] = {sizeof(EntityModelGpuVertex), sizeof(EntityModelInstanceGpu)};
        const UINT vbOffset = range.indexBuffer ? 0u : range.vertexStart * strides[0];
        if (range.vertexBuffer != boundVb || vbOffset != boundVbOffset) {
          ID3D11Buffer* buffers[] = {range.vertexBuffer, instanceBuffer};
          const UINT offsets[] = {vbOffset, 0u};
          context_->IASetVertexBuffers(0, 2, buffers, strides, offsets);
          boundVb = range.vertexBuffer;
          boundVbOffset = vbOffset;
        }
        if (range.indexBuffer) {
          if (range.indexBuffer != boundIb) {
            context_->IASetIndexBuffer(range.indexBuffer, DXGI_FORMAT_R32_UINT, 0);
            boundIb = range.indexBuffer;
          }
          context_->DrawIndexedInstanced(range.vertexCount, range.instanceCount,
            range.vertexStart, 0, range.instanceStart);
        } else {
          context_->DrawInstanced(range.vertexCount, range.instanceCount, 0, range.instanceStart);
        }
      }
      if (skybox) ++skyPropRanges;
      // R1b: this range's own depth, read after it drew and named by the same
      // ordinal the skip control counts, so a control run can name the range it
      // removed.
      captureRangeDepth("draw", entityRangeOrdinal, blended,
        static_cast<int>(range.materialSlot));
      ++entityRangeOrdinal;
    }
    }
    if (skyPropRanges > 0 && std::getenv("TF2_NATIVE_TRACE")) {
      static UINT lastLoggedSkyPropRanges[2] = {0u, 0u};
      const std::size_t slot = paneIndex < 2u ? paneIndex : 0u;
      if (lastLoggedSkyPropRanges[slot] != skyPropRanges) {
        lastLoggedSkyPropRanges[slot] = skyPropRanges;
        std::printf("sky3d: staticPropDrawRanges=%u pane=%u\n", skyPropRanges, paneIndex);
      }
    }
    context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
    context_->RSSetState(rasterizerState_.Get());
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    noteDepthState("entity-restore:write-all");
    // R1: whatever the entity passes left. The occluder class M2b could only name
    // as {static prop, map model} shows up here as depth it actually wrote.
    capturePassDepth("50-entities");
    // T105: unbind the model lighting slot, so the passes that follow and bind
    // b0 alone cannot inherit it (see the note where it was bound).
    ID3D11Buffer* noLighting = nullptr;
    context_->PSSetConstantBuffers(2, 1, &noLighting);
    context_->PSSetConstantBuffers(1, 1, &noMaterialProxy);
    // Same reasoning for the leaf cube table at t12: leaving it bound would let
    // a later pass inherit a table it never asked for, and the register's
    // contents are per-frame instance data rather than a world texture.
    ID3D11ShaderResourceView* noLeafView = nullptr;
    context_->PSSetShaderResources(12, 1, &noLeafView);
    if (entityConstantsDiffer) {
      context_->UpdateSubresource(worldConstants_.Get(), 0, nullptr, &frameConstants, 0, 0);
    }
  }
  ++framePassOrdinal_;
  // ---- T52: THE OVERLAY PASS ----------------------------------------------
  // Contract ordinal 6: after the entity meshes it outlines and after the
  // projectile-track pass, before the ViewModel pass, which CLEARS the depth
  // buffer. Drawing it after the ViewModel would either punch the weapon
  // through the silhouette or need a second depth clear, and both are worse
  // than drawing it where the scene depth is still the frame depth -- which is
  // why the body is defined here and the CALL sits 200 lines below.
  overlayPassReading_ = OverlayPassReading{};
  // Defined here, CALLED as pass 6 (after the projectile-track pass). The
  // ordinal is taken with the ++ inside the lambda, so moving the call moves
  // the number: the mutation that draws it after the ViewModel cannot keep
  // reading 6.
  const auto drawOverlayPass = [&]() {
    overlayPassReading_.stageOrdinal = ++framePassOrdinal_;
    const bool anyEnabled = overlayLists_[0].enabled || overlayLists_[1].enabled;
    overlayPassReading_.enabled = anyEnabled;
    if (!worldDiagnosticIsolation_) {
      const auto drawList = [&](std::size_t slot) -> bool {
        OverlayDrawList& list = overlayLists_[slot];
        if (!list.enabled) return false;
        overlayPassReading_.depth = list.depth;
        const bool xraySlot = list.depth == OverlayDepthMode::XRay;
        overlayPassReading_.depthTestEnabled = xraySlot
          ? overlayXRayDepthTestEnabled_ : overlayDepthTestedDepthTestEnabled_;
        overlayPassReading_.depthWriteEnabled = xraySlot
          ? overlayXRayDepthWriteEnabled_ : overlayDepthTestedDepthWriteEnabled_;
        const DirectX::XMMATRIX mvpForOverlay = DirectX::XMLoadFloat4x4(&frameConstants.mvp);
        const bool hasSilhouettes = overlayInstanceBuffer_ && overlayInstanceCount_ > 0
          && !overlayDrawRanges_.empty() && overlayVertexShader_ && overlayPixelShader_
          && entityModelInputLayout_ && overlayConstants_ && worldPixelShader_;
        const bool hasLines = overlayLineBuffer_ && overlayLineVertexCountByDepth_[slot] > 0
          && overlayLineVertexShader_ && overlayLineInputLayout_ && overlayConstants_;
        if (!hasSilhouettes && !hasLines) return false;
        if (!overlayConstants_) return false;
        // The frame's own mvp: the overlay is aligned with the world it is drawn
        // over, so it must be the SAME camera. Re-deriving it here would let the
        // two disagree the first time the camera code changes.
        if (!frameConstantsValid) return false;
        struct OverlayConstantsData {
          DirectX::XMFLOAT4X4 mvp;
          DirectX::XMFLOAT4 cameraPositionAndExpand;
          DirectX::XMFLOAT4 mode;
        } overlayConstants{};
        overlayConstants.mvp = frameConstants.mvp;
        overlayConstants.cameraPositionAndExpand = DirectX::XMFLOAT4(
          frameEye_[0], frameEye_[1], frameEye_[2], kOverlaySilhouetteExpandPixels);
        overlayConstants.mode = DirectX::XMFLOAT4(1.0f,
          2.0f / static_cast<float>(paneWidth), 2.0f / static_cast<float>(paneHeight), 0.0f);
        context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &overlayConstants, 0, 0);
        // Its own rasterizer and depth state, so the world's cull and depth
        // settings cannot leak in and the overlay's cannot leak out.
        context_->RSSetState(overlayRasterizerState_.Get());
        ID3D11DepthStencilState* boundDepthState = list.depth == OverlayDepthMode::XRay
          ? overlayXRayDepthState_.Get() : overlayDepthTestedState_.Get();
        context_->OMSetDepthStencilState(boundDepthState, 0);
        noteDepthState("overlay:own");
        overlayPassReading_.stateBoundDepthTest =
          (boundDepthState == overlayXRayDepthState_.Get())
          ? (overlayXRayDepthTestEnabled_ ? 1 : 0)
          : (overlayDepthTestedDepthTestEnabled_ ? 1 : 0);
        context_->PSSetShader(overlayPixelShader_.Get(), nullptr, 0);
        context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
        ID3D11ShaderResourceView* noTexture = nullptr;
        context_->PSSetShaderResources(0, 1, &noTexture);
        ID3D11ShaderResourceView* noBump = nullptr;
        context_->PSSetShaderResources(1, 1, &noBump);
        context_->PSSetShaderResources(2, 1, &noBump);
        context_->PSSetShaderResources(3, 1, &noBump);
        context_->PSSetShaderResources(5, 1, &noBump);
        auto* overlayConstantsBuffer = overlayConstants_.Get();
        context_->PSSetConstantBuffers(0, 1, &overlayConstantsBuffer);
        context_->VSSetConstantBuffers(0, 1, &overlayConstantsBuffer);
        if (hasSilhouettes) {
          context_->IASetInputLayout(entityModelInputLayout_.Get());
          context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
          context_->VSSetShader(overlayVertexShader_.Get(), nullptr, 0);
          // The pass shares the entity pass's bone buffer: a silhouette must
          // follow the pose its mesh was drawn in, not the bind pose.
          auto* boneView = entityBoneView_.Get();
          context_->VSSetShaderResources(4, 1, &boneView);
          auto* instanceBuffer = overlayInstanceBuffer_.Get();
          // Mark the original coverage, then draw the expanded mesh outside it.
          // Each pane and depth mode starts with an empty stencil mask.
          const std::size_t depthIndex = xraySlot ? 0u : 1u;
          context_->ClearDepthStencilView(depthStencilView_.Get(), D3D11_CLEAR_STENCIL, 1.0f, 0);
          overlayConstants.mode.x = 0.0f;
          context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &overlayConstants, 0, 0);
          context_->OMSetDepthStencilState(overlayOutlineMaskState_[depthIndex].Get(), kOutlineStencilBit);
          context_->PSSetShader(nullptr, nullptr, 0);
          for (const auto& range : overlayDrawRanges_) {
            if (range.depth != list.depth || !range.vertexBuffer
                || range.vertexCount < 3 || range.instanceCount == 0) continue;
            drawModelRange(context_.Get(), range.vertexBuffer, instanceBuffer, range.indexBuffer,
              0, range.vertexCount, range.instanceStart, range.instanceCount);
            ++overlayPassReading_.drawCalls;
          }
          overlayConstants.mode.x = 1.0f;
          context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &overlayConstants, 0, 0);
          context_->PSSetShader(overlayPixelShader_.Get(), nullptr, 0);
          context_->OMSetDepthStencilState(overlayOutlineEdgeState_[depthIndex].Get(), 0);
          // One item per frame gets the vertex-level box: 12000 vertices through a
          // matrix is not something to repeat for every silhouette.
          bool vertexBoxDone = false;
          for (const auto& range : overlayDrawRanges_) {
            if (range.depth != list.depth) continue;
            if (!range.vertexBuffer || range.vertexCount < 3 || range.instanceCount == 0) continue;
            drawModelRange(context_.Get(), range.vertexBuffer, instanceBuffer, range.indexBuffer,
              0, range.vertexCount, range.instanceStart, range.instanceCount);
            ++overlayPassReading_.silhouettes;
            ++overlayPassReading_.drawCalls;
            // Publish where each drawn silhouette lands, so a gate can ask about
            // THAT player's region instead of the whole frame. The box is the
            // projection of the instance's own world-space extent through the SAME
            // mvp the shader was handed; a second projection rule here would be a
            // second answer to "where is this entity on screen".
            for (UINT index = range.instanceStart; index < range.instanceStart + range.instanceCount; ++index) {
              if (index >= overlayInstanceCount_) break;
              const auto& instance = overlayInstances_[index];
              OverlayItemReading reading;
              reading.entityIndex = instance.entityIndex;
              reading.team = instance.team;
              reading.depthMode = list.depth;
              reading.meshKeyHash = instance.meshKeyHash;
              reading.meshVertexCount = instance.meshVertexCount;
              reading.skinned = instance.skinned;
              reading.rangeVertexCount = range.vertexCount;
              reading.rangeInstanceCount = range.instanceCount;
              for (int axis = 0; axis < 3; ++axis) {
                reading.meshBoundsMin[axis] = instance.meshBoundsMin[axis];
                reading.meshBoundsMax[axis] = instance.meshBoundsMax[axis];
              }
              // Where this instance's ORIGIN lands on screen, through the same mvp.
              // If the box centre tracks this but the box is squashed, the extent is
              // wrong; if both are offset from the painted blob, the placement is.
              {
                const DirectX::XMVECTOR originPoint = DirectX::XMVectorSet(
                  instance.origin[0], instance.origin[1], instance.origin[2], 1.0f);
                const DirectX::XMVECTOR originClip = DirectX::XMVector4Transform(originPoint, mvpForOverlay);
                const float originW = DirectX::XMVectorGetW(originClip);
                if (originW > 1.0e-4f) {
                  reading.originX = static_cast<int>(
                    (DirectX::XMVectorGetX(originClip) / originW * 0.5f + 0.5f) * static_cast<float>(width_));
                  reading.originY = static_cast<int>(
                    (0.5f - DirectX::XMVectorGetY(originClip) / originW * 0.5f) * static_cast<float>(height_));
                }
              }
              // The extent in the renderer's normalised box: a player model is
              // about 40 map units across and 72 tall (the Source player hull),
              // converted with the frame's own scale factors rather than a
              // constant, so a different map cannot silently change what "the
              // region this player covers" means.
              // The box is THIS mesh's own extent, transformed by THIS instance's
              // rows and projected with the same mvp the shader was handed. The
              // constant hull it replaces projected to under two pixels on this
              // map, so every item read x0==x1 and the region assertions could not
              // be evaluated at all -- a correct silhouette inside a one-pixel box.
              const float legacyHalfX = 20.0f * worldHorizontalScale_;
              const float legacyHalfZ = 36.0f * worldHorizontalScale_;
              const DirectX::XMVECTOR legacyCenter = DirectX::XMVectorSet(instance.origin[0], instance.origin[1], instance.origin[2], 1.0f);
              float minX = 1.0f, minY = 1.0f, maxX = -1.0f, maxY = -1.0f;
              float nearest = 1.0f;
              bool projected = false;
              for (int axis = 0; axis < 3; ++axis) {
                reading.worldExtent[axis] = instance.worldMin[axis];
                reading.worldExtent[axis + 3] = instance.worldMax[axis];
              }
              const float* boxMin = instance.worldMin;
              const float* boxMax = instance.worldMax;
              for (int corner = 0; corner < 8; ++corner) {
                const DirectX::XMVECTOR world = DirectX::XMVectorSet(
                  (corner & 1) ? boxMax[0] : boxMin[0],
                  (corner & 4) ? boxMax[1] : boxMin[1],
                  (corner & 2) ? boxMax[2] : boxMin[2], 1.0f);
                const DirectX::XMVECTOR clip = DirectX::XMVector4Transform(world, mvpForOverlay);
                const float w = DirectX::XMVectorGetW(clip);
                if (corner == 0 || w < reading.cornerWMin) reading.cornerWMin = w;
                if (corner == 0 || w > reading.cornerWMax) reading.cornerWMax = w;
                if (!(w > 1.0e-4f)) continue;
                ++reading.cornersProjected;
                projected = true;
                const float ndcX = DirectX::XMVectorGetX(clip) / w;
                const float ndcY = DirectX::XMVectorGetY(clip) / w;
                const float ndcZ = DirectX::XMVectorGetZ(clip) / w;
                minX = std::min(minX, ndcX); maxX = std::max(maxX, ndcX);
                minY = std::min(minY, ndcY); maxY = std::max(maxY, ndcY);
                nearest = std::min(nearest, ndcZ);
              }
              // The box the OLD constant hull gives for the same silhouette, in
              // the same units, so ONE trace line carries both. If the two
              // disagree the reader can see which one covers the pixels the pass
              // drew, and nobody can mistake "the box was fixed" for "the
              // assertion was relaxed".
              {
                float legacyMinX = 1.0f, legacyMinY = 1.0f, legacyMaxX = -1.0f, legacyMaxY = -1.0f;
                for (int corner = 0; corner < 8; ++corner) {
                  const float sx = (corner & 1) ? legacyHalfX : -legacyHalfX;
                  const float sz = (corner & 2) ? legacyHalfZ : -legacyHalfZ;
                  const float sy = (corner & 4) ? legacyHalfX : -legacyHalfX;
                  const DirectX::XMVECTOR world = DirectX::XMVectorAdd(legacyCenter,
                    DirectX::XMVectorSet(sx, sy, sz, 0.0f));
                  const DirectX::XMVECTOR clip = DirectX::XMVector4Transform(world, mvpForOverlay);
                  const float w = DirectX::XMVectorGetW(clip);
                  if (!(w > 1.0e-4f)) continue;
                  const float ndcX = DirectX::XMVectorGetX(clip) / w;
                  const float ndcY = DirectX::XMVectorGetY(clip) / w;
                  legacyMinX = std::min(legacyMinX, ndcX); legacyMaxX = std::max(legacyMaxX, ndcX);
                  legacyMinY = std::min(legacyMinY, ndcY); legacyMaxY = std::max(legacyMaxY, ndcY);
                }
                reading.legacyX0 = static_cast<int>((legacyMinX * 0.5f + 0.5f) * static_cast<float>(width_));
                reading.legacyX1 = static_cast<int>((legacyMaxX * 0.5f + 0.5f) * static_cast<float>(width_));
                reading.legacyY0 = static_cast<int>((0.5f - legacyMaxY * 0.5f) * static_cast<float>(height_));
                reading.legacyY1 = static_cast<int>((0.5f - legacyMinY * 0.5f) * static_cast<float>(height_));
              }
              // T52 (2026-10-23): which box the REGION comes from. The pass draws the
              // class mesh's triangles; the AABB it used to publish is the sampler's hull
              // for the entity. Measured on the reference recording they differ by a 1-6 px
              // fringe of painted pixels outside the box, i.e. the assertion's ruler was
              // the wrong object. When the switch is on, every silhouette publishes the
              // projection of ITS OWN vertices (through the same rows and the same mvp the
              // shader was handed), and the AABB box is kept beside it for attribution.
              // Skinned instances are excluded on purpose: the CPU has the BIND positions,
              // so projecting them would publish a box for a pose nobody draws. Those
              // items fall back to the AABB and are counted as extent=2, which the gate
              // reads as "the region is not the drawn extent" instead of trusting it.
              // §25.7 Option A: project the mesh's bind-pose vertices for skinned
              // silhouettes as well as unskinned ones. Accuracy boundary: GPU
              // bone skinning is not evaluated on CPU here, so extreme crouch or
              // jump poses can shift a few pixels relative to the bind-pose hull.
              const bool wantVertexBox = overlayVertexExtent_
                && instance.vertexPositions && instance.vertexPositionCount > 0;
              if ((wantVertexBox || (!vertexBoxDone && instance.vertexPositions))
                  && instance.vertexPositionCount > 0) {
                if (!wantVertexBox) vertexBoxDone = true;
                float vMinX = 1.0e30f, vMinY = 1.0e30f, vMaxX = -1.0e30f, vMaxY = -1.0e30f;
                std::uint32_t inFront = 0;
                for (std::uint32_t vertex = 0; vertex < instance.vertexPositionCount; ++vertex) {
                  const float* position = instance.vertexPositions + vertex * 3;
                  float world[3] = {0.0f, 0.0f, 0.0f};
                  for (int axis = 0; axis < 3; ++axis) {
                    const float* row = instance.rows + axis * 4;
                    world[axis] = row[0] * position[0] + row[1] * position[1]
                      + row[2] * position[2] + row[3];
                  }
                  const DirectX::XMVECTOR clip = DirectX::XMVector4Transform(
                    DirectX::XMVectorSet(world[0], world[1], world[2], 1.0f), mvpForOverlay);
                  const float w = DirectX::XMVectorGetW(clip);
                  if (!(w > 1.0e-4f)) continue;
                  ++inFront;
                  vMinX = std::min(vMinX, DirectX::XMVectorGetX(clip) / w);
                  vMaxX = std::max(vMaxX, DirectX::XMVectorGetX(clip) / w);
                  vMinY = std::min(vMinY, DirectX::XMVectorGetY(clip) / w);
                  vMaxY = std::max(vMaxY, DirectX::XMVectorGetY(clip) / w);
                }
                reading.vertexCountProjected = inFront;
                if (inFront > 0) {
                  reading.vertexX0 = static_cast<int>((vMinX * 0.5f + 0.5f) * static_cast<float>(width_));
                  reading.vertexX1 = static_cast<int>((vMaxX * 0.5f + 0.5f) * static_cast<float>(width_));
                  reading.vertexY0 = static_cast<int>((0.5f - vMaxY * 0.5f) * static_cast<float>(height_));
                  reading.vertexY1 = static_cast<int>((0.5f - vMinY * 0.5f) * static_cast<float>(height_));
                }
              }
              reading.ndcWidth = maxX - minX;
              reading.ndcHeight = maxY - minY;
              if (projected) {
                reading.aabbX0 = static_cast<int>((minX * 0.5f + 0.5f) * static_cast<float>(width_));
                reading.aabbX1 = static_cast<int>((maxX * 0.5f + 0.5f) * static_cast<float>(width_));
                reading.aabbY0 = static_cast<int>((0.5f - maxY * 0.5f) * static_cast<float>(height_));
                reading.aabbY1 = static_cast<int>((0.5f - minY * 0.5f) * static_cast<float>(height_));
                reading.x0 = reading.aabbX0;
                reading.x1 = reading.aabbX1;
                reading.y0 = reading.aabbY0;
                reading.y1 = reading.aabbY1;
                reading.extentSource = 0;
                if (wantVertexBox) {
                  if (reading.vertexCountProjected > 0) {
                    reading.x0 = reading.vertexX0;
                    reading.x1 = reading.vertexX1;
                    reading.y0 = reading.vertexY0;
                    reading.y1 = reading.vertexY1;
                    reading.extentSource = 1;
                  } else {
                    // Asked for the drawn extent and got nothing in front of the eye: say
                    // so, and keep the AABB box. A silent fallback here would be a region
                    // that claims to be the drawn one and is not.
                    reading.extentSource = 2;
                  }
                }
                reading.depth = nearest;
                // The shell's overhang, in the unit the shader now works in: PIXELS.
                // It used to be derived (constant x model scale / world-per-pixel); it
                // is now simply the constant, because the expansion itself is applied
                // in clip space where a pixel is a pixel. Published rather than assumed
                // so the gate's tolerance is read from the product, never guessed -- and
                // so that a future change to the constant moves the gate too.
                reading.expandPixels = kOverlaySilhouetteExpandPixels;
                reading.onScreen = reading.x1 >= 0 && reading.y1 >= 0
                  && reading.x0 < static_cast<int>(width_) && reading.y0 < static_cast<int>(height_);
                if (reading.onScreen) {
                  reading.x0 = std::clamp(reading.x0, 0, static_cast<int>(width_) - 1);
                  reading.x1 = std::clamp(reading.x1, 0, static_cast<int>(width_) - 1);
                  reading.y0 = std::clamp(reading.y0, 0, static_cast<int>(height_) - 1);
                  reading.y1 = std::clamp(reading.y1, 0, static_cast<int>(height_) - 1);
                }
              }
              overlayPassReading_.items.push_back(reading);
            }

          }
          context_->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
          overlayPassReading_.vertexCount += entityModelVertexCount_;
        }
        if (hasLines) {
          context_->OMSetDepthStencilState(boundDepthState, 0);
          const UINT lineStride = sizeof(WorldVertex), lineOffset = 0;
          auto* lineBuffer = overlayLineBuffer_.Get();
          context_->IASetInputLayout(overlayLineInputLayout_.Get());
          context_->IASetVertexBuffers(0, 1, &lineBuffer, &lineStride, &lineOffset);
          context_->VSSetShader(overlayLineVertexShader_.Get(), nullptr, 0);
          context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
          context_->Draw(overlayLineVertexCountByDepth_[slot], overlayLineStartByDepth_[slot]);
          ++overlayPassReading_.drawCalls;
          overlayPassReading_.vertexCount += overlayLineVertexCountByDepth_[slot];
          overlayPassReading_.lines += overlayLineVertexCountByDepth_[slot] / 2u;
          context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        }
        return true;
      };
      const bool drewXRay = drawList(0);
      const bool drewTested = drawList(1);
      overlayPassReading_.drewThisFrame = drewXRay || drewTested;
      // The restore that makes "the overlay changed nothing else" mechanical
      // rather than careful: both states the world pass uses are put back here,
      // whatever the overlay did.
      context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
      noteDepthState("overlay-restore:write-all");
      context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                              : worldNoCullRasterizerState_.Get());
    }
  };
  const bool hasProjLines = projectileVertexBuffer_ && projectileVertexCount_ > 0;
  const bool hasPartLines = particleVertexBuffer_ && particleVertexCount_ > 0;
  if (!worldDiagnosticIsolation_ && (hasProjLines || hasPartLines) && worldVertexShader_ && worldPixelShader_
      && worldInputLayout_ && worldConstants_) {
    const UINT lineStride = sizeof(WorldVertex), lineOffset = 0;
    context_->IASetInputLayout(worldInputLayout_.Get());
    context_->VSSetShader(worldVertexShader_.Get(), nullptr, 0);
    auto* worldConstants = worldConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &worldConstants);
    context_->PSSetShader(worldPixelShader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &worldConstants);
    auto* worldView = worldAtlasTextures_.empty()
      ? (worldTexture_.view() ? worldTexture_.view() : texture_.view())
      : worldAtlasTextures_.front().view();
    context_->PSSetShaderResources(0, 1, &worldView);
    ID3D11ShaderResourceView* bumpView = worldBumpTexture_.view();
    ID3D11ShaderResourceView* envView = worldEnvTexture_.view();
    context_->PSSetShaderResources(1, 1, &bumpView);
    context_->PSSetShaderResources(2, 1, &envView);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    if (hasProjLines) {
      auto* projectileBuffer = projectileVertexBuffer_.Get();
      context_->IASetVertexBuffers(0, 1, &projectileBuffer, &lineStride, &lineOffset);
      context_->Draw(projectileVertexCount_, 0);
    }
    if (hasPartLines) {
      auto* particleBuffer = particleVertexBuffer_.Get();
      context_->IASetVertexBuffers(0, 1, &particleBuffer, &lineStride, &lineOffset);
      context_->Draw(particleVertexCount_, 0);
    }
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  }
  ++framePassOrdinal_;
  // T53: the observed trajectory pass. Its own ordinal, its own buffer, and its
  // own state restore, so the TempEntity pass above keeps exactly the behaviour
  // it had. Nothing here runs unless the setting is on AND points were submitted,
  // which is how "off" keeps the frame byte-identical to a build without this.
  if (!worldDiagnosticIsolation_ && settings_.projectileTrajectory
      && projectileTrackVertexBuffer_ && projectileTrackVertexCount_ > 0
      && frameConstantsValid && trajectoryRibbonVertexShader_ && trajectoryRibbonPixelShader_
      && trajectoryRibbonInputLayout_ && overlayConstants_ && overlayDepthTestedState_) {
    struct {
      DirectX::XMFLOAT4X4 mvp;
      DirectX::XMFLOAT4 cameraPositionAndExpand;
      DirectX::XMFLOAT4 mode;
    } constants{};
    constants.mvp = frameConstants.mvp;
    const float invW = paneWidth > 0u ? 2.0f / static_cast<float>(paneWidth) : 0.002f;
    const float invH = paneHeight > 0u ? 2.0f / static_cast<float>(paneHeight) : 0.002f;
    constants.cameraPositionAndExpand = DirectX::XMFLOAT4(invW, invH, 0.0f, 0.0f);
    context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &constants, 0, 0);
    const UINT trackStride = sizeof(TrajectoryRibbonVertex), trackOffset = 0;
    auto* trackBuffer = projectileTrackVertexBuffer_.Get();
    context_->IASetInputLayout(trajectoryRibbonInputLayout_.Get());
    context_->IASetVertexBuffers(0, 1, &trackBuffer, &trackStride, &trackOffset);
    context_->VSSetShader(trajectoryRibbonVertexShader_.Get(), nullptr, 0);
    auto* trackConstants = overlayConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &trackConstants);
    context_->PSSetShader(trajectoryRibbonPixelShader_.Get(), nullptr, 0);
    context_->RSSetState(overlayRasterizerState_.Get());
    context_->OMSetDepthStencilState(overlayDepthTestedState_.Get(), 0);
    context_->OMSetBlendState(worldAlphaBlendState_.Get(), nullptr, 0xffffffffu);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->Draw(projectileTrackVertexCount_, 0);
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
    context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get() : worldNoCullRasterizerState_.Get());
  }
  ++framePassOrdinal_;
  // A15: hitscan bullet tracers. Drawn alongside the projectile-track pass
  // before the overlay/ViewModel passes; takes no ordinal so T52's stage 6
  // contract stays fixed.
  if (frameConstantsValid) drawBulletTracerPass(frameConstants.mvp);
  if (!worldDiagnosticIsolation_ && modelVertexBuffer_ && modelVertexCount_ > 0 && modelVertexShader_ && modelPixelShader_ && modelInputLayout_) {
    context_->IASetInputLayout(modelInputLayout_.Get());
    const UINT modelStride = sizeof(ModelGpuVertex), modelOffset = 0; auto* modelBuffer = modelVertexBuffer_.Get();
    context_->IASetVertexBuffers(0, 1, &modelBuffer, &modelStride, &modelOffset);
    context_->VSSetShader(modelVertexShader_.Get(), nullptr, 0);
    auto* worldConstants = worldConstants_.Get();
    context_->VSSetConstantBuffers(0, 1, &worldConstants);
    context_->PSSetShader(modelPixelShader_.Get(), nullptr, 0);
    // This legacy model path has no entity material binding. Use the renderer's
    // neutral fallback texture instead of sampling the world atlas.
    auto* modelTexture = texture_.view();
    context_->PSSetShaderResources(0, 1, &modelTexture);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    auto* modelConstants = modelSkinningConstants_.Get();
    context_->VSSetConstantBuffers(1, 1, &modelConstants);
    // T105: the lighting block at PIXEL b1. The buffer bound just above is
    // VERTEX b1; the two stages have their own slot tables, so this is not a
    // second use of one register.
    ID3D11Buffer* modelLighting = modelLightingConstants_.Get();
    context_->PSSetConstantBuffers(1, 1, &modelLighting);
    // LT-3: the same t13 the entity pass binds. This diagnostic pass has its
    // own shader, so it needs its own bind; leaving it out would give the
    // standalone --model path an unwarped picture that still claimed arm=1.
    auto* modelLightWarpView = modelLightwarpLutView_.Get();
    context_->PSSetShaderResources(13, 1, &modelLightWarpView);
    auto* modelLightWarpSampler = lightwarpClampSampler_.Get();
    context_->PSSetSamplers(3, 1, &modelLightWarpSampler);
    context_->Draw(modelVertexCount_, 0);
  }
  // T52: THE OVERLAY IS DRAWN HERE -- pass 6, after the projectile tracks and
  // before the ViewModel pass clears depth. Passes that are not on the
  // contract list (the standalone --model diagnostic above) take no ordinal,
  // or the numbers would drift with a flag nobody set.
  drawOverlayPass();
  // P4 (2026-11-22): gameplay effects -- heal beams, flames, crit sparks, uber
  // auras. Depth-tested, no depth write, no ordinal (the overlay's 6 is a contract
  // number). Draws nothing unless --gameplay-fx submitted a non-empty list.
  const bool fxFollowsViewModel = frameConstantsValid && paneIndex == 0u
    && !sniperZoomed_ && viewModelState_.enabled && viewModelWeaponState_.healingBeamOwner > 0;
  if (frameConstantsValid && !fxFollowsViewModel) drawGameplayFxPass(frameConstants.mvp);
    capturePassDepth("60-overlay");
  // T21: the depth the frame has after the world, water and entity passes and
  // BEFORE the ViewModel pass clears it (the weapon's own pass clears depth so
  // the weapon draws over the map). Read here because this is the last moment
  // at which the depth buffer describes the world the face trace walked; after
  // `drawViewModel()` every world pixel reads 1.0 -- measured, the first
  // version of this readback was taken after the clear and answered 00ffffff
  // at every point.
  capturePassDepth("70-hud-pre");
  if (!capturePath_.empty() && paneIndex + 1u == paneCount) captureDepthBuffer(false);
  // First person, after the world and entity passes and before the capture, so
  // the frame written to disk already contains the weapon. The pass restores the
  // world depth state it overrides, so a later HUD pass (T3) is unaffected.
  // U4 step 2b deferred the split frame's weapon because the pass built its
  // projection from the window aspect. N18 closes that: the pass takes the pane's
  // own width/height, and it draws only in pane 0 while that pane stands in the
  // player. Pane 1 is a second camera -- a weapon overlay there would be the
  // local player's gun drawn into somebody else's eyeline, and both panes are
  // DemoView when pane 1 follows a player, so "any DemoView pane" is too loose.
  // The single-pane path keeps drawing unconditionally, so a lone orbit view
  // behaves exactly as before.
  const bool paneStandsInPlayer =
    paneIndex == 0u && paneBoundary_.panes[paneIndex].camera == PaneCameraSource::DemoView;
  bool drewViewModel = false;
  if ((paneCount == 1u || paneStandsInPlayer) && !(sniperZoomed_ && paneIndex == 0u)) {
    drewViewModel = drawViewModel(paneWidth, paneHeight,
      fxFollowsViewModel ? &frameConstants.mvp : nullptr);
  }
  if (fxFollowsViewModel && !drewViewModel) drawGameplayFxPass(frameConstants.mvp);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  noteDepthState("post-viewmodel:write-all");
  capturePassDepth("80-post-viewmodel");
  if (!worldDiagnosticIsolation_) drawHeatVignettePass();
  context_->RSSetState(rasterizerState_.Get());
  // T51: the custom HUD, after everything that draws the world and the weapon
  // and before the frame is captured. It is the LAST pass on purpose: a HUD over
  // a weapon is what a HUD is, and a pass that can only write inside its own
  // scissored rectangles cannot change a world pixel by construction -- which is
  // the assertion hud-check.sh makes by comparing two captures outside those
  // rectangles.
  // U4 step 2b: a split frame draws the HUD once, over the whole window. The HUD
  // speaks in back-buffer coordinates and scissors itself to client-sized
  // rectangles, so the last pane restores the full-client viewport and runs it;
  // in a single-pane frame the viewport above already is that viewport.
  if (paneIndex == 0u) projectedSceneText_.clear();
  if (frameConstantsValid && worldDebugView_ == 0 && !sceneText_.empty()
      && !mapOverviewBlurOpen_.value_or(false)) {
    using namespace DirectX;
    // Reuse the exact projection of this pane, including the D2D viewport and
    // the world projection's horizontal correction.
    const XMMATRIX projection = XMLoadFloat4x4(&frameConstants.mvp);
    const float left = static_cast<float>(paneX);
    const float top = static_cast<float>(paneY);
    const float width = static_cast<float>(paneWidth);
    const float height = static_cast<float>(paneHeight);
    const float right = left + width;
    const float bottom = top + height;
    const float margin = 2.0f;
    const bool isInset = paneIndex != 0u && paneLayout_ == PaneLayout::Pip;
    if (isInset) {
      const auto covered = [&](const HudPrimitive& text) {
        return text.x + text.maxWidth * 0.5f > left && text.x - text.maxWidth * 0.5f < right
          && text.y + text.pixelSize + 3.0f > top && text.y < bottom;
      };
      projectedSceneText_.erase(std::remove_if(projectedSceneText_.begin(),
        projectedSceneText_.end(), covered), projectedSceneText_.end());
    }
    const auto hiddenPlayer = paneIndex == 0u ? sceneTextHiddenEntity_ : sceneTextHiddenPane1_;
    const auto damageObserver = sceneDamageObservers_[paneIndex == 0u ? 0u : 1u];
    unsigned names = 0, damageNumbers = 0, firstPersonDamage = 0;
    for (const SceneText& text : sceneText_) {
      // Keep real player_hurt observer filtering exact; only allow SourceTV
      // health-drop fallback labels (unknown attacker) on non-self victims.
      // Green heal numbers (medkit pickups & Crusader's Crossbow teammate heals) are
      // visible across perspectives and still obey settings_.showDamageNumbers.
      const bool observerMatch = text.isHeal || damageObserver == 0
        || (damageObserver > 0 && (text.attackerEntity == damageObserver
            || (text.attackerUnknown && text.entity != hiddenPlayer)));
      if (!text.playerName && (!settings_.showDamageNumbers || !observerMatch)) continue;
      const bool insidePlayer = hiddenPlayer >= 0 && text.entity == hiddenPlayer;
      if (insidePlayer && text.playerName) continue;
      float x = left + 0.5f * width;
      float y = top + 0.43f * height;
      if (!insidePlayer) {
        const auto& origin = text.origin;
        const XMVECTOR mapPoint = XMVectorSet(
          (origin[0] - worldCenterX_) * worldHorizontalScale_,
          (origin[1] - worldCenterY_) * worldHorizontalScale_,
          (origin[2] - worldMinZ_) * worldHorizontalScale_ + 0.1f, 1.0f);
        XMFLOAT4 clip{};
        XMStoreFloat4(&clip, XMVector4Transform(mapPoint, projection));
        if (!(clip.w > 0.0f && clip.z >= 0.0f && clip.z <= clip.w)) continue;
        x = left + (0.5f + 0.5f * clip.x / clip.w) * width;
        y = top + (0.5f - 0.5f * clip.y / clip.w) * height;
      }
      y += text.offsetY;
      const float fontSize = text.playerName ? 12.0f : 20.0f;
      const float maxWidth = (std::min)(140.0f, 2.0f * ((std::min)(x - left, right - x) - margin));
      if (!(maxWidth >= 24.0f && y >= top + margin && y + fontSize + 3.0f <= bottom)) continue;
      HudPrimitive primitive;
      primitive.kind = HudPrimitiveKind::Text;
      primitive.font = text.playerName ? HudTextFont::UiSemiBold : HudTextFont::UiBold;
      primitive.align = HudTextAlign::Center;
      primitive.pixelSize = fontSize;
      primitive.maxWidth = maxWidth;
      primitive.x = x;
      primitive.y = y;
      primitive.w = maxWidth;
      primitive.h = fontSize;
      primitive.text = text.text;
      std::copy_n(text.colour, 4, primitive.colour);
      projectedSceneText_.push_back(std::move(primitive));
      if (text.playerName) ++names;
      else {
        ++damageNumbers;
        if (insidePlayer) ++firstPersonDamage;
      }
    }
    if (!capturePath_.empty()) {
      std::printf("capture: scene-text pane=%u names=%u damage=%u firstPersonDamage=%u\n",
        paneIndex, names, damageNumbers, firstPersonDamage);
    }
  }
  const bool drawHud = sniperZoomed_ || hudEnabled_ || !projectedSceneText_.empty();
  if (paneIndex + 1u == paneCount && multisampleScene_) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->ResolveSubresource(resolveDestination_.Get(), 0, multisampleScene_.Get(), 0, resolveFormat_);
    context_->OMSetRenderTargets(1, resolvedTarget_.GetAddressOf(), nullptr);
  }
  if ((drawHud || mapOverviewBlurOpen_.value_or(false)) && paneIndex + 1u == paneCount) {
    if (paneCount > 1u || sceneViewport) {
      D3D11_VIEWPORT fullViewport{};
      fullViewport.Width = static_cast<float>(width_);
      fullViewport.Height = static_cast<float>(height_);
      fullViewport.MinDepth = 0.0f;
      fullViewport.MaxDepth = 1.0f;
      context_->RSSetViewports(1, &fullViewport);
    }
    blurSceneIfEnabled();
    if (drawHud) drawHudPass(paneCount);
  }
  // U4 step 1: the HUD half of the pane contract. hudPassOrdinal_ is non-zero
  // only when the pass actually ran (drawHudPass returns early on missing
  // resources), and hudScissorApplied_ is written by the draw itself -- the two
  // facts the scissor rule needs, taken after the pass rather than guessed.
  paneBoundary_.hudPasses = hudPassOrdinal_ != 0 ? 1u : 0u;
  paneBoundary_.hudScissorApplied = hudScissorApplied_;
  // D2D step 2 (owner 2026-12-03): the shell draws after every D3D pass and
  // before the capture/Present. Unbinding the render target and flushing first
  // is what makes the D2D and D3D contexts agree on the frame boundary; the
  // hook itself drops its target bitmap before returning.
  // Timestamp the D3D scene/HUD across both panes before D2D and Present.
  if (paneIndex + 1u == paneCount) endGpuFrameTiming();
  if (paneIndex + 1u == paneCount && prePresentHook_) {
    FrameScopedTimer d2dScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawD2dMs);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
    prePresentHook_(prePresentUser_, device_.Get(), context_.Get(),
      swapChain_.Get(), width_, height_);
    // D2D's EndDraw submits its own work; flushing the D3D context after it is
    // the frame boundary the interop sample uses before Present.
    context_->Flush();
  }
  // Capture before Present: once Present has run the back buffer contents are
  // no longer defined, so this is the only point at which "the frame we just
  // composed" is still readable.
  // U4 step 2b: the frame is written and presented once, by the pane that
  // finished it. Capturing from pane 0 would write a half-composed frame.
  if (paneIndex + 1u == paneCount) {
    if (!capturePath_.empty()) {
      FrameScopedTimer captureScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawCaptureMs);
      const std::wstring path = capturePath_;
      capturePath_.clear();
      passDepthPrefix_.clear();
      rangeDepthPrefix_.clear();
      rangeDepthPrev_.clear();
      rangeDepthSkipIndex_ = -1;
      captureSucceeded_ = writeBackBufferToFile(path);
    }
    // The depth that belongs to the frame just written. Read from the same
    // capture (frame loop, before the ViewModel clear), so picture and depth
    // describe one frame -- a depth image of a different tick would compare two
    // cameras.
    if (!captureDepthPath_.empty()) {
      FrameScopedTimer captureScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawCaptureMs);
      const std::wstring depthPath = captureDepthPath_;
      captureDepthPath_.clear();
      depthCaptureSucceeded_ = writeWorldDepthToPgm(depthPath);
    }
    HRESULT result = S_OK;
    {
      FrameScopedTimer presentScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.drawPresentMs);
      result = swapChain_->Present(settings_.vsync ? 1 : 0, 0);
    }
    if (result == DXGI_STATUS_OCCLUDED) { Sleep(33); }
    if (FAILED(result)) { lastError_ = result; return false; }
  }
  return true;
}

// ---- T51: the custom HUD pass --------------------------------------------

void Renderer::setHudPrimitives(const std::vector<HudPrimitive>& primitives) {
  hudPrimitives_ = primitives;
  // The vertex buffer is rebuilt lazily in drawHudPass, not here: this is called
  // on resize and on import, and a device lost between the two would make an
  // eager upload a failure the caller never asked about.
  hudRectVertexCount_ = 0;
}

void Renderer::setHudRects(const std::vector<HudDrawRect>& rects) {
  // T51 callers keep the bordered-block look: a rect is an unfilled Rect
  // primitive, which is exactly what the old draw path emitted.
  std::vector<HudPrimitive> primitives;
  primitives.reserve(rects.size());
  for (const HudDrawRect& rect : rects) {
    HudPrimitive primitive;
    primitive.kind = HudPrimitiveKind::Rect;
    primitive.x = rect.left;
    primitive.y = rect.top;
    primitive.w = rect.right - rect.left;
    primitive.h = rect.bottom - rect.top;
    for (int channel = 0; channel < 4; ++channel) primitive.colour[channel] = rect.colour[channel];
    primitive.filled = false;
    primitives.push_back(std::move(primitive));
  }
  setHudPrimitives(primitives);
}

void Renderer::drawHudPass(std::uint32_t paneCount) {
  if (!context_ || !target_ || width_ == 0 || height_ == 0) return;
  if (!hudVertexShader_ || !hudPixelShader_ || !hudInputLayout_ || !hudConstants_
      || !hudRasterizerState_ || !hudDepthStencilState_ || !hudBlendState_
      || !hudFontView_ || !hudSampler_) return;
  // An empty primitive list is "this document has no panels this build can
  // place"; it is NOT an error and it is NOT the same as `enabled == false`,
  // which is the user's switch. Both are reported separately by the caller.
  const auto& scopePane = paneBoundary_.panes[0];
  const bool drawScope = sniperZoomed_ && scopePane.width > 0 && scopePane.height > 0;
  if (!drawScope && (!hudEnabled_ || hudPrimitives_.empty()) && projectedSceneText_.empty()) return;
  // F0-c: the counters below are incremented while the vertices are generated,
  // which is before the device has accepted a buffer to put them in. A pass that
  // returns after that point drew nothing, so the readings that describe what the
  // last draw covered go back to zero -- otherwise a refused upload is reported as
  // three hundred primitives that no pixel shows.
  auto discardPass = [this]() {
    hudDrawnPrimitives_ = 0;
    hudDrawnRects_ = 0;
    hudTextQuads_ = 0;
    hudGlyphCount_ = 0;
    hudUnmappedGlyphs_ = 0;
    hudImageQuads_ = 0;
    hudUiTextQuads_ = 0;
    hudUiGlyphs_ = 0;
    hudUiMissing_ = 0;
    hudUiFromFallback_ = 0;
    hudUiBitmapFallbacks_ = 0;
    hudRectVertexCount_ = 0;
  };
  // Six vertices per quad, 11 floats each: pos2, colour4, local2, uv2, kind1.
  // A text primitive expands to one quad per glyph, so the vertex count is only
  // known after the list is expanded; build into a vector, size the buffer from
  // the result.
  static thread_local std::vector<float> vertices;
  vertices.clear();
  if (vertices.capacity() > 262144u) {
    std::vector<float>().swap(vertices);
  }
  const std::size_t legacyCount = hudEnabled_ ? hudPrimitives_.size() : 0u;
  const std::size_t primitiveCount = legacyCount + projectedSceneText_.size();
  const std::size_t neededFloats = primitiveCount * 6u * 11u;
  if (vertices.capacity() < neededFloats) {
    vertices.reserve(neededFloats);
  }
  int regionLeft = width_, regionTop = height_, regionRight = 0, regionBottom = 0;
  auto pushQuad = [](float left, float top, float right, float bottom,
                              const float colour[4], const float locals[4], const float uv[4],
                              float kind) {
    const float corners[6][2] = {
      {left, top}, {left, bottom}, {right, bottom},
      {left, top}, {right, bottom}, {right, top},
    };
    const float localCorners[6][2] = {
      {locals[0], locals[1]}, {locals[0], locals[3]}, {locals[2], locals[3]},
      {locals[0], locals[1]}, {locals[2], locals[3]}, {locals[2], locals[1]},
    };
    const float uvCorners[6][2] = {
      {uv[0], uv[1]}, {uv[0], uv[3]}, {uv[2], uv[3]},
      {uv[0], uv[1]}, {uv[2], uv[3]}, {uv[2], uv[1]},
    };
    for (int corner = 0; corner < 6; ++corner) {
      vertices.push_back(corners[corner][0]);
      vertices.push_back(corners[corner][1]);
      vertices.push_back(colour[0]);
      vertices.push_back(colour[1]);
      vertices.push_back(colour[2]);
      vertices.push_back(colour[3]);
      vertices.push_back(localCorners[corner][0]);
      vertices.push_back(localCorners[corner][1]);
      vertices.push_back(uvCorners[corner][0]);
      vertices.push_back(uvCorners[corner][1]);
      vertices.push_back(kind);
    }
  };
  // F0: DirectWrite text is laid out inside this loop, and laying out can fill
  // the glyph atlas and clear it (hud_text.h, generation). Quads emitted before
  // such a reset point at glyphs that are gone, so the whole list is built again
  // once against the new generation. The engine is only touched when a primitive
  // asks for a UI font: a frame without one never initialises DirectWrite.
  int uiState = -1;  // -1 not asked yet, 0 unavailable, 1 available
  std::uint32_t uiGeneration = 0;
  bool uiGenerationKnown = false;
  for (int attempt = 0; attempt < 2; ++attempt) {
  if (attempt > 0) {
    discardPass();
    hudGlyphCount_ = 0;
    hudUnmappedGlyphs_ = 0;
    vertices.clear();
    regionLeft = width_; regionTop = height_; regionRight = 0; regionBottom = 0;
    uiGenerationKnown = false;
  }
  if (drawScope) {
    const float left = static_cast<float>(scopePane.x);
    const float top = static_cast<float>(scopePane.y);
    const float right = left + static_cast<float>(scopePane.width);
    const float bottom = top + static_cast<float>(scopePane.height);
    const float cx = (left + right) * 0.5f;
    const float cy = (top + bottom) * 0.5f;
    const float radius = static_cast<float>(std::min(scopePane.width, scopePane.height)) * 0.43f;
    const auto pushScope = [&](float x0, float y0, float x1, float y1) {
      if (x0 >= x1 || y0 >= y1) return;
      const float colour[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      const float local[4] = {(x0 - cx) / radius, (y0 - cy) / radius,
                              (x1 - cx) / radius, (y1 - cy) / radius};
      const float uv[4] = {};
      pushQuad(x0, y0, x1, y1, colour, local, uv, 6.0f);
    };
    // Keep the inset camera visible when pane 1 overlaps the scoped view.
    float insetLeft = right, insetTop = bottom, insetRight = right, insetBottom = bottom;
    if (paneCount > 1u) {
      const auto& inset = paneBoundary_.panes[1];
      insetLeft = std::max(left, static_cast<float>(inset.x));
      insetTop = std::max(top, static_cast<float>(inset.y));
      insetRight = std::min(right, static_cast<float>(inset.x + inset.width));
      insetBottom = std::min(bottom, static_cast<float>(inset.y + inset.height));
    }
    if (insetLeft < insetRight && insetTop < insetBottom) {
      pushScope(left, top, right, insetTop);
      pushScope(left, insetBottom, right, bottom);
      pushScope(left, insetTop, insetLeft, insetBottom);
      pushScope(insetRight, insetTop, right, insetBottom);
    } else {
      pushScope(left, top, right, bottom);
    }
    regionLeft = static_cast<int>(left);
    regionTop = static_cast<int>(top);
    regionRight = static_cast<int>(right);
    regionBottom = static_cast<int>(bottom);
  }
  for (std::size_t index = 0; index < primitiveCount; ++index) {
    const HudPrimitive& primitive = index < legacyCount
      ? hudPrimitives_[index] : projectedSceneText_[index - legacyCount];
    const float width = primitive.w;
    const float height = primitive.h;
    const bool uiFont = primitive.kind == HudPrimitiveKind::Text && primitive.font != HudTextFont::Bitmap8;
    // A UI-font primitive is positioned by its anchor, so w/h are not required.
    if (!uiFont && (!(width > 0.0f) || !(height > 0.0f))) continue;
    // T68: an image primitive with nothing resident would sample an unbound t1.
    // Skipping it is the same outcome as drawing nothing (an unbound fetch reads
    // zero, which blends as transparent), but it also keeps the counter honest:
    // hudImageQuads() answers "quads that read real pixels".
    if (primitive.kind == HudPrimitiveKind::Image && !hudImageView_) continue;
    float bitmapScale = primitive.scale > 0.0f ? primitive.scale : 1.0f;
    if (uiFont) {
      const float pixelSize = primitive.pixelSize > 0.0f ? primitive.pixelSize : 8.0f * bitmapScale;
      if (uiState < 0) uiState = hudTextAvailable() ? 1 : 0;
      if (uiState == 1) {
        if (!uiGenerationKnown) {
          uiGeneration = hudTextAtlasGeneration();
          uiGenerationKnown = true;
        }
        const HudTextRun run = hudTextLayout(primitive.text, primitive.font, pixelSize,
          primitive.x, primitive.y, primitive.align, primitive.maxWidth);
        hudUiMissing_ += run.missing;
        hudUiFromFallback_ += run.fromFallback;
        bool drewAny = false;
        for (const HudTextQuad& glyph : run.quads) {
          const float left = (std::max)(0.0f, glyph.x0);
          const float top = (std::max)(0.0f, glyph.y0);
          const float right = (std::min)(static_cast<float>(width_), glyph.x1);
          const float bottom = (std::min)(static_cast<float>(height_), glyph.y1);
          if (!(right > left) || !(bottom > top)) continue;
          const float spanX = glyph.x1 - glyph.x0;
          const float spanY = glyph.y1 - glyph.y0;
          const float uv[4] = {
            glyph.u0 + (left - glyph.x0) / spanX * (glyph.u1 - glyph.u0),
            glyph.v0 + (top - glyph.y0) / spanY * (glyph.v1 - glyph.v0),
            glyph.u0 + (right - glyph.x0) / spanX * (glyph.u1 - glyph.u0),
            glyph.v0 + (bottom - glyph.y0) / spanY * (glyph.v1 - glyph.v0),
          };
          const float locals[4] = {0.0f, 0.0f, 1.0f, 1.0f};
          pushQuad(left, top, right, bottom, primitive.colour, locals, uv, 5.0f);
          ++hudUiGlyphs_;
          drewAny = true;
          regionLeft = (std::min)(regionLeft, static_cast<int>(left));
          regionTop = (std::min)(regionTop, static_cast<int>(top));
          regionRight = (std::max)(regionRight, static_cast<int>(right + 0.999f));
          regionBottom = (std::max)(regionBottom, static_cast<int>(bottom + 0.999f));
        }
        if (drewAny) {
          ++hudDrawnPrimitives_;
          ++hudUiTextQuads_;
        }
        continue;
      }
      // No DirectWrite: the 8x8 path draws it at the nearest whole scale, from the
      // anchor's left edge, and the fallback is counted.
      ++hudUiBitmapFallbacks_;
      bitmapScale = (std::max)(1.0f, std::floor(pixelSize / 8.0f + 0.5f));
    }
    if (primitive.kind == HudPrimitiveKind::Text) {
      const std::vector<char32_t> codepoints = hudUtf8Decode(primitive.text);
      if (codepoints.empty()) continue;
      const float scale = bitmapScale;
      const float glyphWidth = static_cast<float>(kHudFontGlyphWidth) * scale;
      const float glyphHeight = static_cast<float>(kHudFontGlyphHeight) * scale;
      float penX = primitive.x;
      const float penY = primitive.y;
      bool drewAny = false;
      for (const char32_t codepoint : codepoints) {
        int cell = hudFontGlyphIndex(codepoint);
        if (cell < 0) {
          cell = kHudFontFallbackCell;
          ++hudUnmappedGlyphs_;
        }
        const float left = (std::max)(0.0f, penX);
        const float top = (std::max)(0.0f, penY);
        const float right = (std::min)(static_cast<float>(width_), penX + glyphWidth);
        const float bottom = (std::min)(static_cast<float>(height_), penY + glyphHeight);
        if (right > left && bottom > top) {
          const int column = cell % kHudFontAtlasColumns;
          const int row = cell / kHudFontAtlasColumns;
          const float cellU0 = static_cast<float>(column * kHudFontGlyphWidth)
            / static_cast<float>(kHudFontAtlasWidth);
          const float cellU1 = static_cast<float>((column + 1) * kHudFontGlyphWidth)
            / static_cast<float>(kHudFontAtlasWidth);
          const float cellV0 = static_cast<float>(row * kHudFontGlyphHeight)
            / static_cast<float>(kHudFontAtlasHeight);
          const float cellV1 = static_cast<float>((row + 1) * kHudFontGlyphHeight)
            / static_cast<float>(kHudFontAtlasHeight);
          const float uv[4] = {
            cellU0 + (left - penX) / glyphWidth * (cellU1 - cellU0),
            cellV0 + (top - penY) / glyphHeight * (cellV1 - cellV0),
            cellU0 + (right - penX) / glyphWidth * (cellU1 - cellU0),
            cellV0 + (bottom - penY) / glyphHeight * (cellV1 - cellV0),
          };
          const float locals[4] = {0.0f, 0.0f, 1.0f, 1.0f};
          pushQuad(left, top, right, bottom, primitive.colour, locals, uv, 2.0f);
          ++hudGlyphCount_;
          drewAny = true;
          regionLeft = (std::min)(regionLeft, static_cast<int>(left));
          regionTop = (std::min)(regionTop, static_cast<int>(top));
          regionRight = (std::max)(regionRight, static_cast<int>(right + 0.999f));
          regionBottom = (std::max)(regionBottom, static_cast<int>(bottom + 0.999f));
        }
        penX += glyphWidth;
      }
      if (drewAny) {
        ++hudDrawnPrimitives_;
        ++hudTextQuads_;
      }
      continue;
    }
    const float left = (std::max)(0.0f, primitive.x);
    const float top = (std::max)(0.0f, primitive.y);
    const float right = (std::min)(static_cast<float>(width_), primitive.x + width);
    const float bottom = (std::min)(static_cast<float>(height_), primitive.y + height);
    if (!(right > left) || !(bottom > top)) continue;
    const float locals[4] = {
      (left - primitive.x) / width, (top - primitive.y) / height,
      (right - primitive.x) / width, (bottom - primitive.y) / height,
    };
    // T68: an Image primitive carries its own crop in uv, so the pass keeps one
    // vertex format and one draw call; only the sampled slot and the shader path
    // differ.
    float uv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    if (primitive.kind == HudPrimitiveKind::Image) {
      uv[0] = primitive.uv[0];
      uv[1] = primitive.uv[1];
      uv[2] = primitive.uv[2];
      uv[3] = primitive.uv[3];
    }
    float kind = 0.0f;
    if (primitive.kind == HudPrimitiveKind::Circle) kind = 3.0f;
    else if (primitive.kind == HudPrimitiveKind::Image) kind = 4.0f;
    else if (primitive.filled) kind = 1.0f;
    pushQuad(left, top, right, bottom, primitive.colour, locals, uv, kind);
    if (primitive.kind == HudPrimitiveKind::Rect) ++hudDrawnRects_;
    else if (primitive.kind == HudPrimitiveKind::Image) ++hudImageQuads_;
    ++hudDrawnPrimitives_;
    regionLeft = (std::min)(regionLeft, static_cast<int>(left));
    regionTop = (std::min)(regionTop, static_cast<int>(top));
    regionRight = (std::max)(regionRight, static_cast<int>(right + 0.999f));
    regionBottom = (std::max)(regionBottom, static_cast<int>(bottom + 0.999f));
  }
  if (!uiGenerationKnown || hudTextAtlasGeneration() == uiGeneration) break;
  ++hudUiRelayouts_;
  }
  if (vertices.empty()) return;
  // F0: the glyph atlas has to be resident before the draw that samples it. A
  // refused upload leaves the kind-5 quads sampling nothing (they discard), and
  // the refusal is printed by hudUiEnsureAtlas.
  const bool uiAtlasReady = hudUiTextQuads_ > 0 && hudUiEnsureAtlas();
  const UINT vertexCount = static_cast<UINT>(vertices.size() / 11u);
  if (!hudVertexBuffer_ || hudRectCapacity_ < vertexCount) {
    const std::size_t grownCapacity = std::max<std::size_t>(
      std::max<std::size_t>(vertexCount, 512u), hudRectCapacity_ * 2u);
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(grownCapacity * 11u * sizeof(float));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    // F0-c: the replacement is built in a temporary and swapped in only once
    // the device accepted it. Releasing the old buffer as an argument to
    // CreateBuffer -- which is what this did -- destroys it before the call is
    // even attempted, so a refusal leaves no buffer at all while the capacity
    // still claims there is one.
    Microsoft::WRL::ComPtr<ID3D11Buffer> hudBufferResultTemporary;
    const HRESULT hudBufferResult = resourceFaultHit("hud.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, hudBufferResultTemporary.GetAddressOf());
    if (FAILED(hudBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=hud.createbuffer kind=create hresult=0x%08lX capacity=%zu vertices=%zu\n",
        static_cast<unsigned long>(hudBufferResult), hudRectCapacity_,
        static_cast<std::size_t>(vertexCount));
      std::fflush(stderr);
      discardPass();
      return;
    }
    hudVertexBuffer_ = std::move(hudBufferResultTemporary);
    hudRectCapacity_ = grownCapacity;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (!hudVertexBuffer_) { discardPass(); return; }
  const HRESULT hudMapResult = resourceFaultHit("hud.map")
    ? static_cast<HRESULT>(E_OUTOFMEMORY)
    : context_->Map(hudVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (FAILED(hudMapResult) || !mapped.pData) {
    ++resourceMapRefusals_;
    std::fprintf(stderr,
      "[renderer-resource] refuse surface=hud.map kind=map hresult=0x%08lX vertices=%zu\n",
      static_cast<unsigned long>(hudMapResult), static_cast<std::size_t>(vertexCount));
    std::fflush(stderr);
    discardPass();
    return;
  }
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(float));
  context_->Unmap(hudVertexBuffer_.Get(), 0);
  hudRectVertexCount_ = vertexCount;
  hudLastRegion_.x = regionLeft;
  hudLastRegion_.y = regionTop;
  hudLastRegion_.w = regionRight - regionLeft;
  hudLastRegion_.h = regionBottom - regionTop;
  hudLastRegion_.empty = hudDrawnPrimitives_ == 0;
  // The whole pass is scissored to the union of the primitives it is about to
  // draw. That is belt and braces next to the fact that it only emits those
  // primitives: the scissor is what makes "cannot paint outside" a hardware
  // property rather than an arithmetic argument, and the reading is printed so
  // the gate can see it was set.
  D3D11_RECT scissor{};
  scissor.left = hudLastRegion_.x;
  scissor.top = hudLastRegion_.y;
  scissor.right = hudLastRegion_.x + hudLastRegion_.w;
  scissor.bottom = hudLastRegion_.y + hudLastRegion_.h;
  context_->RSSetScissorRects(1, &scissor);
  hudScissorApplied_ = true;
  const float screen[4] = { static_cast<float>(width_), static_cast<float>(height_),
    1.0f / static_cast<float>(width_), 1.0f / static_cast<float>(height_) };
  context_->UpdateSubresource(hudConstants_.Get(), 0, nullptr, screen, 0, 0);
  context_->OMSetDepthStencilState(hudDepthStencilState_.Get(), 0);
  noteDepthState("hud:own");
  context_->RSSetState(hudRasterizerState_.Get());
  const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  context_->OMSetBlendState(hudBlendState_.Get(), blendFactor, 0xFFFFFFFFu);
  context_->IASetInputLayout(hudInputLayout_.Get());
  const UINT stride = sizeof(float) * 11u, offset = 0;
  auto* buffer = hudVertexBuffer_.Get();
  context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(hudVertexShader_.Get(), nullptr, 0);
  context_->PSSetShader(hudPixelShader_.Get(), nullptr, 0);
  auto* constants = hudConstants_.Get();
  context_->VSSetConstantBuffers(0, 1, &constants);
  // The font atlas and -- only when the list actually contained an image quad --
  // the resident basemap are the only textures this pass may sample. Binding them
  // here and clearing both after the draw keeps the "a HUD frame differs from a
  // HUD-less frame only in the pixels the pass drew" claim true for the resource
  // slots as well as for the pixels: a slot this pass never used is never left
  // holding a view a later pass could sample by accident.
  auto* fontView = hudFontView_.Get();
  auto* fontSampler = hudSampler_.Get();
  context_->PSSetShaderResources(0, 1, &fontView);
  context_->PSSetSamplers(0, 1, &fontSampler);
  if (hudImageQuads_ > 0 && hudImageView_ && hudImageSampler_) {
    auto* imageView = hudImageView_.Get();
    auto* imageSampler = hudImageSampler_.Get();
    context_->PSSetShaderResources(1, 1, &imageView);
    context_->PSSetSamplers(1, 1, &imageSampler);
  }
  if (uiAtlasReady) {
    auto* uiView = hudUiView_.Get();
    auto* uiSampler = hudUiSampler_.Get();
    context_->PSSetShaderResources(2, 1, &uiView);
    context_->PSSetSamplers(2, 1, &uiSampler);
  }
  context_->Draw(hudRectVertexCount_, 0);
  hudPassOrdinal_ = ++framePassOrdinal_;
  // Restore the frame's own states so a HUD enabled frame and a HUD disabled
  // frame differ only in the pixels the pass drew: a leftover scissor would
  // clip the NEXT frame's world draw, which is the exact class of defect the
  // world-comparison assertion exists to catch.
  D3D11_RECT full{};
  full.left = 0;
  full.top = 0;
  full.right = static_cast<LONG>(width_);
  full.bottom = static_cast<LONG>(height_);
  context_->RSSetScissorRects(1, &full);
  context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  context_->RSSetState(rasterizerState_.Get());
  ID3D11ShaderResourceView* noTexture[3] = {nullptr, nullptr, nullptr};
  context_->PSSetShaderResources(0, 3, noTexture);
  ID3D11SamplerState* noSampler[3] = {nullptr, nullptr, nullptr};
  context_->PSSetSamplers(0, 3, noSampler);
}

} // namespace tf2::native
