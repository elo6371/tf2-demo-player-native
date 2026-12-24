// Overlay and projectile timelines: overlay draw lists, overlay buffers, projectile lines and tracks.
//
// One translation unit of the renderer split: the bodies were moved verbatim out
// of native_renderer.cpp, so pass order, thresholds and trace text are unchanged.

#include "native_renderer.h"
#include "renderer_internal.h"

#include "entity_model.h"
#include "hud_font.h"
#include "gameplay_effects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {


bool Renderer::uploadProjectileLines(const std::vector<ProjectileLine>& lines) {
  projectileVertexBuffer_.Reset();
  projectileVertexCapacity_ = 0;
  projectileVertexCount_ = 0;
  if (!device_ || !worldBoundsValid_ || lines.empty()) return true;
  const std::size_t limited = std::min<std::size_t>(lines.size(), 512u);
  std::vector<WorldVertex> vertices;
  vertices.reserve(limited * 2u);
  const auto convert = [&](const float point[3], const float color[4]) {
    return WorldVertex{(point[0] - worldCenterX_) * worldHorizontalScale_,
      (point[1] - worldCenterY_) * worldHorizontalScale_,
      (point[2] - worldMinZ_) * worldHorizontalScale_ + 0.1f,
      color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  };
  for (std::size_t i = 0; i < limited; ++i) {
    if (!std::isfinite(lines[i].start[0]) || !std::isfinite(lines[i].start[1]) || !std::isfinite(lines[i].start[2])
        || !std::isfinite(lines[i].end[0]) || !std::isfinite(lines[i].end[1]) || !std::isfinite(lines[i].end[2])) continue;
    vertices.push_back(convert(lines[i].start, lines[i].color));
    vertices.push_back(convert(lines[i].end, lines[i].color));
  }
  if (vertices.empty()) return true;
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(WorldVertex));
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{};
  initial.pSysMem = vertices.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device_->CreateBuffer(&description, &initial, buffer.GetAddressOf()))) return false;
  projectileVertexBuffer_ = std::move(buffer);
  projectileVertexCapacity_ = vertices.size();
  projectileVertexCount_ = static_cast<UINT>(vertices.size());
  return true;
}

void Renderer::setProjectileTimeline(const std::vector<ProjectileTimelineEvent>& events, std::int32_t tick) {
  projectileVertexCount_ = 0;
  if (!device_ || !worldBoundsValid_ || events.empty()) return;
  static thread_local std::vector<WorldVertex> vertices;
  vertices.clear();
  const auto normalize = [this](float x, float y, float z) {
    return DirectX::XMFLOAT3(
      (x - worldCenterX_) * worldHorizontalScale_,
      (y - worldCenterY_) * worldHorizontalScale_,
      (z - worldMinZ_) * worldHorizontalScale_ + 0.1f);
  };
  const bool monotonic = events.size() <= 1u || events.front().tick <= events.back().tick;
  auto beginIt = events.begin();
  auto endIt = events.end();
  if (monotonic) {
    beginIt = std::lower_bound(events.begin(), events.end(), tick,
      [](const ProjectileTimelineEvent& ev, std::int32_t t) { return ev.tick < t; });
    endIt = std::upper_bound(beginIt, events.end(), tick,
      [](std::int32_t t, const ProjectileTimelineEvent& ev) { return t < ev.tick; });
  }
  for (auto it = beginIt; it != endIt; ++it) {
    const auto& event = *it;
    if (event.tick != tick || !event.hasOrigin) continue;
    const auto start = normalize(event.origin[0], event.origin[1], event.origin[2]);
    if (event.className == "CTETFExplosion" || event.className == "CTEExplosion") {
      const float radius = event.hasRadius
        ? std::clamp(static_cast<float>(event.radius), 8.0f, 512.0f) : 16.0f;
      const auto x = normalize(event.origin[0] + radius, event.origin[1], event.origin[2]);
      const auto y = normalize(event.origin[0], event.origin[1] + radius, event.origin[2]);
      const auto z = normalize(event.origin[0], event.origin[1], event.origin[2] + radius);
      constexpr float color[4] = {1.0f, 0.55f, 0.05f, 1.0f};
      vertices.push_back({start.x, start.y, start.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      vertices.push_back({x.x, x.y, x.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      vertices.push_back({start.x, start.y, start.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      vertices.push_back({y.x, y.y, y.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      vertices.push_back({start.x, start.y, start.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      vertices.push_back({z.x, z.y, z.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
      if (vertices.size() >= 32768u) break;
      continue;
    }
    if (!event.hasDirection) continue;
    DirectX::XMFLOAT3 direction(event.direction[0], event.direction[1], event.direction[2]);
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!std::isfinite(length) || length < 1e-4f) continue;
    direction.x /= length; direction.y /= length; direction.z /= length;
    const auto end = normalize(event.origin[0] + direction.x * 96.0f,
                               event.origin[1] + direction.y * 96.0f,
                               event.origin[2] + direction.z * 96.0f);
    constexpr float color[4] = {1.0f, 0.25f, 0.05f, 1.0f};
    vertices.push_back({start.x, start.y, start.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
    vertices.push_back({end.x, end.y, end.z, color[0], color[1], color[2], color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
    if (vertices.size() >= 32768u) break;
  }
  if (vertices.empty()) return;
  if (!projectileVertexBuffer_ || projectileVertexCapacity_ < vertices.size()) {
    const std::size_t grownCap = std::max<std::size_t>(
      std::max<std::size_t>(vertices.size(), 1024u), projectileVertexCapacity_ * 2u);
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(grownCap * sizeof(WorldVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    // F0-c: one seam check per create site, so an armed run can fail this exact
    // allocation and the refusal is named instead of just dropping the lines.
    // F0-c: the replacement is built in a temporary and swapped in only once
    // the device accepted it. Releasing the old buffer as an argument to
    // CreateBuffer -- which is what this did -- destroys it before the call is
    // even attempted, so a refusal leaves no buffer at all while the capacity
    // still claims there is one.
    Microsoft::WRL::ComPtr<ID3D11Buffer> projectileBufferResultTemporary;
    const HRESULT projectileBufferResult = resourceFaultHit("overlay.projectile.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, projectileBufferResultTemporary.GetAddressOf());
    if (FAILED(projectileBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=overlay.projectile.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
        static_cast<unsigned long>(projectileBufferResult), vertices.size());
      std::fflush(stderr);
      return;
    }
    projectileVertexBuffer_ = std::move(projectileBufferResultTemporary);
    projectileVertexCapacity_ = grownCap;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(projectileVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return;
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(WorldVertex));
  context_->Unmap(projectileVertexBuffer_.Get(), 0);
  projectileVertexCount_ = static_cast<UINT>(vertices.size());
}

// ===========================================================================
// T53: THE OBSERVED TRAJECTORY PASS
//
// The difference between this and setProjectileTimeline above is the whole point
// of the task. That pass is fed from TempEntity GENERATION events: one position
// and a velocity, so anything drawn from it has to be extrapolated, and
// extrapolation is the constant-velocity assumption this pass deliberately
// avoids.
//
// This pass is fed positions the demo actually recorded, one per tick. Nothing
// here interpolates, smooths, or extends a trail past the last observed point:
// a straight stretch of a trail is straight because the projectile flew straight,
// not because the renderer filled a gap.
//
// The points arrive already in map units and already carrying their AGE, so the
// fade toward the linger limit is a property of the data rather than of a
// clock inside the renderer. That keeps a captured frame reproducible: the same
// tick and the same retained rows produce the same vertices, with no dependence
// on how long the process has been running.
// ===========================================================================
void Renderer::clearProjectileTrack() {
  projectileTrackVertexCount_ = 0;
  projectileTrackPointCount_ = 0;
  projectileTrackScratchVertices_.clear();
  projectileTrackRingScratch_.clear();
  lastProjectileTrackTick_ = -1;
}

void Renderer::setProjectileTrackPoints(const std::vector<ProjectileTrackPoint>& points,
  std::int32_t tick) {
  projectileTrackVertexCount_ = 0;
  projectileTrackPointCount_ = points.size();
  if (lastProjectileTrackTick_ >= 0 && (tick < lastProjectileTrackTick_ || (tick - lastProjectileTrackTick_) > 32)) {
    projectileTrackScratchVertices_.clear();
    projectileTrackRingScratch_.clear();
  }
  lastProjectileTrackTick_ = tick;
  if (!device_ || !worldBoundsValid_ || points.size() < 2) return;

  const auto normalize = [this](float x, float y, float z) {
    return DirectX::XMFLOAT3(
      (x - worldCenterX_) * worldHorizontalScale_,
      (y - worldCenterY_) * worldHorizontalScale_,
      (z - worldMinZ_) * worldHorizontalScale_ + 0.1f);
  };

  thread_local std::vector<TrajectorySubdivPoint> subdivPoints;
  buildCatmullRomTrajectory(points, 5, subdivPoints);
  if (subdivPoints.size() < 2) return;

  auto& vertices = projectileTrackScratchVertices_;
  vertices.clear();
  constexpr float kFadeTicks = 26.67f;  // ~0.40s at 66.67 tick/s
  const float halfWorld = 2.6f * worldHorizontalScale_;

  auto pushRibVert = [&](const DirectX::XMFLOAT3& p, const DirectX::XMFLOAT3& along,
                         const float c[4], float sideSign) {
    TrajectoryRibbonVertex v{};
    v.x = p.x; v.y = p.y; v.z = p.z;
    v.r = c[0]; v.g = c[1]; v.b = c[2]; v.a = c[3];
    v.u = halfWorld; v.v = sideSign;
    v.nx = along.x; v.ny = along.y; v.nz = along.z;
    vertices.push_back(v);
  };

  for (std::size_t i = 1; i < subdivPoints.size(); ++i) {
    const auto& prev = subdivPoints[i - 1];
    const auto& curr = subdivPoints[i];
    if (!curr.continuousFromPrev) continue;

    const auto start = normalize(prev.x, prev.y, prev.z);
    const auto end = normalize(curr.x, curr.y, curr.z);
    const DirectX::XMFLOAT3 along{end.x - start.x, end.y - start.y, end.z - start.z};

    const float agePrev = prev.ageTicks < 0.0f ? 0.0f : prev.ageTicks;
    const float ageCurr = curr.ageTicks < 0.0f ? 0.0f : curr.ageTicks;
    const float fadePrev = std::clamp(1.0f - agePrev / kFadeTicks, 0.0f, 1.0f);
    const float fadeCurr = std::clamp(1.0f - ageCurr / kFadeTicks, 0.0f, 1.0f);
    if (fadePrev <= 0.0f && fadeCurr <= 0.0f) continue;

    const auto team = curr.team == 2 || curr.team == 3 ? curr.team : prev.team;
    const float baseR = team == 3 ? 0.14f : 1.0f;
    const float baseG = team == 2 ? 0.22f : (team == 3 ? 0.58f : 0.74f);
    const float baseB = team == 3 ? 1.0f : (team == 2 ? 0.16f : 0.28f);
    const float c0[4] = {baseR, baseG, baseB, 0.92f * fadePrev};
    const float c1[4] = {baseR, baseG, baseB, 0.92f * fadeCurr};

    pushRibVert(start, along, c0, -1.0f);
    pushRibVert(end, along, c1, -1.0f);
    pushRibVert(end, along, c1, +1.0f);
    pushRibVert(start, along, c0, -1.0f);
    pushRibVert(end, along, c1, +1.0f);
    pushRibVert(start, along, c0, +1.0f);
    if (vertices.size() >= 65532u) break;
  }
  if (vertices.empty()) return;

  if (!projectileTrackVertexBuffer_ || projectileTrackVertexCapacity_ < vertices.size()) {
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(std::max<std::size_t>(vertices.size(), 4096u) * sizeof(TrajectoryRibbonVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> trackBufferResultTemporary;
    const HRESULT trackBufferResult = resourceFaultHit("overlay.track.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, trackBufferResultTemporary.GetAddressOf());
    if (FAILED(trackBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=overlay.track.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
        static_cast<unsigned long>(trackBufferResult), vertices.size());
      std::fflush(stderr);
      return;
    }
    projectileTrackVertexBuffer_ = std::move(trackBufferResultTemporary);
    projectileTrackVertexCapacity_ = std::max<std::size_t>(vertices.size(), 4096u);
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(projectileTrackVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return;
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(TrajectoryRibbonVertex));
  context_->Unmap(projectileTrackVertexBuffer_.Get(), 0);
  projectileTrackVertexCount_ = static_cast<UINT>(vertices.size());
}

void Renderer::setCpuParticleTimeline(const std::vector<ProjectileTimelineEvent>& events, std::int32_t tick) {
  particleVertexCount_ = 0;
  if (!device_ || !worldBoundsValid_ || events.empty()) return;
  constexpr std::int32_t lifetimeTicks = 8;
  constexpr std::int32_t debrisLifetimeTicks = 67;
  static thread_local std::vector<WorldVertex> particles;
  particles.clear();
  const auto normalize = [this](float x, float y, float z) {
    return DirectX::XMFLOAT3((x - worldCenterX_) * worldHorizontalScale_,
      (y - worldCenterY_) * worldHorizontalScale_,
      (z - worldMinZ_) * worldHorizontalScale_ + 0.1f);
  };
  const bool monotonic = events.size() <= 1u || events.front().tick <= events.back().tick;
  auto beginIt = events.begin();
  auto endIt = events.end();
  if (monotonic) {
    beginIt = std::lower_bound(events.begin(), events.end(), tick - debrisLifetimeTicks,
      [](const ProjectileTimelineEvent& ev, std::int32_t t) { return ev.tick < t; });
    endIt = std::upper_bound(beginIt, events.end(), tick,
      [](std::int32_t t, const ProjectileTimelineEvent& ev) { return t < ev.tick; });
  }
  for (auto it = beginIt; it != endIt; ++it) {
    const auto& event = *it;
    const std::int32_t maxAge = event.className == "BuildingDestroyed" ? debrisLifetimeTicks : lifetimeTicks;
    if (event.tick > tick || event.tick < tick - maxAge || !event.hasOrigin) continue;
    const float age = static_cast<float>(tick - event.tick) / static_cast<float>(maxAge);
    if (event.className == "BuildingDestroyed") {
      const auto debris = simulateBuildingDebris(
        event.tick, tick, 66.666667, event.origin,
        event.hasOwner ? static_cast<std::int32_t>(event.owner) : 0);
      for (const auto& seg : debris) {
        const auto a = normalize(seg.start[0], seg.start[1], seg.start[2]);
        const auto b = normalize(seg.end[0], seg.end[1], seg.end[2]);
        particles.push_back({a.x, a.y, a.z, seg.color[0], seg.color[1], seg.color[2], seg.color[3], 0, 0, 0, 1, 0});
        particles.push_back({b.x, b.y, b.z, seg.color[0], seg.color[1], seg.color[2], seg.color[3], 0, 0, 0, 1, 0});
      }
      continue;
    } else if (event.className == "CTETFExplosion" || event.className == "CTEExplosion") {
      const float radius = event.hasRadius ? std::clamp(static_cast<float>(event.radius), 18.0f, 256.0f) : 48.0f;
      const float expand = std::pow(std::clamp(age, 0.0f, 1.0f), 0.55f);
      const float fade = std::clamp(1.0f - age, 0.0f, 1.0f);
      const float innerR = radius * expand * 0.28f;
      const float outerR = radius * (0.25f + 0.85f * expand);
      const float droopZ = -18.0f * age * age;
      const float coreC[4] = {1.0f, 0.92f - 0.35f * age, 0.45f * fade, 0.95f * fade};
      const float tipC[4]  = {1.0f, 0.38f * fade, 0.06f, 0.75f * fade};
      constexpr int kRays = 16;
      constexpr float kGoldenAngle = 2.39996323f;
      for (int r = 0; r < kRays; ++r) {
        const float y = 1.0f - (2.0f * (static_cast<float>(r) + 0.5f)) / static_cast<float>(kRays);
        const float radXZ = std::sqrt(std::max(0.0f, 1.0f - y * y));
        const float theta = kGoldenAngle * static_cast<float>(r) + static_cast<float>(event.tick & 7) * 0.4f;
        const float dx = std::cos(theta) * radXZ;
        const float dy = std::sin(theta) * radXZ;
        const float dz = y;
        const auto a = normalize(event.origin[0] + dx * innerR, event.origin[1] + dy * innerR, event.origin[2] + dz * innerR);
        const auto b = normalize(event.origin[0] + dx * outerR, event.origin[1] + dy * outerR, event.origin[2] + dz * outerR + droopZ);
        particles.push_back({a.x,a.y,a.z,coreC[0],coreC[1],coreC[2],coreC[3],0,0,0,1,0});
        particles.push_back({b.x,b.y,b.z,tipC[0],tipC[1],tipC[2],tipC[3],0,0,0,1,0});
      }
      const float ringR = radius * (0.18f + 0.95f * expand);
      const float ringC[4] = {1.0f, 0.65f, 0.20f, 0.55f * fade * fade};
      constexpr int kRingSegs = 12;
      for (int s = 0; s < kRingSegs; ++s) {
        const float a0 = 6.2831853f * static_cast<float>(s) / static_cast<float>(kRingSegs);
        const float a1 = 6.2831853f * static_cast<float>(s + 1) / static_cast<float>(kRingSegs);
        const auto p0 = normalize(event.origin[0] + std::cos(a0) * ringR, event.origin[1] + std::sin(a0) * ringR, event.origin[2] + 4.0f);
        const auto p1 = normalize(event.origin[0] + std::cos(a1) * ringR, event.origin[1] + std::sin(a1) * ringR, event.origin[2] + 4.0f);
        particles.push_back({p0.x,p0.y,p0.z,ringC[0],ringC[1],ringC[2],ringC[3],0,0,0,1,0});
        particles.push_back({p1.x,p1.y,p1.z,ringC[0],ringC[1],ringC[2],ringC[3],0,0,0,1,0});
      }
    } else if (event.className == "CTEFireBullets" && event.hasDirection) {
      DirectX::XMFLOAT3 d(event.direction[0], event.direction[1], event.direction[2]);
      const float length = std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z);
      if (!std::isfinite(length) || length < 1e-4f) continue;
      d.x /= length; d.y /= length; d.z /= length;
      const auto a = normalize(event.origin[0] + d.x * age * 24.0f, event.origin[1] + d.y * age * 24.0f, event.origin[2] + d.z * age * 24.0f);
      const auto b = normalize(event.origin[0] + d.x * (age * 24.0f + 10.0f), event.origin[1] + d.y * (age * 24.0f + 10.0f), event.origin[2] + d.z * (age * 24.0f + 10.0f));
      constexpr float c[4] = {1.0f, 0.3f, 0.05f, 1.0f};
      particles.push_back({a.x,a.y,a.z,c[0],c[1],c[2],c[3],0,0,0,1,0});
      particles.push_back({b.x,b.y,b.z,c[0],c[1],c[2],c[3],0,0,0,1,0});
    }
    if (particles.size() >= 4096) break;
  }
  if (particles.empty()) return;
  if (!particleVertexBuffer_ || particleVertexCapacity_ < particles.size()) {
    const std::size_t grownPartCap = std::max<std::size_t>(
      std::max<std::size_t>(particles.size(), 1024u), particleVertexCapacity_ * 2u);
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(grownPartCap * sizeof(WorldVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> particleBufferResultTemporary;
    const HRESULT particleBufferResult = resourceFaultHit("overlay.particle.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, particleBufferResultTemporary.GetAddressOf());
    if (FAILED(particleBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=overlay.particle.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
        static_cast<unsigned long>(particleBufferResult), particles.size());
      std::fflush(stderr);
      return;
    }
    particleVertexBuffer_ = std::move(particleBufferResultTemporary);
    particleVertexCapacity_ = grownPartCap;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(particleVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return;
  std::memcpy(mapped.pData, particles.data(), particles.size() * sizeof(WorldVertex));
  context_->Unmap(particleVertexBuffer_.Get(), 0);
  particleVertexCount_ = static_cast<UINT>(particles.size());
}

void Renderer::setOverlayDrawList(const OverlayDrawList& list) {
  // Stored, not drawn: the pass runs inside draw(), in its own slot, and a
  // caller must be able to submit on a sampled tick and keep drawing between
  // samples. The index is the depth mode, so the two lists cannot overwrite
  // each other.
  const std::size_t slot = list.depth == OverlayDepthMode::DepthTested ? 1u : 0u;
  overlayLists_[slot] = list;
  // Rebuilt from BOTH stored lists. A rebuild that read only the list just
  // handed in would erase the other mode buffers, so the second submission of
  // one frame would silently delete the first -- the failure the contract rule
  // "one list per depth mode, two lists per frame" (v1, T53 requirement (c))
  // exists to make impossible.
  rebuildOverlayBuffers();
}

void Renderer::rebuildOverlayBuffers() {
  overlayInstanceCount_ = 0;
  overlayInstances_.clear();
  // D1: the identity rows describe the buffer built below, so they are cleared with
  // it. A stale row would attribute this frame's silhouettes to last frame's slots.
  overlayInstanceIdentity_.clear();
  // A1d: the silhouette rows hashes describe this buffer too; a stale hash would
  // vouch for a silhouette this rebuild did not produce.
  overlayModelUploadedRowsHash_.clear();
  overlayLineVertexCount_ = 0;
  overlayLineVertexCountByDepth_[0] = 0;
  overlayLineVertexCountByDepth_[1] = 0;
  overlayLineStartByDepth_[0] = 0;
  overlayLineStartByDepth_[1] = 0;
  overlayDrawRanges_.clear();
  if (!device_ || !context_ || !worldBoundsValid_) return;

  const auto normalize = [this](float x, float y, float z) {
    return DirectX::XMFLOAT3((x - worldCenterX_) * worldHorizontalScale_,
      (y - worldCenterY_) * worldHorizontalScale_,
      (z - worldMinZ_) * worldHorizontalScale_ + 0.1f);
  };
  EntityModelWorldMap world;
  world.centerX = worldCenterX_;
  world.centerY = worldCenterY_;
  world.minZ = worldMinZ_;
  world.horizontalScale = worldHorizontalScale_;
  world.zScale = worldHorizontalScale_;
  constexpr std::size_t maxInstances = 96;

  // ---- silhouettes, one bucket per (mode, mesh) --------------------------
  struct Bucket {
    ID3D11Buffer* vertexBuffer = nullptr;
    ID3D11Buffer* indexBuffer = nullptr;
    UINT vertexCount = 0;
    OverlayDepthMode depth = OverlayDepthMode::XRay;
    std::vector<EntityModelInstanceGpu> items;
  };

  static thread_local std::vector<EntityModelInstanceGpu> packed;
  static thread_local std::vector<Bucket> buckets;
  static thread_local std::unordered_map<const EntityModelMesh*, std::size_t> bucketOf;
  packed.clear();
  std::size_t activeBuckets = 0;
  std::size_t accepted = 0;
  for (std::size_t slot = 0; slot < 2 && accepted < maxInstances; ++slot) {
    const OverlayDrawList& list = overlayLists_[slot];
    if (!list.enabled) continue;
    // Keyed per mode, so one mesh drawn in both modes stays two draws with two
    // depth modes instead of collapsing into whichever list came first.
    bucketOf.clear();
    for (const auto& item : list.items) {
      if (item.kind != OverlayPrimitiveKind::Silhouette) continue;
      if (accepted >= maxInstances) break;
      if (item.cacheKey.empty()) continue;
      const auto mesh = entityModelMeshes_.find(item.cacheKey);
      if (mesh == entityModelMeshes_.end() || !mesh->second.vertexBuffer
          || mesh->second.vertexCount < 3 || (mesh->second.vertexCount % 3) != 0) continue;
      // A1d: a silhouette is the body's outline, so it is built by the body's
      // rule -- entityDrawSkipsPermutation with the skinned term, exactly as
      // native_renderer_entity.cpp builds the mesh underneath it. The old call
      // omitted the term and always kept the Y-up permutation, while an animated
      // body dropped it, so the two placements disagreed by that permutation.
      // Decided before the rows because it IS part of the placement rule now.
      const bool skinned = item.skinned && item.boneCount > 0
        && static_cast<std::size_t>(item.boneOffset) + item.boneCount <= entityBoneMatrixCount_;
      EntityModelInstanceRows rows;
      if (!buildEntityModelInstanceRows(item.origin, item.angles, item.hasAngles, world, rows,
            entityDrawSkipsPermutation(false, skinned))) continue;
      const auto inserted = bucketOf.emplace(&mesh->second, activeBuckets);
      if (inserted.second) {
        if (activeBuckets >= buckets.size()) buckets.emplace_back();
        Bucket& created = buckets[activeBuckets++];
        created.vertexBuffer = mesh->second.vertexBuffer.Get();
        created.indexBuffer = mesh->second.indexBuffer.Get();
        created.vertexCount = mesh->second.vertexCount;
        created.depth = list.depth;
        created.items.clear();
      }
      EntityModelInstanceGpu gpu{};
      for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) gpu.position[row][column] = rows.positionRows[row * 4 + column];
        for (int column = 0; column < 3; ++column) gpu.normal[row][column] = rows.normalRows[row * 3 + column];
      }
      gpu.color[0] = item.color.rgba[0];
      gpu.color[1] = item.color.rgba[1];
      gpu.color[2] = item.color.rgba[2];
      gpu.color[3] = item.color.rgba[3];
      // Skinning is advertised only when the matrices for it were uploaded, the
      // same rule the entity pass follows: an instance that indexes past the
      // buffer is drawn unskinned rather than reading another entity bones. The
      // decision itself is made above, where the rows are built.
      if (skinned) {
        gpu.boneOffset = item.boneOffset;
        gpu.skinEnabled = 1u;
        gpu.padding[0] = item.boneCount;
      }
      // T52 D1 attribution (2026-10-23): the entity index travels INTO the GPU
      // record so it can be read back out of the buffer the draw call consumes.
      // padding[1] is a slot the 128-byte layout already has, so the stride and
      // every static_assert above are untouched. The question this answers is the
      // one the pixel readings cannot: whether the instance the GPU draws is the
      // instance the CPU published a box for.
      gpu.padding[1] = item.entityIndex;
      // A1d: the rows the GPU will consume, hashed for the reason the entity pass
      // hashes its own (G-2): the trace can then prove the silhouette it measured
      // is the one that reached the buffer, not merely one built by the same
      // recipe. One entry per entity -- a second silhouette for the same entity
      // describes the same placement, and the last write is that placement.
      overlayModelUploadedRowsHash_[item.entityIndex] = hashEntityModelInstanceRows(rows);
      // Keep the identity and the origin alongside the GPU record, in the same
      // order, so range.instanceStart indexes both tables.
      OverlayInstanceRecord cpu;
      cpu.entityIndex = item.entityIndex;
      cpu.team = item.team;
      cpu.origin[0] = item.origin[0];
      cpu.origin[1] = item.origin[1];
      cpu.origin[2] = item.origin[2];
      // What the box will be computed from, recorded next to it.
      {
        std::uint32_t hash = 2166136261u;
        for (const char character : item.cacheKey) {
          hash ^= static_cast<std::uint32_t>(static_cast<unsigned char>(character));
          hash *= 16777619u;
        }
        cpu.meshKeyHash = hash;
      }
      cpu.meshVertexCount = mesh->second.vertexCount;
      cpu.skinned = skinned ? 1u : 0u;
      for (int axis = 0; axis < 3; ++axis) {
        cpu.meshBoundsMin[axis] = mesh->second.boundsMin[axis];
        cpu.meshBoundsMax[axis] = mesh->second.boundsMax[axis];
      }
      // Both mesh->second.boundsMin/Max and mesh->second.cpuPositions hold raw
      // Y-up bind-pose VVD coordinates, whereas `rows` skips the Y-up -> Z-up
      // permutation whenever GPU skinning already bakes poseToBone into the
      // bone matrices (`entityDrawSkipsPermutation(false, skinned)`). Transform
      // bind-pose bounds and vertices through the unpermuted-skipped `bindRows`
      // (`sourceModelSpace = false`) so published CPU boxes stand upright with
      // the player instead of rotating 90 degrees onto their side.
      EntityModelInstanceRows bindRows = rows;
      if (entityDrawSkipsPermutation(false, skinned)) {
        if (!buildEntityModelInstanceRows(item.origin, item.angles, item.hasAngles, world, bindRows, false)) {
          bindRows = rows;
        }
      }
      // The mesh's own box, through the bind-pose placement rows.
      for (int axis = 0; axis < 3; ++axis) {
        cpu.worldMin[axis] = 1.0e30f;
        cpu.worldMax[axis] = -1.0e30f;
      }
      for (int corner = 0; corner < 8; ++corner) {
        const float modelPoint[3] = {
          (corner & 1) ? mesh->second.boundsMax[0] : mesh->second.boundsMin[0],
          (corner & 4) ? mesh->second.boundsMax[1] : mesh->second.boundsMin[1],
          (corner & 2) ? mesh->second.boundsMax[2] : mesh->second.boundsMin[2],
        };
        for (int axis = 0; axis < 3; ++axis) {
          const float* row = &bindRows.positionRows[axis * 4];
          const float worldComponent = row[0] * modelPoint[0] + row[1] * modelPoint[1]
            + row[2] * modelPoint[2] + row[3];
          cpu.worldMin[axis] = std::min(cpu.worldMin[axis], worldComponent);
          cpu.worldMax[axis] = std::max(cpu.worldMax[axis], worldComponent);
        }
      }
      for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) {
          cpu.rows[row * 4 + column] = bindRows.positionRows[row * 4 + column];
        }
      }
      cpu.vertexPositions = mesh->second.cpuPositions.data();
      cpu.vertexPositionCount = static_cast<std::uint32_t>(mesh->second.cpuPositions.size() / 3);
      overlayInstances_.push_back(cpu);
      buckets[inserted.first->second].items.push_back(gpu);
      ++accepted;
    }
  }
  if (accepted > 0) {
    if (packed.capacity() < accepted) packed.reserve(accepted);
    for (std::size_t bucketIndex = 0; bucketIndex < activeBuckets; ++bucketIndex) {
      auto& bucket = buckets[bucketIndex];
      if (bucket.items.empty()) continue;
      OverlayDrawRange range;
      range.vertexBuffer = bucket.vertexBuffer;
      range.indexBuffer = bucket.indexBuffer;
      range.vertexCount = bucket.vertexCount;
      range.instanceStart = static_cast<UINT>(packed.size());
      range.instanceCount = static_cast<UINT>(bucket.items.size());
      range.depth = bucket.depth;
      packed.insert(packed.end(), bucket.items.begin(), bucket.items.end());
      overlayDrawRanges_.push_back(range);
    }
  }
  if (!packed.empty()) {
    if (!overlayInstanceBuffer_ || overlayInstanceCapacity_ < packed.size()) {
      D3D11_BUFFER_DESC description{};
      const auto capacity = std::max<std::size_t>({packed.size(), std::size_t{32}, overlayInstanceCapacity_ + overlayInstanceCapacity_ / 2});
      description.ByteWidth = static_cast<UINT>(capacity * sizeof(EntityModelInstanceGpu));
      description.Usage = D3D11_USAGE_DYNAMIC;
      description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      // F0-c: the replacement is built in a temporary and swapped in only once
      // the device accepted it. Releasing the old buffer as an argument to
      // CreateBuffer -- which is what this did -- destroys it before the call is
      // even attempted, so a refusal leaves no buffer at all while the capacity
      // still claims there is one.
      Microsoft::WRL::ComPtr<ID3D11Buffer> instanceBufferResultTemporary;
      const HRESULT instanceBufferResult = resourceFaultHit("overlay.instance.createbuffer")
        ? static_cast<HRESULT>(E_OUTOFMEMORY)
        : device_->CreateBuffer(&description, nullptr, instanceBufferResultTemporary.GetAddressOf());
      if (FAILED(instanceBufferResult)) {
        ++resourceRefusals_;
        std::fprintf(stderr,
          "[renderer-resource] refuse surface=overlay.instance.createbuffer kind=create hresult=0x%08lX instances=%zu\n",
          static_cast<unsigned long>(instanceBufferResult), packed.size());
        std::fflush(stderr);
        overlayDrawRanges_.clear();
        return;
      }
      overlayInstanceBuffer_ = std::move(instanceBufferResultTemporary);
      overlayInstanceCapacity_ = capacity;
    }
    if (!overlayInstanceBuffer_) { overlayDrawRanges_.clear(); return; }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(overlayInstanceBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
      overlayDrawRanges_.clear();
      return;
    }
    std::memcpy(mapped.pData, packed.data(), packed.size() * sizeof(EntityModelInstanceGpu));
    context_->Unmap(overlayInstanceBuffer_.Get(), 0);
    overlayInstanceCount_ = packed.size();
    // ---- T52 D1: read the identity back out of the buffer being drawn ------
    // The CPU records the gate publishes boxes from and this GPU buffer are filled
    // from one vector, in one order -- that is the ASSUMPTION D1 puts in doubt
    // (four blobs, fourteen published boxes, 60 of 484 pixels inside any of them).
    // Reading the entity index back out of the vertex buffer proves which entity
    // each drawn instance actually carries, or fails to.
    {
      D3D11_BUFFER_DESC readback{};
      // CopyResource needs the SAME size as the source buffer, which is allocated at
      // capacity (>= packed.size()), not at the packed size. With the packed size the
      // copy fails, the readback is empty, and the section that asserts on it reads
      // zero instances -- a measurement that did not happen.
      readback.ByteWidth = static_cast<UINT>(overlayInstanceCapacity_ * sizeof(EntityModelInstanceGpu));
      readback.Usage = D3D11_USAGE_STAGING;
      readback.BindFlags = 0;
      readback.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
      if (SUCCEEDED(device_->CreateBuffer(&readback, nullptr, staging.GetAddressOf()))) {
        context_->CopyResource(staging.Get(), overlayInstanceBuffer_.Get());
        D3D11_MAPPED_SUBRESOURCE back{};
        if (SUCCEEDED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &back)) && back.pData) {
          const auto* drawn = static_cast<const EntityModelInstanceGpu*>(back.pData);
          overlayInstanceIdentity_.reserve(packed.size());
          for (std::size_t index = 0; index < packed.size(); ++index) {
            overlayInstanceIdentity_.emplace_back(
              drawn[index].padding[1], packed[index].padding[1]);
          }
          // T52 (2026-10-23c): the same readback one level deeper. D1's residue is now
          // a question about the TRANSFORM, not about the identity: the box the pass
          // publishes is rows*vertex projected with the frame mvp, and if the rows in
          // the buffer the draw consumes differ from the rows the box used, the two
          // describe different objects. First instance only -- four floats are enough
          // to show agreement or its absence, and the trace stays readable.
          if (!packed.empty()) {
            for (int column = 0; column < 4; ++column) {
              overlayInstanceRow0Gpu_[column] = drawn[0].position[0][column];
              overlayInstanceRow0Cpu_[column] = packed[0].position[0][column];
            }
            overlayInstanceRow0Valid_ = true;
          }
          context_->Unmap(staging.Get(), 0);
        }
      }
    }
  }

  // ---- lines and markers, one contiguous range per depth mode -------------
  // Built into the SAME pass so they share its depth mode per list and its
  // restore discipline. The vertices are in world space already, converted with
  // the same map-to-box transform every other world vertex uses.
  std::vector<WorldVertex> lineVertices;
  for (std::size_t slot = 0; slot < 2; ++slot) {
    const OverlayDrawList& list = overlayLists_[slot];
    const UINT rangeStart = static_cast<UINT>(lineVertices.size());
    if (list.enabled) {
      for (const auto& item : list.items) {
        if (item.kind == OverlayPrimitiveKind::Silhouette) continue;
        const DirectX::XMFLOAT3 startPoint = normalize(item.start[0], item.start[1], item.start[2]);
        const DirectX::XMFLOAT3 endPoint = normalize(item.end[0], item.end[1], item.end[2]);
        const auto vertex = [&](const DirectX::XMFLOAT3& p) {
          return WorldVertex{p.x, p.y, p.z, item.color.rgba[0], item.color.rgba[1],
            item.color.rgba[2], item.color.rgba[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
        };
        lineVertices.push_back(vertex(startPoint));
        lineVertices.push_back(vertex(endPoint));
        if (item.kind == OverlayPrimitiveKind::Marker) {
          // A three-axis cross, the same shape the fallback markers use, so a
          // marker reads as a point in space rather than as a short segment.
          constexpr float extent = 8.0f;
          const DirectX::XMFLOAT3 axes[3] = {
            normalize(item.start[0] + extent, item.start[1], item.start[2]),
            normalize(item.start[0], item.start[1] + extent, item.start[2]),
            normalize(item.start[0], item.start[1], item.start[2] + extent),
          };
          for (const auto& axis : axes) { lineVertices.push_back(vertex(startPoint)); lineVertices.push_back(vertex(axis)); }
        }
        if (lineVertices.size() >= 32768u) break;
      }
    }
    overlayLineStartByDepth_[slot] = rangeStart;
    overlayLineVertexCountByDepth_[slot] = static_cast<UINT>(lineVertices.size()) - rangeStart;
  }
  if (!lineVertices.empty()) {
    if (!overlayLineBuffer_ || overlayLineCapacity_ < lineVertices.size()) {
      D3D11_BUFFER_DESC description{};
      description.ByteWidth = static_cast<UINT>(lineVertices.size() * sizeof(WorldVertex));
      description.Usage = D3D11_USAGE_DYNAMIC;
      description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      // F0-c: the replacement is built in a temporary and swapped in only once
      // the device accepted it. Releasing the old buffer as an argument to
      // CreateBuffer -- which is what this did -- destroys it before the call is
      // even attempted, so a refusal leaves no buffer at all while the capacity
      // still claims there is one.
      Microsoft::WRL::ComPtr<ID3D11Buffer> lineBufferResultTemporary;
      const HRESULT lineBufferResult = resourceFaultHit("overlay.line.createbuffer")
        ? static_cast<HRESULT>(E_OUTOFMEMORY)
        : device_->CreateBuffer(&description, nullptr, lineBufferResultTemporary.GetAddressOf());
      if (FAILED(lineBufferResult)) {
        ++resourceRefusals_;
        std::fprintf(stderr,
          "[renderer-resource] refuse surface=overlay.line.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
          static_cast<unsigned long>(lineBufferResult), lineVertices.size());
        std::fflush(stderr);
        overlayLineVertexCount_ = 0;
        overlayLineStartByDepth_[0] = 0;
        overlayLineStartByDepth_[1] = 0;
        return;
      }
      overlayLineBuffer_ = std::move(lineBufferResultTemporary);
      overlayLineCapacity_ = lineVertices.size();
    }
    if (!overlayLineBuffer_) { overlayLineVertexCount_ = 0; overlayLineStartByDepth_[0] = 0; overlayLineStartByDepth_[1] = 0; return; }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(overlayLineBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
      overlayLineVertexCount_ = 0;
      overlayLineStartByDepth_[0] = 0;
      overlayLineStartByDepth_[1] = 0;
      return;
    }
    std::memcpy(mapped.pData, lineVertices.data(), lineVertices.size() * sizeof(WorldVertex));
    context_->Unmap(overlayLineBuffer_.Get(), 0);
    overlayLineVertexCount_ = static_cast<UINT>(lineVertices.size());
  }
}

// ===========================================================================
// P4 (2026-11-22): THE GAMEPLAY-EFFECTS PASS.
//
// Drawn after the overlay pass and before the ViewModel pass clears depth, so a
// beam or a flame is hidden by the wall in front of it and the weapon in first
// person is still drawn over it. It takes no framePassOrdinal_: the overlay's
// ordinal (6) is a contract number the gates read, and a pass that is off by
// default must not move it.
//
// The list is stored by setGameplayFx and turned into quads here because a
// camera-facing quad needs THIS pane's camera; building it at set time would
// face the first pane's camera in a split frame.
// ===========================================================================
static_assert(offsetof(WorldVertex, r) == 12, "gameplay fx input layout: COLOR at 12");
static_assert(offsetof(WorldVertex, u) == 28, "gameplay fx input layout: TEXCOORD at 28");

void Renderer::setGameplayFx(const GameplayFxDrawList& list) {
  gameplayFxList_ = list;
}

bool Renderer::drawGameplayFxPass(const DirectX::XMFLOAT4X4& mvp,
                                  const DirectX::XMFLOAT2* viewModelMuzzleNdc) {
  gameplayFxReading_ = GameplayFxPassReading{};
  if (!gameplayFxList_.enabled) return false;
  if (gameplayFxList_.sprites.empty() && gameplayFxList_.ribbons.empty()) return false;
  if (!device_ || !context_ || !worldBoundsValid_ || worldDiagnosticIsolation_) return false;
  if (!gameplayFxVertexShader_ || !gameplayFxPixelShader_ || !gameplayFxInputLayout_
      || !overlayConstants_ || !overlayDepthTestedState_ || !overlayRasterizerState_
      || !mapAdditiveBlendState_ || !worldAlphaBlendState_) {
    return false;
  }
  const float fxScale = worldHorizontalScale_;
  const auto normalize = [this, fxScale](const float p[3]) {
    return DirectX::XMFLOAT3((p[0] - worldCenterX_) * fxScale, (p[1] - worldCenterY_) * fxScale,
      (p[2] - worldMinZ_) * fxScale + 0.1f);
  };
  using DirectX::XMFLOAT3;
  const auto addv = [](XMFLOAT3 a, XMFLOAT3 b) { return XMFLOAT3(a.x + b.x, a.y + b.y, a.z + b.z); };
  const auto subv = [](XMFLOAT3 a, XMFLOAT3 b) { return XMFLOAT3(a.x - b.x, a.y - b.y, a.z - b.z); };
  const auto mulv = [](XMFLOAT3 a, float s) { return XMFLOAT3(a.x * s, a.y * s, a.z * s); };
  const auto crossv = [](XMFLOAT3 a, XMFLOAT3 b) {
    return XMFLOAT3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
  };
  const auto unitv = [](XMFLOAT3 a, XMFLOAT3 fallback) {
    const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return (l > 1.0e-8f && std::isfinite(l)) ? XMFLOAT3(a.x / l, a.y / l, a.z / l) : fallback;
  };
  const XMFLOAT3 eye(frameEye_[0], frameEye_[1], frameEye_[2]);
  const XMFLOAT3 forward = unitv(XMFLOAT3(frameForward_[0], frameForward_[1], frameForward_[2]), XMFLOAT3(1.0f, 0.0f, 0.0f));
  const XMFLOAT3 right = unitv(XMFLOAT3(frameRight_[0], frameRight_[1], frameRight_[2]), XMFLOAT3(0.0f, 1.0f, 0.0f));
  const XMFLOAT3 up = unitv(crossv(forward, right), XMFLOAT3(0.0f, 0.0f, 1.0f));

  // Two groups, each one contiguous range: alpha-blended (smoke, bubbles) first,
  // then additive (fire, beams, sparks) over it.
  std::vector<WorldVertex> groups[2];
  constexpr std::size_t kMaxVertices = 98304;
  const auto vertex = [](XMFLOAT3 p, const float c[4], float u, float v, float isFlame, float isRing) {
    WorldVertex out{};
    out.x = p.x; out.y = p.y; out.z = p.z;
    out.r = c[0]; out.g = c[1]; out.b = c[2]; out.a = c[3];
    out.u = u; out.v = v;
    out.nx = isFlame; out.ny = isRing; out.nz = 1.0f;
    return out;
  };
  const auto quad = [&](std::vector<WorldVertex>& out, XMFLOAT3 p0, XMFLOAT3 p1, XMFLOAT3 p2, XMFLOAT3 p3,
                        const float c[4], bool ribbon, bool isFlame, bool isRing) {
    // p0..p3 counter-clockwise; the rasterizer culls nothing, so winding is free.
    const float u0 = ribbon ? 0.5f : 0.0f;
    const float u1 = ribbon ? 0.5f : 1.0f;
    const float fl = isFlame ? 1.0f : 0.0f;
    const float rg = isRing ? 1.0f : 0.0f;
    out.push_back(vertex(p0, c, u0, 0.0f, fl, rg));
    out.push_back(vertex(p1, c, u1, 0.0f, fl, rg));
    out.push_back(vertex(p2, c, u1, 1.0f, fl, rg));
    out.push_back(vertex(p0, c, u0, 0.0f, fl, rg));
    out.push_back(vertex(p2, c, u1, 1.0f, fl, rg));
    out.push_back(vertex(p3, c, u0, 1.0f, fl, rg));
  };
  std::size_t total = 0;
  for (const auto& sprite : gameplayFxList_.sprites) {
    if (total + 6 > kMaxVertices) { ++gameplayFxReading_.truncated; continue; }
    const XMFLOAT3 c = normalize(sprite.center);
    const float r = sprite.radius * fxScale;
    const float cs = std::cos(sprite.spin);
    const float sn = std::sin(sprite.spin);
    const XMFLOAT3 rAxis = addv(mulv(right, cs), mulv(up, sn));
    const XMFLOAT3 uAxis = subv(mulv(up, cs), mulv(right, sn));
    const XMFLOAT3 dx = mulv(rAxis, r);
    const XMFLOAT3 dy = mulv(uAxis, r);
    auto& out = groups[sprite.blend == FxBlend::Alpha ? 0 : 1];
    quad(out, subv(subv(c, dx), dy), subv(addv(c, dx), dy), addv(addv(c, dx), dy), addv(subv(c, dx), dy),
      sprite.color, false, sprite.isFlame, sprite.isRing);
    total += 6;
    ++gameplayFxReading_.sprites;
  }
  XMFLOAT3 muzzleDelta{};
  if (viewModelMuzzleNdc && viewModelWeaponState_.healingBeamOwner > 0) {
    const auto first = std::find_if(gameplayFxList_.ribbons.begin(), gameplayFxList_.ribbons.end(),
      [&](const FxRibbon& ribbon) {
        return ribbon.beamOwner == viewModelWeaponState_.healingBeamOwner
          && ribbon.beamMuzzleWeightA == 1.0f;
      });
    if (first != gameplayFxList_.ribbons.end()) {
      const auto from = normalize(first->a);
      const auto worldMvp = DirectX::XMLoadFloat4x4(&mvp);
      const auto clip = DirectX::XMVector3Transform(DirectX::XMLoadFloat3(&from), worldMvp);
      const float w = DirectX::XMVectorGetW(clip);
      if (w > 0.0f) {
        const float z = std::clamp(DirectX::XMVectorGetZ(clip) / w, 0.001f, 0.999999f);
        const auto ndc = DirectX::XMVectorSet(viewModelMuzzleNdc->x, viewModelMuzzleNdc->y, z, 1.0f);
        XMFLOAT3 muzzle;
        DirectX::XMStoreFloat3(&muzzle, DirectX::XMVector3TransformCoord(ndc,
          DirectX::XMMatrixInverse(nullptr, worldMvp)));
        if (std::isfinite(muzzle.x) && std::isfinite(muzzle.y) && std::isfinite(muzzle.z)) {
          muzzleDelta = subv(muzzle, from);
          gameplayFxReading_.viewModelBeamOwner = viewModelWeaponState_.healingBeamOwner;
        }
      }
    }
  }
  for (const auto& ribbon : gameplayFxList_.ribbons) {
    if (total + 6 > kMaxVertices) { ++gameplayFxReading_.truncated; continue; }
    XMFLOAT3 a = normalize(ribbon.a);
    XMFLOAT3 b = normalize(ribbon.b);
    if (viewModelMuzzleNdc && ribbon.beamOwner == viewModelWeaponState_.healingBeamOwner) {
      a = addv(a, mulv(muzzleDelta, ribbon.beamMuzzleWeightA));
      b = addv(b, mulv(muzzleDelta, ribbon.beamMuzzleWeightB));
    }
    const XMFLOAT3 along = subv(b, a);
    const XMFLOAT3 middle = mulv(addv(a, b), 0.5f);
    // Across the strip: perpendicular to both the strip and the line of sight,
    // so it is seen face-on from wherever the camera stands.
    const XMFLOAT3 side = unitv(crossv(along, subv(middle, eye)), right);
    const XMFLOAT3 half = mulv(side, 0.5f * ribbon.width * fxScale);
    auto& out = groups[ribbon.blend == FxBlend::Alpha ? 0 : 1];
    quad(out, subv(a, half), subv(b, half), addv(b, half), addv(a, half), ribbon.color, true, false, false);
    total += 6;
    ++gameplayFxReading_.ribbons;
  }
  if (total == 0) return false;

  std::vector<WorldVertex> vertices;
  vertices.reserve(total);
  vertices.insert(vertices.end(), groups[0].begin(), groups[0].end());
  vertices.insert(vertices.end(), groups[1].begin(), groups[1].end());
  if (!gameplayFxVertexBuffer_ || gameplayFxVertexCapacity_ < vertices.size()) {
    D3D11_BUFFER_DESC description{};
    const std::size_t capacity = std::max<std::size_t>(vertices.size(), 4096u);
    description.ByteWidth = static_cast<UINT>(capacity * sizeof(WorldVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    // F0-c: the replacement is built in a temporary and swapped in only once the
    // device accepted it, the rule every other dynamic buffer here follows.
    Microsoft::WRL::ComPtr<ID3D11Buffer> fxBufferTemporary;
    const HRESULT fxBufferResult = resourceFaultHit("gameplayfx.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, fxBufferTemporary.GetAddressOf());
    if (FAILED(fxBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=gameplayfx.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
        static_cast<unsigned long>(fxBufferResult), vertices.size());
      std::fflush(stderr);
      return false;
    }
    gameplayFxVertexBuffer_ = std::move(fxBufferTemporary);
    gameplayFxVertexCapacity_ = capacity;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(gameplayFxVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return false;
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(WorldVertex));
  context_->Unmap(gameplayFxVertexBuffer_.Get(), 0);

  struct FxConstantsData {
    DirectX::XMFLOAT4X4 mvp;
    DirectX::XMFLOAT4 cameraPositionAndExpand;
    DirectX::XMFLOAT4 mode;
  } constants{};
  if (!flameSpriteSrv_) {
    constexpr UINT kSize = 64;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kSize) * kSize * 4u, 255u);
    for (UINT y = 0; y < kSize; ++y) {
      for (UINT x = 0; x < kSize; ++x) {
        const float fx = (static_cast<float>(x) + 0.5f) / static_cast<float>(kSize) * 2.0f - 1.0f;
        const float fy = (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize) * 2.0f - 1.0f;
        const float r = std::sqrt(fx * fx + fy * fy);
        const float angle = std::atan2(fy, fx);
        const float turb = 0.82f + 0.18f * std::sin(angle * 3.0f + r * 5.0f) * std::cos(angle * 5.0f - r * 3.0f);
        const float alpha = std::clamp((1.0f - r) * turb, 0.0f, 1.0f);
        const float v = alpha * alpha;
        const std::size_t idx = (static_cast<std::size_t>(y) * kSize + x) * 4u;
        rgba[idx + 0] = 255u;
        rgba[idx + 1] = 255u;
        rgba[idx + 2] = 255u;
        rgba[idx + 3] = static_cast<std::uint8_t>(std::clamp(v * 255.0f, 0.0f, 255.0f));
      }
    }
    setFlameSpriteTexture(rgba, kSize, kSize);
  }
  const bool useSoftDepth = (depthCopyTexture_ && depthCopySrv_ && depthTexture_ && !multisampleScene_);
  if (useSoftDepth) {
    context_->CopyResource(depthCopyTexture_.Get(), depthTexture_.Get());
  }
  constants.mvp = mvp;
  constants.cameraPositionAndExpand = DirectX::XMFLOAT4(eye.x, eye.y, eye.z, 0.0f);
  constants.mode = DirectX::XMFLOAT4(0.0f, 0.0f, useSoftDepth ? 1.0f : 0.0f, 0.0f);
  context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &constants, 0, 0);

  const UINT stride = sizeof(WorldVertex), offset = 0;
  auto* buffer = gameplayFxVertexBuffer_.Get();
  auto* constantsBuffer = overlayConstants_.Get();
  context_->IASetInputLayout(gameplayFxInputLayout_.Get());
  context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(gameplayFxVertexShader_.Get(), nullptr, 0);
  context_->VSSetConstantBuffers(0, 1, &constantsBuffer);
  context_->PSSetShader(gameplayFxPixelShader_.Get(), nullptr, 0);
  context_->PSSetConstantBuffers(0, 1, &constantsBuffer);
  ID3D11ShaderResourceView* srvs[2] = {flameSpriteSrv_.Get(), useSoftDepth ? depthCopySrv_.Get() : nullptr};
  context_->PSSetShaderResources(0, 2, srvs);
  ID3D11SamplerState* fxSampler = sampler_.Get();
  context_->PSSetSamplers(0, 1, &fxSampler);
  context_->RSSetState(overlayRasterizerState_.Get());
  context_->OMSetDepthStencilState(overlayDepthTestedState_.Get(), 0);
  noteDepthState("gameplayfx:tested-nowrite");
  const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  const UINT alphaCount = static_cast<UINT>(groups[0].size());
  const UINT additiveCount = static_cast<UINT>(groups[1].size());
  if (alphaCount > 0) {
    context_->OMSetBlendState(worldAlphaBlendState_.Get(), blendFactor, 0xffffffffu);
    context_->Draw(alphaCount, 0);
    ++gameplayFxReading_.drawCalls;
  }
  if (additiveCount > 0) {
    context_->OMSetBlendState(mapAdditiveBlendState_.Get(), blendFactor, 0xffffffffu);
    context_->Draw(additiveCount, alphaCount);
    ++gameplayFxReading_.drawCalls;
  }
  ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
  context_->PSSetShaderResources(0, 2, nullSrvs);
  // Put back what the passes after this one expect: no blending, the world's
  // depth state, the world's rasterizer.
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  noteDepthState("gameplayfx-restore:write-all");
  context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get() : worldNoCullRasterizerState_.Get());
  gameplayFxReading_.vertices = vertices.size();
  gameplayFxReading_.drew = gameplayFxReading_.drawCalls > 0;
  return gameplayFxReading_.drew;
}

void Renderer::setHeatVignetteStrength(float strength, float timeSeconds) {
  heatVignetteStrength_ = std::clamp(strength, 0.0f, 1.0f);
  heatVignetteTime_ = timeSeconds;
}

void Renderer::setFlameSpriteTexture(const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  if (!device_ || rgba.empty() || width == 0 || height == 0) return;
  if (rgba.size() < static_cast<std::size_t>(width) * height * 4u) return;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_IMMUTABLE;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA initData{};
  initData.pSysMem = rgba.data();
  initData.SysMemPitch = width * 4u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  if (SUCCEEDED(device_->CreateTexture2D(&desc, &initData, tex.GetAddressOf()))
      && SUCCEEDED(device_->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()))) {
    flameSpriteTexture_ = std::move(tex);
    flameSpriteSrv_ = std::move(srv);
  }
}

bool Renderer::drawHeatVignettePass() {
  if (!settings_.burningVignette || !(heatVignetteStrength_ > 0.001f)) return false;
  if (!device_ || !context_ || !heatVignetteVertexShader_ || !heatVignettePixelShader_
      || !overlayConstants_ || !worldAlphaBlendState_ || !overlayRasterizerState_
      || !overlayDepthTestedState_) {
    return false;
  }
  struct HvConstantsData {
    DirectX::XMFLOAT4X4 mvp;
    DirectX::XMFLOAT4 cameraPositionAndExpand;
    DirectX::XMFLOAT4 mode;
  } constants{};
  constants.mode = DirectX::XMFLOAT4(heatVignetteStrength_, heatVignetteTime_, 0.0f, 0.0f);
  context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &constants, 0, 0);
  auto* cb = overlayConstants_.Get();
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(heatVignetteVertexShader_.Get(), nullptr, 0);
  context_->PSSetShader(heatVignettePixelShader_.Get(), nullptr, 0);
  context_->PSSetConstantBuffers(0, 1, &cb);
  context_->RSSetState(overlayRasterizerState_.Get());
  context_->OMSetDepthStencilState(overlayDepthTestedState_.Get(), 0);
  const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  context_->OMSetBlendState(worldAlphaBlendState_.Get(), blendFactor, 0xffffffffu);
  context_->Draw(3, 0);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get() : worldNoCullRasterizerState_.Get());
  return true;
}

// ===========================================================================
// A15: HITSCAN BULLET TRACER PASS
//
// §17.5 (2026-12-07): this pass used to draw a D3D11 LINELIST, and D3D11 has no
// line-width state, so a tracer was exactly one physical pixel at every
// resolution, distance and DPI. The segments are now stored as a list and
// expanded into world-space ribbons at DRAW time -- the same reason the
// gameplay-fx quads above are built here: a camera-facing strip needs THIS
// pane's camera (frameEye_), and a strip built in setBulletTracerSegments would
// face the first pane's camera in a split frame. The width is a world-space
// half width from bullet_tracer.cpp (UNVERIFIED; the rationale and the evidence
// gap sit next to the constant), so the strip thins with distance instead of
// staying one pixel wide forever.
// ===========================================================================
// Six vertices per segment: two triangles, three vertices each.
constexpr std::size_t kTracerVerticesPerSegment = 6;

void Renderer::setBulletTracerSegments(const std::vector<BulletTracerSegment>& segments,
  [[maybe_unused]] std::int32_t tick) {
  bulletTracerSegments_.clear();
  bulletTracerVertexCount_ = 0;
  bulletTracerSegmentCount_ = 0;
  if (!device_ || !context_ || !worldBoundsValid_ || segments.empty()) return;

  // Validation and storage only: the ribbon vertices are a function of the
  // camera, so they are built in drawBulletTracerPass (see the comment above).
  constexpr std::size_t kMaxSegments = 32768u / kTracerVerticesPerSegment;
  bulletTracerSegments_.reserve(std::min<std::size_t>(segments.size(), kMaxSegments));
  for (const auto& segment : segments) {
    if (!std::isfinite(segment.start[0]) || !std::isfinite(segment.start[1]) || !std::isfinite(segment.start[2])
        || !std::isfinite(segment.end[0]) || !std::isfinite(segment.end[1]) || !std::isfinite(segment.end[2])
        || !std::isfinite(segment.color[0]) || !std::isfinite(segment.color[1]) || !std::isfinite(segment.color[2])
        || !std::isfinite(segment.color[3]) || !std::isfinite(segment.endAlpha)
        || !std::isfinite(segment.halfWidth)) {
      continue;
    }
    const float startAlpha = std::clamp(segment.color[3], 0.0f, 1.0f);
    const float endAlpha = std::clamp(segment.endAlpha, 0.0f, 1.0f);
    if (startAlpha <= 0.0f && endAlpha <= 0.0f) continue;

    BulletTracerSegment stored = segment;
    stored.color[3] = startAlpha;
    stored.endAlpha = endAlpha;
    bulletTracerSegments_.push_back(stored);
    if (bulletTracerSegments_.size() >= kMaxSegments) break;
  }
  bulletTracerSegmentCount_ = bulletTracerSegments_.size();
  // What the pass would hand D3D11, not how many endpoints were stored.
  bulletTracerVertexCount_ = static_cast<UINT>(bulletTracerSegments_.size() * kTracerVerticesPerSegment);
}

bool Renderer::drawBulletTracerPass(const DirectX::XMFLOAT4X4& mvp) {
  if (!settings_.bulletTracer && !settings_.playerSightLines) return false;
  if (worldDiagnosticIsolation_ || !device_ || !context_ || !worldBoundsValid_) return false;
  if (bulletTracerSegments_.empty()) return false;
  if (!overlayLineVertexShader_ || !overlayPixelShader_ || !overlayLineInputLayout_
      || !overlayConstants_ || !overlayDepthTestedState_ || !overlayRasterizerState_
      || !worldAlphaBlendState_) {
    return false;
  }

  using DirectX::XMFLOAT3;
  const float fxScale = worldHorizontalScale_;
  const auto normalize = [this, fxScale](const float p[3]) {
    return XMFLOAT3((p[0] - worldCenterX_) * fxScale, (p[1] - worldCenterY_) * fxScale,
      (p[2] - worldMinZ_) * fxScale + 0.1f);
  };
  const auto addv = [](XMFLOAT3 a, XMFLOAT3 b) { return XMFLOAT3(a.x + b.x, a.y + b.y, a.z + b.z); };
  const auto subv = [](XMFLOAT3 a, XMFLOAT3 b) { return XMFLOAT3(a.x - b.x, a.y - b.y, a.z - b.z); };
  const auto mulv = [](XMFLOAT3 a, float s) { return XMFLOAT3(a.x * s, a.y * s, a.z * s); };
  const auto crossv = [](XMFLOAT3 a, XMFLOAT3 b) {
    return XMFLOAT3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
  };
  const auto unitv = [](XMFLOAT3 a, XMFLOAT3 fallback) {
    const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return (l > 1.0e-8f && std::isfinite(l)) ? XMFLOAT3(a.x / l, a.y / l, a.z / l) : fallback;
  };
  const XMFLOAT3 eye(frameEye_[0], frameEye_[1], frameEye_[2]);
  const XMFLOAT3 right = unitv(XMFLOAT3(frameRight_[0], frameRight_[1], frameRight_[2]),
    XMFLOAT3(0.0f, 1.0f, 0.0f));
  const auto vertex = [](XMFLOAT3 p, const float c[4]) {
    WorldVertex out{};
    out.x = p.x; out.y = p.y; out.z = p.z;
    out.r = c[0]; out.g = c[1]; out.b = c[2]; out.a = c[3];
    out.u = 0.0f; out.v = 0.0f;
    out.nx = 0.0f; out.ny = 0.0f; out.nz = 1.0f;
    return out;
  };

  // One ribbon per segment: a world-space strip of 2 * halfWidth around the
  // line, seen face-on from this pane's eye. The endpoints keep the pass's own
  // alpha ramp (0.9 * fade at the muzzle, 0.3 * fade at range), so the colour
  // contract is the LINELIST's -- only the geometry gained a width.
  std::vector<WorldVertex> vertices;
  vertices.reserve(bulletTracerSegments_.size() * kTracerVerticesPerSegment);
  for (const auto& segment : bulletTracerSegments_) {
    const XMFLOAT3 a = normalize(segment.start);
    const XMFLOAT3 b = normalize(segment.end);
    const XMFLOAT3 along = subv(b, a);
    const float alongLenSq = along.x * along.x + along.y * along.y + along.z * along.z;
    const XMFLOAT3 toEye = subv(eye, a);
    const float proj = alongLenSq > 1.0e-10f
      ? std::clamp((toEye.x * along.x + toEye.y * along.y + toEye.z * along.z) / alongLenSq, 0.0f, 1.0f)
      : 0.5f;
    const XMFLOAT3 closest = addv(a, mulv(along, proj));
    const XMFLOAT3 deltaEye = subv(closest, eye);
    const float dEye = std::sqrt(deltaEye.x * deltaEye.x + deltaEye.y * deltaEye.y + deltaEye.z * deltaEye.z);
    const float dEyeWorld = fxScale > 1.0e-8f ? (dEye / fxScale) : 100.0f;
    const float effectiveHalfWidth = std::clamp(dEyeWorld * 0.0022f, std::max(0.35f, segment.halfWidth * 0.55f), segment.halfWidth * 2.2f);
    // Across the strip: perpendicular to both the strip and the line of sight,
    // the same rule the gameplay-fx ribbons above use.
    const XMFLOAT3 side = unitv(crossv(along, deltaEye), right);
    const XMFLOAT3 half = mulv(side, effectiveHalfWidth * fxScale);
    const float startColour[4] = {segment.color[0], segment.color[1], segment.color[2], segment.color[3]};
    const float endColour[4] = {segment.color[0], segment.color[1], segment.color[2], segment.endAlpha};
    vertices.push_back(vertex(subv(a, half), startColour));
    vertices.push_back(vertex(subv(b, half), endColour));
    vertices.push_back(vertex(addv(b, half), endColour));
    vertices.push_back(vertex(subv(a, half), startColour));
    vertices.push_back(vertex(addv(b, half), endColour));
    vertices.push_back(vertex(addv(a, half), startColour));
  }
  if (vertices.empty()) return false;

  if (!bulletTracerVertexBuffer_ || bulletTracerVertexCapacity_ < vertices.size()) {
    const std::size_t grownTracerCap = std::max<std::size_t>(
      std::max<std::size_t>(vertices.size(), 512u), bulletTracerVertexCapacity_ * 2u);
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(grownTracerCap * sizeof(WorldVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> tracerBufferTemporary;
    const HRESULT tracerBufferResult = resourceFaultHit("overlay.bullettracer.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, tracerBufferTemporary.GetAddressOf());
    if (FAILED(tracerBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=overlay.bullettracer.createbuffer kind=create hresult=0x%08lX vertices=%zu\n",
        static_cast<unsigned long>(tracerBufferResult), vertices.size());
      std::fflush(stderr);
      return false;
    }
    bulletTracerVertexBuffer_ = std::move(tracerBufferTemporary);
    bulletTracerVertexCapacity_ = grownTracerCap;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(bulletTracerVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return false;
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(WorldVertex));
  context_->Unmap(bulletTracerVertexBuffer_.Get(), 0);
  bulletTracerVertexCount_ = static_cast<UINT>(vertices.size());

  struct TracerConstantsData {
    DirectX::XMFLOAT4X4 mvp;
    DirectX::XMFLOAT4 cameraPositionAndExpand;
    DirectX::XMFLOAT4 mode;
  } constants{};
  constants.mvp = mvp;
  constants.cameraPositionAndExpand = DirectX::XMFLOAT4(frameEye_[0], frameEye_[1], frameEye_[2], 0.0f);
  constants.mode = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
  context_->UpdateSubresource(overlayConstants_.Get(), 0, nullptr, &constants, 0, 0);

  const UINT stride = sizeof(WorldVertex);
  const UINT offset = 0;
  auto* buffer = bulletTracerVertexBuffer_.Get();
  auto* constantsBuffer = overlayConstants_.Get();
  context_->IASetInputLayout(overlayLineInputLayout_.Get());
  context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(overlayLineVertexShader_.Get(), nullptr, 0);
  context_->VSSetConstantBuffers(0, 1, &constantsBuffer);
  context_->PSSetShader(overlayPixelShader_.Get(), nullptr, 0);
  context_->PSSetConstantBuffers(0, 1, &constantsBuffer);
  context_->RSSetState(overlayRasterizerState_.Get());
  context_->OMSetDepthStencilState(overlayDepthTestedState_.Get(), 0);
  noteDepthState("bullettracer:tested-nowrite");
  const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  context_->OMSetBlendState(worldAlphaBlendState_.Get(), blendFactor, 0xffffffffu);
  context_->Draw(static_cast<UINT>(vertices.size()), 0);

  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  noteDepthState("bullettracer-restore:write-all");
  context_->RSSetState(worldBackfaceCull_ ? rasterizerState_.Get()
                                          : worldNoCullRasterizerState_.Get());
  return true;
}

} // namespace tf2::native
