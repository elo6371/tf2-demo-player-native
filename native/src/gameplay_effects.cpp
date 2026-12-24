#include "gameplay_effects.h"

#include "entity_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace tf2::native {
namespace {

constexpr float kPi = 3.14159265358979323846f;

// ---- property access ---------------------------------------------------------
// The same matching rule playback_hud.cpp uses (the bare name, or the name after
// a table prefix and a '.'), with one addition that matters for a draw list: when
// a property exists twice, the later write wins and equal ticks are broken by the
// name, so the choice never depends on unordered_map iteration order.
bool nameMatches(const std::string& name, const char* key) {
  const std::size_t length = std::strlen(key);
  if (name.size() == length) return name == key;
  if (name.size() < length + 1) return false;
  if (name.compare(name.size() - length, length, key) != 0) return false;
  return name[name.size() - length - 1] == '.';
}

const EntityPropertyValue* findValue(const EntityState& state, const char* key) {
  const EntityPropertyValue* best = nullptr;
  const std::string* bestName = nullptr;
  for (const auto& entry : state.properties) {
    if (!nameMatches(entry.first, key)) continue;
    if (best == nullptr || entry.second.lastWriteTick > best->lastWriteTick
        || (entry.second.lastWriteTick == best->lastWriteTick && entry.first < *bestName)) {
      best = &entry.second;
      bestName = &entry.first;
    }
  }
  return best;
}

bool readInt(const EntityState& state, const char* key, std::int64_t& out) {
  const EntityPropertyValue* value = findValue(state, key);
  if (value == nullptr) return false;
  if (value->type == SendPropType::Float) {
    if (!std::isfinite(value->x)) return false;
    out = static_cast<std::int64_t>(value->x);
    return true;
  }
  if (value->type != SendPropType::Int) return false;
  out = value->intValue;
  return true;
}

bool readFloat(const EntityState& state, const char* key, float& out) {
  const EntityPropertyValue* value = findValue(state, key);
  if (value == nullptr) return false;
  if (value->type == SendPropType::Int) {
    out = static_cast<float>(value->intValue);
    return true;
  }
  if (value->type != SendPropType::Float || !std::isfinite(value->x)) return false;
  out = value->x;
  return true;
}

bool readVector(const EntityState& state, const char* key, float out[3]) {
  const EntityPropertyValue* value = findValue(state, key);
  if (value == nullptr) return false;
  if (value->type == SendPropType::Vector) {
    if (!std::isfinite(value->x) || !std::isfinite(value->y) || !std::isfinite(value->z)) return false;
    out[0] = value->x;
    out[1] = value->y;
    out[2] = value->z;
    return true;
  }
  return false;
}

const char* className(const DemoNetworkSummary& summary, std::int32_t classId) {
  if (classId < 0) return nullptr;
  const auto index = static_cast<std::size_t>(classId);
  if (index < summary.serverClassNames.size() && !summary.serverClassNames[index].empty()) {
    return summary.serverClassNames[index].c_str();
  }
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.id == index) return schema.name.c_str();
  }
  return nullptr;
}

bool isPlayerClass(const char* name) {
  return name != nullptr && std::strcmp(name, "CTFPlayer") == 0;
}

// ---- deterministic noise -------------------------------------------------------
std::uint32_t mix(std::uint32_t value) {
  value ^= value >> 16;
  value *= 0x7feb352du;
  value ^= value >> 15;
  value *= 0x846ca68bu;
  value ^= value >> 16;
  return value;
}

std::uint32_t hash3(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
  return mix(a * 0x9e3779b9u ^ mix(b + 0x632be5abu) ^ mix(c * 0x85ebca6bu + 0x27d4eb2fu));
}

float unit(std::uint32_t h) {
  return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

float fract(float value) { return value - std::floor(value); }

// ---- small vector helpers --------------------------------------------------------
struct V3 { float x, y, z; };
V3 add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 scale(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 normalizeOr(V3 a, V3 fallback) {
  const float l = length(a);
  return (l > 1.0e-5f && std::isfinite(l)) ? scale(a, 1.0f / l) : fallback;
}
V3 lerp(V3 a, V3 b, float t) { return add(a, scale(sub(b, a), t)); }

// Source's angle convention: pitch positive looks DOWN, yaw 0 looks along +X.
V3 aimForward(float pitchDegrees, float yawDegrees) {
  const float p = pitchDegrees * (kPi / 180.0f);
  const float y = yawDegrees * (kPi / 180.0f);
  return {std::cos(p) * std::cos(y), std::cos(p) * std::sin(y), -std::sin(p)};
}
V3 flatRight(float yawDegrees) {
  const float y = yawDegrees * (kPi / 180.0f);
  return {std::sin(y), -std::cos(y), 0.0f};
}
V3 flatForward(float yawDegrees) {
  const float y = yawDegrees * (kPi / 180.0f);
  return {std::cos(y), std::sin(y), 0.0f};
}

V3 originOf(const FxPlayer& player) { return {player.origin[0], player.origin[1], player.origin[2]}; }

// The point a held weapon's business end sits at, in map units: a fixed offset
// from the feet origin along the view. Stated, not measured off a model -- the
// world weapon attachment is a later card (STATUS P1 "武器 attachment/bone A/B").
V3 muzzlePoint(const FxPlayer& player, float height, float forward, float right) {
  const float yaw = player.hasEye ? player.eyeYaw : 0.0f;
  return add(add(add(originOf(player), V3{0.0f, 0.0f, height}),
                 scale(flatForward(yaw), forward)), scale(flatRight(yaw), right));
}

void teamColor(std::int32_t team, float out[3]) {
  if (team == kFxTeamBlue) { out[0] = 0.30f; out[1] = 0.58f; out[2] = 1.00f; return; }
  if (team == kFxTeamRed) { out[0] = 1.00f; out[1] = 0.30f; out[2] = 0.22f; return; }
  out[0] = 0.85f; out[1] = 0.85f; out[2] = 0.85f;
}

void pushSprite(GameplayFxDrawList& list, V3 c, float radius, const float rgb[3], float alpha, FxBlend blend,
                float spin = 0.0f, bool isFlame = false, bool isRing = false) {
  if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z) || !(radius > 0.0f) || !(alpha > 0.0f)) return;
  FxSprite s;
  s.center[0] = c.x; s.center[1] = c.y; s.center[2] = c.z;
  s.radius = radius;
  s.color[0] = rgb[0]; s.color[1] = rgb[1]; s.color[2] = rgb[2]; s.color[3] = std::min(alpha, 1.0f);
  s.blend = blend;
  s.spin = spin;
  s.isFlame = isFlame;
  s.isRing = isRing;
  list.sprites.push_back(s);
}

void pushRibbon(GameplayFxDrawList& list, V3 a, V3 b, float width, const float rgb[3], float alpha,
                FxBlend blend, std::int32_t beamOwner = -1, float muzzleA = 0.0f, float muzzleB = 0.0f) {
  if (!std::isfinite(a.x) || !std::isfinite(b.x) || !std::isfinite(a.z) || !std::isfinite(b.z) || !(alpha > 0.0f)) return;
  FxRibbon r;
  r.a[0] = a.x; r.a[1] = a.y; r.a[2] = a.z;
  r.b[0] = b.x; r.b[1] = b.y; r.b[2] = b.z;
  r.width = std::max(width, 0.5f);
  r.color[0] = rgb[0]; r.color[1] = rgb[1]; r.color[2] = rgb[2]; r.color[3] = std::min(alpha, 1.0f);
  r.blend = blend;
  r.beamOwner = beamOwner;
  r.beamMuzzleWeightA = muzzleA;
  r.beamMuzzleWeightB = muzzleB;
  list.ribbons.push_back(r);
}

bool condBit(const FxPlayer& player, std::uint32_t bit) {
  if (!player.hasCond || bit >= 128u) return false;
  return ((player.cond[bit / 32u] >> (bit % 32u)) & 1u) != 0u;
}

// The beam, a quadratic curve that leaves the gun along the medic's aim and bends
// onto the target -- the shape the game draws when the medic looks away from the
// patient. Core + glow strips, and sparks travelling from medic to patient.
void buildBeam(GameplayFxDrawList& list, const FxPlayer& medic, const FxPlayer& target,
               const FxMedigun& gun, std::int32_t tick) {
  const V3 start = muzzlePoint(medic, 46.0f, 22.0f, 7.0f);
  const V3 end = add(originOf(target), V3{0.0f, 0.0f, 42.0f});
  const float distance = length(sub(end, start));
  if (!(distance > 1.0f) || distance > 720.0f) return;
  const V3 aim = medic.hasEye ? aimForward(medic.eyePitch, medic.eyeYaw)
                              : normalizeOr(sub(end, start), V3{1.0f, 0.0f, 0.0f});
  const V3 control = add(start, scale(aim, distance * 0.45f));
  const bool charged = gun.chargeRelease;
  float rgb[3];
  teamColor(medic.team, rgb);
  float core[3] = {0.55f + 0.45f * rgb[0], 0.55f + 0.45f * rgb[1], 0.55f + 0.45f * rgb[2]};
  constexpr int kSegments = 20;
  V3 previous = start;
  const float t0 = static_cast<float>(tick);
  for (int i = 1; i <= kSegments; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(kSegments);
    const float u = 1.0f - t;
    V3 point = add(add(scale(start, u * u), scale(control, 2.0f * u * t)), scale(end, t * t));
    // A gentle vertical shimmer, zero at both ends so the beam stays attached.
    point.z += 1.6f * std::sin(t * kPi) * std::sin(t0 * 0.35f + t * 9.0f + static_cast<float>(gun.entity));
    const float previousU = 1.0f - static_cast<float>(i - 1) / kSegments;
    pushRibbon(list, previous, point, charged ? 15.0f : 10.0f, rgb, charged ? 0.42f : 0.30f,
      FxBlend::Additive, medic.entity, previousU * previousU, u * u);
    pushRibbon(list, previous, point, charged ? 3.6f : 2.4f, core, 0.92f,
      FxBlend::Additive, medic.entity, previousU * previousU, u * u);
    previous = point;
  }
  const int sparks = charged ? 16 : 9;
  for (int i = 0; i < sparks; ++i) {
    const float t = fract(static_cast<float>(i) / static_cast<float>(sparks) + t0 * (charged ? 0.06f : 0.045f));
    const float u = 1.0f - t;
    const V3 point = add(add(scale(start, u * u), scale(control, 2.0f * u * t)), scale(end, t * t));
    pushSprite(list, point, charged ? 4.5f : 3.4f, core, 0.85f, FxBlend::Additive);
  }
  pushSprite(list, end, charged ? 16.0f : 10.0f, rgb, charged ? 0.32f : 0.22f, FxBlend::Additive);
  ++list.beams;
  if (charged) ++list.chargedBeams;
}

void flameColor(float age, bool crit, std::int32_t team, float out[3]) {
  if (crit) {
    const V3 start = (team == kFxTeamBlue) ? V3{0.118f, 0.588f, 1.000f} : V3{1.000f, 0.125f, 0.251f};
    const V3 end = (team == kFxTeamBlue) ? V3{0.722f, 0.941f, 1.000f} : V3{1.000f, 0.596f, 0.690f};
    const V3 c = lerp(start, end, std::clamp(age, 0.0f, 1.0f));
    out[0] = c.x; out[1] = c.y; out[2] = c.z;
    return;
  }
  // #FFF5C0 -> #FF7818 -> #B8220A
  const V3 stops[3] = {{1.000f, 0.961f, 0.753f}, {1.000f, 0.471f, 0.094f}, {0.722f, 0.133f, 0.039f}};
  const float pos[3] = {0.0f, 0.38f, 1.0f};
  V3 c = stops[2];
  for (int i = 0; i < 2; ++i) {
    if (age <= pos[i + 1]) {
      c = lerp(stops[i], stops[i + 1], (age - pos[i]) / (pos[i + 1] - pos[i]));
      break;
    }
  }
  out[0] = c.x; out[1] = c.y; out[2] = c.z;
}

void critColorRgb(std::int32_t team, bool miniCrit, float out[3]) {
  if (miniCrit) {
    out[0] = 1.000f; out[1] = 0.816f; out[2] = 0.220f;  // #FFD038
  } else if (team == kFxTeamBlue) {
    out[0] = 0.149f; out[1] = 0.533f; out[2] = 1.000f;  // #2688FF
  } else {
    out[0] = 1.000f; out[1] = 0.149f; out[2] = 0.149f;  // #FF2626
  }
}

void buildFlame(GameplayFxDrawList& list, const FxPlayer& pyro, const FxFlamethrower& gun,
                std::int32_t tick, float tickRate, const std::vector<FxProjectile>& projectiles) {
  const V3 aim = pyro.hasEye ? aimForward(pyro.eyePitch, pyro.eyeYaw) : V3{1.0f, 0.0f, 0.0f};
  const V3 side = normalizeOr(cross(aim, V3{0.0f, 0.0f, 1.0f}), V3{0.0f, 1.0f, 0.0f});
  const V3 lift = normalizeOr(cross(side, aim), V3{0.0f, 0.0f, 1.0f});
  const V3 muzzle = add(muzzlePoint(pyro, 40.0f, 0.0f, 9.0f), scale(aim, 30.0f));
  const auto entity = static_cast<std::uint32_t>(gun.entity);
  const float safeRate = std::max(tickRate, 1.0f);
  if (gun.firing()) {
    // Lightweight multi-layer Pyro volumetric flame cone:
    // 1) Blue-white nozzle plasma ignition core (age < 0.16)
    // 2) Helical vortex-curled incandescent orange/crimson flame billows (112 puffs)
    // 3) Glowing spinning embers + warm dark smoke curl at the tail
    constexpr int kParticles = 112;
    constexpr float kLifetimeSec = 0.46f;
    const float lifetimeTicks = std::max(8.0f, kLifetimeSec * safeRate);
    const V3 ownerVel = pyro.hasVelocity
      ? V3{pyro.velocity[0], pyro.velocity[1], pyro.velocity[2]}
      : V3{0.0f, 0.0f, 0.0f};
    const bool isCrit = gun.critFire || pyro.fullCrit;
    for (int i = 0; i < kParticles; ++i) {
      const auto index = static_cast<std::uint32_t>(i);
      const float phase = unit(hash3(entity, index, 0u));
      const float clock = static_cast<float>(tick) / lifetimeTicks + phase;
      const float age = fract(clock);
      const auto life = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(clock)) & 0x7fffffff);
      const std::uint32_t seed = hash3(entity, index, life + 1u);
      const float tSec = age * kLifetimeSec;
      const float dragFactor = (1.0f - std::exp(-2.35f * tSec)) / 2.35f;
      const float speed = 810.0f * (0.80f + 0.40f * unit(mix(seed ^ 0x1u)));
      const float reach = 8.0f + speed * dragFactor;
      const float spread = 2.5f + std::pow(age, 0.85f) * 48.0f;
      const float swirlDir = (i & 1) ? 1.0f : -1.0f;
      const float angle = 2.0f * kPi * unit(mix(seed ^ 0x2u)) + swirlDir * age * 4.2f;
      const float radial = spread * std::sqrt(unit(mix(seed ^ 0x3u)));
      V3 point = add(muzzle, scale(aim, reach));
      point = add(point, scale(ownerVel, 0.45f * dragFactor));
      point = add(point, scale(side, radial * std::cos(angle)));
      point = add(point, scale(lift, radial * std::sin(angle)));
      // Buoyant upward curl + gentle helical turbulence
      point.z += age * age * 54.0f;
      const float size = (5.5f + age * 31.0f) * (0.72f + 0.56f * unit(mix(seed ^ 0x4u)));
      const float spin = (unit(mix(seed ^ 0x5u)) - 0.5f) * 2.0f * kPi + swirlDir * age * 5.2f;
      float rgb[3];
      flameColor(age, isCrit, pyro.team, rgb);
      const float alpha = 0.58f * std::pow(std::max(0.0f, 1.0f - age), 0.68f);
      pushSprite(list, point, size, rgb, alpha, FxBlend::Additive, spin, true, false);
      if (isCrit && (i % 5) == 0) {
        float sparkRgb[3];
        critColorRgb(pyro.team, false, sparkRgb);
        pushSprite(list, point, size * 0.46f, sparkRgb, 0.84f * (1.0f - age), FxBlend::Additive, 0.0f, false, false);
      }
      if (age < 0.16f && (i % 2) == 0) {
        // Blue-white plasma ignition core near the nozzle (distinct TF2 flamethrower look)
        const float coreT = age / 0.16f;
        const float coreRgb[3] = {
          isCrit ? rgb[0] : (0.48f + 0.52f * coreT),
          isCrit ? rgb[1] : (0.82f + 0.16f * coreT),
          isCrit ? rgb[2] : (1.00f - 0.30f * coreT)
        };
        pushSprite(list, point, size * 0.62f, coreRgb, 0.66f * (1.0f - coreT * 0.7f),
                   FxBlend::Additive, spin * 0.5f, true, false);
      } else if (age > 0.35f && age < 0.88f && (i % 6) == 0) {
        // Bright glowing embers spinning off the flame body
        const float emberRgb[3] = {1.00f, 0.72f - 0.38f * age, 0.14f};
        const V3 emberOff = add(scale(side, std::cos(angle * 1.7f) * 10.0f * age),
                                V3{0.0f, 0.0f, 9.0f * age});
        pushSprite(list, add(point, emberOff), size * 0.22f, emberRgb,
                   0.85f * (1.0f - age), FxBlend::Additive, 0.0f, false, false);
      }
      if (age > 0.68f && (i % 2) == 0) {
        // Warm dark smoke curl at the dying tail
        const float smokeT = (age - 0.68f) / 0.32f;
        const float smoke[3] = {0.20f - 0.06f * smokeT, 0.16f - 0.04f * smokeT, 0.14f - 0.03f * smokeT};
        pushSprite(list, add(point, V3{0.0f, 0.0f, 9.0f * smokeT}), size * 1.30f, smoke,
                   0.26f * (1.0f - smokeT), FxBlend::Alpha, spin, false, false);
      }
    }
    // Dynamic blue-white + orange nozzle glow
    const float nozzleBlue[3] = {0.42f, 0.78f, 1.00f};
    pushSprite(list, muzzle, 11.0f, nozzleBlue, 0.55f, FxBlend::Additive, 0.0f, true, false);
    float glow[3];
    flameColor(0.05f, isCrit, pyro.team, glow);
    pushSprite(list, add(muzzle, scale(aim, 10.0f)), 20.0f, glow, 0.52f, FxBlend::Additive, 0.0f, true, false);
    ++list.flames;
  } else if (gun.airblast()) {
    const float cycleTicks = std::max(4.0f, 0.25f * safeRate);
    const float phase = fract(static_cast<float>(tick) / cycleTicks);
    const float white[3] = {0.94f, 0.97f, 1.00f};
    for (int ring = 0; ring < 3; ++ring) {
      const float ringPhase = fract(phase + static_cast<float>(ring) / 3.0f);
      const float reach = 18.0f + ringPhase * 96.0f;
      const float radius = 14.0f + ringPhase * 48.0f;
      const float alpha = 0.36f * (1.0f - ringPhase);
      const V3 center = add(muzzle, scale(aim, reach));
      pushSprite(list, center, radius, white, alpha, FxBlend::Additive, 0.0f, false, true);
    }
    for (int k = 0; k < 8; ++k) {
      const float angle = 2.0f * kPi * static_cast<float>(k) / 8.0f + phase * 0.4f;
      const V3 radialDir = add(scale(side, std::cos(angle)), scale(lift, std::sin(angle)));
      const V3 start = add(muzzle, add(scale(aim, 22.0f), scale(radialDir, 10.0f + phase * 24.0f)));
      const V3 end = add(start, add(scale(aim, 26.0f), scale(radialDir, 18.0f)));
      pushRibbon(list, start, end, 2.2f, white, 0.45f * (1.0f - phase), FxBlend::Additive);
    }
    bool deflectedNearby = false;
    for (const auto& proj : projectiles) {
      if (proj.deflected <= 0) continue;
      const V3 p{proj.origin[0], proj.origin[1], proj.origin[2]};
      if (length(sub(p, muzzle)) <= 280.0f) {
        deflectedNearby = true;
        break;
      }
    }
    if (deflectedNearby) {
      const float flash[3] = {1.00f, 0.92f, 0.62f};
      pushSprite(list, add(muzzle, scale(aim, 40.0f)), 32.0f, flash, 0.72f, FxBlend::Additive, 0.0f, false, true);
      ++list.airblastDeflections;
    }
    ++list.airblasts;
  }
}

void buildBurning(GameplayFxDrawList& list, const FxPlayer& player, std::int32_t tick) {
  const auto entity = static_cast<std::uint32_t>(player.entity);
  const V3 base = originOf(player);
  constexpr int kTorsoFlames = 10;
  for (int i = 0; i < kTorsoFlames; ++i) {
    const auto idx = static_cast<std::uint32_t>(i);
    const float phase = unit(hash3(entity, idx, 101u));
    const float clock = static_cast<float>(tick) / 18.0f + phase;
    const float age = fract(clock);
    const auto life = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(clock)) & 0x7fffffff);
    const std::uint32_t seed = hash3(entity, idx, life + 200u);
    const float angle = 2.0f * kPi * unit(mix(seed ^ 0x11u));
    const float rad = 6.0f + 8.0f * unit(mix(seed ^ 0x12u));
    const float z = 26.0f + age * 36.0f + 6.0f * unit(mix(seed ^ 0x13u));
    const V3 pos = add(base, V3{rad * std::cos(angle), rad * std::sin(angle), z});
    float rgb[3];
    flameColor(age * 0.85f, false, player.team, rgb);
    const float size = 9.0f + 8.0f * (1.0f - age);
    const float spin = (unit(mix(seed ^ 0x14u)) - 0.5f) * 6.283185f;
    pushSprite(list, pos, size, rgb, 0.55f * (1.0f - age), FxBlend::Additive, spin, true, false);
    if ((i % 3) == 0) {
      const float spark[3] = {1.00f, 0.85f, 0.40f};
      pushSprite(list, add(pos, V3{0.0f, 0.0f, 8.0f}), 2.5f, spark, 0.75f * (1.0f - age), FxBlend::Additive);
    }
  }
  ++list.burningFlames;
}

// Electric crackle around the weapon of a crit-boosted player: three short
// jagged arcs, resampled every ~0.06s, and a soft glow under them.
void buildKritz(GameplayFxDrawList& list, const FxPlayer& player, std::int32_t tick, float tickRate) {
  const V3 hand = muzzlePoint(player, 44.0f, 16.0f, 9.0f);
  const bool miniOnly = !player.fullCrit && player.miniCrit;
  float rgb[3];
  critColorRgb(player.team, miniOnly, rgb);
  const float bright[3] = {0.5f + 0.5f * rgb[0], 0.5f + 0.5f * rgb[1], 0.5f + 0.5f * rgb[2]};
  const auto entity = static_cast<std::uint32_t>(player.entity);
  const int stepTicks = std::max(1, static_cast<int>(std::lround(0.06f * std::max(tickRate, 1.0f))));
  const auto bucket = static_cast<std::uint32_t>((tick < 0 ? 0 : tick) / stepTicks);
  const std::uint32_t arcCount = miniOnly ? 2u : 3u;
  for (std::uint32_t arc = 0; arc < arcCount; ++arc) {
    std::uint32_t seed = hash3(entity, bucket, arc + 7u);
    V3 point = add(hand, V3{(unit(mix(seed ^ 1u)) - 0.5f) * 18.0f, (unit(mix(seed ^ 2u)) - 0.5f) * 18.0f,
                            (unit(mix(seed ^ 3u)) - 0.5f) * 18.0f});
    for (int step = 0; step < 5; ++step) {
      seed = mix(seed + 0x9e37u);
      const V3 jump = normalizeOr(V3{unit(mix(seed ^ 4u)) - 0.5f, unit(mix(seed ^ 5u)) - 0.5f,
                                     unit(mix(seed ^ 6u)) - 0.5f}, V3{0.0f, 0.0f, 1.0f});
      const V3 next = add(point, scale(jump, 5.0f));
      pushRibbon(list, point, next, miniOnly ? 0.9f : 1.15f, bright, 0.95f, FxBlend::Additive);
      point = next;
    }
  }
  pushSprite(list, hand, miniOnly ? 11.0f : 15.0f, rgb, miniOnly ? 0.18f : 0.25f, FxBlend::Additive);
  ++list.kritzSparks;
}

void buildProjectileFx(GameplayFxDrawList& list, const FxProjectile& proj, std::int32_t tick) {
  const V3 pos{proj.origin[0], proj.origin[1], proj.origin[2]};
  const V3 dir = normalizeOr(V3{proj.dir[0], proj.dir[1], proj.dir[2]}, V3{1.0f, 0.0f, 0.0f});
  float teamRgb[3];
  teamColor(proj.team, teamRgb);
  if (proj.critical) {
    critColorRgb(proj.team, false, teamRgb);
  } else if (proj.deflected > 0) {
    teamRgb[0] = 1.00f; teamRgb[1] = 0.88f; teamRgb[2] = 0.45f;
  }

  switch (proj.kind) {
    case FxProjectileKind::BallOfFire: {
      const float fireRgb[3] = {1.00f, 0.55f, 0.12f};
      const float coreRgb[3] = {1.00f, 0.94f, 0.72f};
      pushSprite(list, pos, 22.0f, fireRgb, 0.72f, FxBlend::Additive, static_cast<float>(tick) * 0.2f, true, false);
      pushSprite(list, pos, 12.0f, coreRgb, 0.85f, FxBlend::Additive, 0.0f, true, false);
      pushSprite(list, pos, 28.0f, fireRgb, 0.35f, FxBlend::Additive, 0.0f, false, true);
      break;
    }
    case FxProjectileKind::Rocket: {
      const V3 tail = sub(pos, scale(dir, 14.0f));
      const float exhaust[3] = {1.00f, 0.72f, 0.30f};
      const float smoke[3] = {0.35f, 0.35f, 0.35f};
      pushSprite(list, tail, proj.critical ? 14.0f : 9.0f, proj.critical ? teamRgb : exhaust,
                 0.70f, FxBlend::Additive, static_cast<float>(tick) * 0.25f, true, false);
      pushSprite(list, sub(pos, scale(dir, 24.0f)), 11.0f, smoke, 0.28f, FxBlend::Alpha);
      if (proj.critical || proj.deflected > 0) {
        pushSprite(list, pos, 18.0f, teamRgb, 0.42f, FxBlend::Additive);
      }
      break;
    }
    case FxProjectileKind::Pipebomb: {
      const bool isSticky = (proj.type == 1 || proj.type == 2);
      if (isSticky && proj.atRest) {
        const float pulse = 0.35f + 0.25f * std::sin(static_cast<float>(tick) * 0.22f + static_cast<float>(proj.entity));
        pushSprite(list, pos, 11.0f, teamRgb, pulse, FxBlend::Additive);
      } else {
        pushSprite(list, pos, proj.critical ? 15.0f : 9.0f, teamRgb,
                   proj.critical ? 0.48f : 0.26f, FxBlend::Additive);
      }
      break;
    }
    case FxProjectileKind::Flare: {
      const float flareRgb[3] = {1.00f, 0.45f, 0.14f};
      pushSprite(list, pos, 11.0f, proj.critical ? teamRgb : flareRgb, 0.78f, FxBlend::Additive, 0.0f, true, false);
      pushRibbon(list, pos, sub(pos, scale(dir, 22.0f)), 2.5f, proj.critical ? teamRgb : flareRgb,
                 0.55f, FxBlend::Additive);
      break;
    }
    case FxProjectileKind::Arrow: {
      pushRibbon(list, pos, sub(pos, scale(dir, 26.0f)), proj.critical ? 2.6f : 1.6f, teamRgb,
                 proj.critical ? 0.85f : 0.48f, FxBlend::Additive);
      if (proj.critical) pushSprite(list, pos, 8.0f, teamRgb, 0.55f, FxBlend::Additive);
      break;
    }
    case FxProjectileKind::EnergyBall:
    case FxProjectileKind::Other: {
      pushSprite(list, pos, proj.critical ? 16.0f : 11.0f, teamRgb, 0.62f, FxBlend::Additive);
      break;
    }
  }
  ++list.projectileFx;
}
}  // namespace

const char* medigunChargeKindName(MedigunChargeKind kind) {
  switch (kind) {
    case MedigunChargeKind::Uber: return "uber";
    case MedigunChargeKind::Kritz: return "kritz";
    case MedigunChargeKind::QuickFix: return "quickfix";
    case MedigunChargeKind::Vaccinator: return "vaccinator";
  }
  return "uber";
}

MedigunChargeKind medigunChargeKindForItem(std::int64_t itemDefinitionIndex) {
  switch (itemDefinitionIndex) {
    case 35: return MedigunChargeKind::Kritz;
    case 411: return MedigunChargeKind::QuickFix;
    case 998: return MedigunChargeKind::Vaccinator;
    default: return MedigunChargeKind::Uber;
  }
}

std::int32_t fxHandleIndex(std::int64_t handle) {
  if (handle < 0 || handle == 0xFFFFFFFFll) return -1;
  const auto index = static_cast<std::int32_t>(handle & 0x7FF);
  return index == 0x7FF ? -1 : index;
}

std::int32_t fxOwnerEntity(const EntityState& state) {
  std::int64_t handle = 0;
  if (readInt(state, "m_hOwnerEntity", handle)) {
    const std::int32_t index = fxHandleIndex(handle);
    if (index > 0) return index;
  }
  if (readInt(state, "m_hOwner", handle)) {
    const std::int32_t index = fxHandleIndex(handle);
    if (index > 0) return index;
  }
  return -1;
}

const FxPlayer* GameplayFxReading::player(std::int32_t entity) const {
  const auto found = std::lower_bound(players.begin(), players.end(), entity,
    [](const FxPlayer& row, std::int32_t wanted) { return row.entity < wanted; });
  if (found == players.end() || found->entity != entity) return nullptr;
  return &*found;
}

const FxMinigun* GameplayFxReading::minigunForPlayer(std::int32_t playerEntity) const {
  for (const FxMinigun& gun : miniguns) {
    if (gun.owner == playerEntity) return &gun;
  }
  return nullptr;
}

float spyCloakInvisibility(const FxPlayer& player, double serverSeconds) {
  if (!player.spy || !player.hasCond || !std::isfinite(serverSeconds)) return 0.0f;
  constexpr std::uint32_t kUrine = 24;
  constexpr std::uint32_t kStealthedUserBuff = 64;
  constexpr std::uint32_t kStealthedUserBuffFading = 66;
  const auto hasCondition = [&](std::uint32_t index) {
    return (player.cond[index / 32] & (1u << (index % 32))) != 0u;
  };
  const bool cloaked = hasCondition(kFxCondStealthed)
    || hasCondition(kStealthedUserBuff) || hasCondition(kStealthedUserBuffFading);
  const double remaining = std::max(0.0, player.cloakEndsAt - serverSeconds);
  const double fraction = cloaked ? 1.0 - remaining : remaining * 0.5;
  const double scale = hasCondition(kFxCondStealthedBlink) || hasCondition(kUrine) ? 0.85 : 1.0;
  return static_cast<float>(std::clamp(fraction * scale, 0.0, 1.0));
}

float spyViewModelInvisibility(float invisibility, bool blink) {
  if (blink) return 0.3f;
  if (invisibility < 0.01f) return 0.0f;
  return 0.22f + (0.5f - 0.22f) * invisibility;
}

GameplayFxReading readGameplayFx(const std::vector<EntityState>& states,
                                 const DemoNetworkSummary& summary,
                                 std::int32_t tick,
                                 FxUberSource source) {
  GameplayFxReading reading;
  reading.tick = tick;
  reading.source = source;
  enum class FxClass : std::uint8_t { None = 0, Player, Medigun, Flamethrower, Minigun, Projectile };
  static thread_local const ServerClassSchema* s_lastSchemaData = nullptr;
  static thread_local std::size_t s_lastSchemaCount = 0;
  static thread_local std::string s_firstSchemaName;
  static thread_local std::string s_lastSchemaName;
  static thread_local std::vector<FxClass> s_classKind;
  static thread_local std::vector<FxProjectileKind> s_projKind;
  const ServerClassSchema* curData = summary.serverClassSchemas.empty() ? nullptr : summary.serverClassSchemas.data();
  const std::size_t curCount = summary.serverClassSchemas.size();
  const bool schemaChanged = curData != s_lastSchemaData || curCount != s_lastSchemaCount
      || (curCount > 0 && (summary.serverClassSchemas.front().name != s_firstSchemaName
          || summary.serverClassSchemas.back().name != s_lastSchemaName));
  if (schemaChanged) {
    s_lastSchemaData = curData;
    s_lastSchemaCount = curCount;
    s_firstSchemaName = curCount > 0 ? summary.serverClassSchemas.front().name : std::string{};
    s_lastSchemaName = curCount > 0 ? summary.serverClassSchemas.back().name : std::string{};
    std::size_t maxClassId = curCount;
    for (const ServerClassSchema& schema : summary.serverClassSchemas) {
      if (static_cast<std::size_t>(schema.id) + 1u > maxClassId) {
        maxClassId = static_cast<std::size_t>(schema.id) + 1u;
      }
    }
    s_classKind.assign(maxClassId, FxClass::None);
    s_projKind.assign(maxClassId, FxProjectileKind::Other);
    for (const ServerClassSchema& schema : summary.serverClassSchemas) {
      if (schema.name.empty()) continue;
      const char* n = schema.name.c_str();
      if (isPlayerClass(n)) s_classKind[schema.id] = FxClass::Player;
      else if (std::strcmp(n, "CWeaponMedigun") == 0) s_classKind[schema.id] = FxClass::Medigun;
      else if (std::strcmp(n, "CTFFlameThrower") == 0) s_classKind[schema.id] = FxClass::Flamethrower;
      else if (std::strcmp(n, "CTFMinigun") == 0) s_classKind[schema.id] = FxClass::Minigun;
      else if (std::strncmp(n, "CTFProjectile_", 14) == 0 || std::strcmp(n, "CTFGrenadePipebombProjectile") == 0) {
        s_classKind[schema.id] = FxClass::Projectile;
        if (std::strcmp(n, "CTFProjectile_Rocket") == 0
            || std::strcmp(n, "CTFProjectile_SentryRocket") == 0) {
          s_projKind[schema.id] = FxProjectileKind::Rocket;
        } else if (std::strcmp(n, "CTFGrenadePipebombProjectile") == 0) {
          s_projKind[schema.id] = FxProjectileKind::Pipebomb;
        } else if (std::strcmp(n, "CTFProjectile_Flare") == 0) {
          s_projKind[schema.id] = FxProjectileKind::Flare;
        } else if (std::strcmp(n, "CTFProjectile_Arrow") == 0
                   || std::strcmp(n, "CTFProjectile_HealingBolt") == 0) {
          s_projKind[schema.id] = FxProjectileKind::Arrow;
        } else if (std::strcmp(n, "CTFProjectile_EnergyBall") == 0
                   || std::strcmp(n, "CTFProjectile_EnergyRing") == 0) {
          s_projKind[schema.id] = FxProjectileKind::EnergyBall;
        } else if (std::strcmp(n, "CTFProjectile_BallOfFire") == 0) {
          s_projKind[schema.id] = FxProjectileKind::BallOfFire;
        }
      }
    }
  }
  const auto& classKind = s_classKind;
  const std::size_t maxClassId = classKind.size();
  struct FxRanked {
    const EntityPropertyValue* value = nullptr;
    const std::string* name = nullptr;
    void consider(const std::string& n, const EntityPropertyValue& v) {
      if (value == nullptr || v.lastWriteTick > value->lastWriteTick
          || (v.lastWriteTick == value->lastWriteTick && n < *name)) {
        value = &v; name = &n;
      }
    }
  };
  auto asInt = [](const FxRanked& r, std::int64_t& out) -> bool {
    if (!r.value) return false;
    if (r.value->type == SendPropType::Float) { if (!std::isfinite(r.value->x)) return false; out = static_cast<std::int64_t>(r.value->x); return true; }
    if (r.value->type != SendPropType::Int) return false;
    out = r.value->intValue; return true;
  };
  auto asFloat = [](const FxRanked& r, float& out) -> bool {
    if (!r.value) return false;
    if (r.value->type == SendPropType::Int) { out = static_cast<float>(r.value->intValue); return true; }
    if (r.value->type != SendPropType::Float || !std::isfinite(r.value->x)) return false;
    out = r.value->x; return true;
  };
  auto asVec = [](const FxRanked& r, float out[3]) -> bool {
    if (!r.value || r.value->type != SendPropType::Vector) return false;
    if (!std::isfinite(r.value->x) || !std::isfinite(r.value->y) || !std::isfinite(r.value->z)) return false;
    out[0] = r.value->x; out[1] = r.value->y; out[2] = r.value->z; return true;
  };
  for (std::size_t index = 0; index < states.size(); ++index) {
    const EntityState& state = states[index];
    if (state.classId < 0 || static_cast<std::size_t>(state.classId) >= maxClassId || state.properties.empty()) continue;
    const FxClass kind = classKind[static_cast<std::size_t>(state.classId)];
    if (kind == FxClass::None) continue;
    const auto entity = static_cast<std::int32_t>(index);
    if (kind == FxClass::Player) {
      FxPlayer player;
      player.entity = entity;
      const ModelInstanceTransform transform = EntityFieldCache::transformFromFields(EntityFieldCache::pack(state));
      player.hasOrigin = transform.hasOrigin;
      for (int axis = 0; axis < 3; ++axis) player.origin[axis] = transform.origin[axis];
      player.hasEye = transform.hasAngles;
      player.eyePitch = transform.angles[0];
      player.eyeYaw = transform.angles[1];
      player.team = transform.hasTeam ? static_cast<std::int32_t>(transform.team) : 0;
      FxRanked vel, vel0, vel1, vel2, activeWep, cond0, condBits, cond1, cond2, cond3, cloakTime;
      for (const auto& entry : state.properties) {
        const std::string& pn = entry.first;
        if (pn.empty()) continue;
        switch (pn.back()) {
          case 'y': if (nameMatches(pn, "m_vecVelocity")) vel.consider(pn, entry.second); break;
          case ']':
            if (nameMatches(pn, "m_vecVelocity[0]")) vel0.consider(pn, entry.second);
            else if (nameMatches(pn, "m_vecVelocity[1]")) vel1.consider(pn, entry.second);
            else if (nameMatches(pn, "m_vecVelocity[2]")) vel2.consider(pn, entry.second);
            break;
          case 'n': if (nameMatches(pn, "m_hActiveWeapon")) activeWep.consider(pn, entry.second); break;
          case 'd': if (nameMatches(pn, "m_nPlayerCond")) cond0.consider(pn, entry.second); break;
          case 's': if (nameMatches(pn, "_condition_bits")) condBits.consider(pn, entry.second); break;
          case 'x': if (nameMatches(pn, "m_nPlayerCondEx")) cond1.consider(pn, entry.second); break;
          case '2': if (nameMatches(pn, "m_nPlayerCondEx2")) cond2.consider(pn, entry.second); break;
          case '3': if (nameMatches(pn, "m_nPlayerCondEx3")) cond3.consider(pn, entry.second); break;
          case 'e': if (nameMatches(pn, "m_flInvisChangeCompleteTime")) cloakTime.consider(pn, entry.second); break;
          default: break;
        }
      }
      if (asVec(vel, player.velocity)) {
        player.hasVelocity = true;
      } else {
        float vx = 0.0f, vy = 0.0f, vz = 0.0f;
        if (asFloat(vel0, vx) || asFloat(vel1, vy) || asFloat(vel2, vz)) {
          player.velocity[0] = vx; player.velocity[1] = vy; player.velocity[2] = vz;
          player.hasVelocity = true;
        }
      }
      std::int64_t handle = 0;
      if (asInt(activeWep, handle)) player.activeWeapon = fxHandleIndex(handle);
      std::int64_t word = 0;
      if (asInt(cond0, word)) { player.hasCond = true; player.cond[0] |= static_cast<std::uint32_t>(word & 0xFFFFFFFFll); }
      if (asInt(condBits, word)) { player.hasCond = true; player.cond[0] |= static_cast<std::uint32_t>(word & 0xFFFFFFFFll); }
      if (asInt(cond1, word)) { player.hasCond = true; player.cond[1] |= static_cast<std::uint32_t>(word & 0xFFFFFFFFll); }
      if (asInt(cond2, word)) { player.hasCond = true; player.cond[2] |= static_cast<std::uint32_t>(word & 0xFFFFFFFFll); }
      if (asInt(cond3, word)) { player.hasCond = true; player.cond[3] |= static_cast<std::uint32_t>(word & 0xFFFFFFFFll); }
      constexpr std::int64_t kSpyClass = 8;  // TF_CLASS_SPY, tf_shareddefs.h
      player.spy = transform.playerClass == kSpyClass;
      if (player.spy) asFloat(cloakTime, player.cloakEndsAt);
      reading.players.push_back(player);
    } else if (kind == FxClass::Medigun) {
      FxMedigun gun;
      gun.entity = entity;
      gun.owner = fxOwnerEntity(state);
      std::int64_t value = 0;
      if (readInt(state, "m_bHealing", value)) gun.healing = value != 0;
      if (readInt(state, "m_hHealingTarget", value)) gun.target = fxHandleIndex(value);
      if (readInt(state, "m_bChargeRelease", value)) gun.chargeRelease = value != 0;
      gun.hasChargeLevel = readFloat(state, "m_flChargeLevel", gun.chargeLevel);
      if (readInt(state, "m_iItemDefinitionIndex", value)) gun.itemDefinitionIndex = value;
      gun.kind = medigunChargeKindForItem(gun.itemDefinitionIndex);
      reading.mediguns.push_back(gun);
    } else if (kind == FxClass::Flamethrower) {
      FxFlamethrower gun;
      gun.entity = entity;
      gun.owner = fxOwnerEntity(state);
      std::int64_t value = 0;
      if (readInt(state, "m_iWeaponState", value)) gun.weaponState = value;
      if (readInt(state, "m_bCritFire", value)) gun.critFire = value != 0;
      reading.flamethrowers.push_back(gun);
    } else if (kind == FxClass::Minigun) {
      FxMinigun gun;
      gun.entity = entity;
      gun.owner = fxOwnerEntity(state);
      // A local with its own name so the mutation that drops this read has an
      // anchor that cannot match the flamethrower read above.
      std::int64_t weaponState = 0;
      if (readInt(state, "m_iWeaponState", weaponState)) {
        gun.hasWeaponState = true;
        gun.weaponState = weaponState;
      }
      reading.miniguns.push_back(gun);
    } else if (kind == FxClass::Projectile) {
      const ModelInstanceTransform transform = EntityModelResolver::extractTransform(state);
      if (!transform.hasOrigin) continue;
      FxProjectile proj;
      proj.entity = entity;
      proj.owner = fxOwnerEntity(state);
      proj.team = transform.hasTeam ? static_cast<std::int32_t>(transform.team) : 0;
      proj.classId = state.classId;
      for (int axis = 0; axis < 3; ++axis) proj.origin[axis] = transform.origin[axis];
      proj.kind = s_projKind[static_cast<std::size_t>(state.classId)];
      std::int64_t iv = 0;
      if (readInt(state, "m_bCritical", iv)) proj.critical = iv != 0;
      if (readInt(state, "m_iDeflected", iv)) {
        proj.deflected = static_cast<std::int32_t>(iv);
        proj.justDeflected = proj.deflected > 0;
      }
      if (readInt(state, "m_iType", iv)) proj.type = static_cast<std::int32_t>(iv);
      float vel[3] = {0.0f, 0.0f, 0.0f};
      if (readVector(state, "m_vInitialVelocity", vel) || readVector(state, "m_vecVelocity", vel)) {
        const V3 v{vel[0], vel[1], vel[2]};
        const float speed = length(v);
        if (speed < 8.0f) {
          proj.atRest = true;
        } else {
          const V3 d = scale(v, 1.0f / speed);
          proj.dir[0] = d.x; proj.dir[1] = d.y; proj.dir[2] = d.z;
          proj.hasDir = true;
        }
      } else if (transform.hasAngles) {
        const V3 d = aimForward(transform.angles[0], transform.angles[1]);
        proj.dir[0] = d.x; proj.dir[1] = d.y; proj.dir[2] = d.z;
        proj.hasDir = true;
      }
      reading.projectiles.push_back(proj);
    }
  }
  // players are already ascending (index order), which player() relies on.

  auto playerAt = [&reading](std::int32_t entity) -> FxPlayer* {
    const auto found = std::lower_bound(reading.players.begin(), reading.players.end(), entity,
      [](const FxPlayer& row, std::int32_t wanted) { return row.entity < wanted; });
    if (found == reading.players.end() || found->entity != entity) return nullptr;
    return &*found;
  };

  const bool useMedigun = source != FxUberSource::Condition;
  const bool useCond = source != FxUberSource::Medigun;
  for (auto& gun : reading.mediguns) {
    if (FxPlayer* owner = playerAt(gun.owner)) {
      gun.ownerActiveKnown = owner->activeWeapon >= 0;
      gun.ownerActive = owner->activeWeapon == gun.entity;
    }
    if (gun.healing && gun.target >= 0 && (gun.ownerActive || !gun.ownerActiveKnown)) ++reading.healingBeams;
    if (!gun.chargeRelease) continue;
    ++reading.chargesReleased;
    if (!useMedigun) continue;
    const bool fading = gun.hasChargeLevel && gun.chargeLevel < 0.08f;
    FxPlayer* touched[2] = {playerAt(gun.owner), gun.healing ? playerAt(gun.target) : nullptr};
    for (FxPlayer* player : touched) {
      if (player == nullptr) continue;
      switch (gun.kind) {
        case MedigunChargeKind::Uber:
          player->uberFromMedigun = true;
          player->uberFading = player->uberFading || fading;
          break;
        case MedigunChargeKind::Kritz: player->critFromMedigun = true; break;
        case MedigunChargeKind::QuickFix: player->quickFix = true; break;
        case MedigunChargeKind::Vaccinator: player->vaccinator = true; break;
      }
    }
  }
  for (auto& gun : reading.flamethrowers) {
    if (FxPlayer* owner = playerAt(gun.owner)) {
      gun.ownerActiveKnown = owner->activeWeapon >= 0;
      gun.ownerActive = owner->activeWeapon == gun.entity;
    }
    const bool held = gun.ownerActive || !gun.ownerActiveKnown;
    if (held && gun.firing()) ++reading.flamesFiring;
    if (held && gun.airblast()) ++reading.airblasts;
  }
  for (auto& gun : reading.miniguns) {
    if (FxPlayer* owner = playerAt(gun.owner)) {
      gun.ownerActiveKnown = owner->activeWeapon >= 0;
      gun.ownerActive = owner->activeWeapon == gun.entity;
    }
    const bool held = gun.ownerActive || !gun.ownerActiveKnown;
    if (!held || !gun.windingUp()) continue;
    ++reading.minigunWindups;
    if (FxPlayer* owner = playerAt(gun.owner)) owner->minigunWindup = true;
  }
  for (auto& player : reading.players) {
    player.uberFromCond = useCond && (condBit(player, kFxCondInvulnerable)
      || condBit(player, kFxCondInvulnerableWearingOff));
    const bool anyFullCritCond = useCond && (
      condBit(player, kFxCondCritBoosted)
      || condBit(player, kFxCondCritBoostedPumpkin)
      || condBit(player, kFxCondCritBoostedUserBuff)
      || condBit(player, kFxCondCritBoostedDemoCharge)
      || condBit(player, kFxCondCritBoostedFirstBlood)
      || condBit(player, kFxCondCritBoostedBonusTime)
      || condBit(player, kFxCondCritBoostedCtfCapture)
      || condBit(player, kFxCondCritBoostedOnKill)
      || condBit(player, kFxCondCritBoostedRageBuff)
      || condBit(player, kFxCondCritBoostedCardEffect)
      || condBit(player, kFxCondCritBoostedRuneTemp));
    const bool anyMiniCritCond = useCond && (
      condBit(player, kFxCondOffenseBuff)
      || condBit(player, kFxCondEnergyBuff)
      || condBit(player, kFxCondMiniCritBoostedOnKill));
    player.critFromCond = anyFullCritCond;
    if (useCond && condBit(player, kFxCondInvulnerableWearingOff)) player.uberFading = true;
    if (useCond && condBit(player, kFxCondMegaHeal)) player.quickFix = true;
    player.uber = player.uberFromMedigun || player.uberFromCond;
    player.fullCrit = player.critFromMedigun || anyFullCritCond;
    player.miniCrit = !player.fullCrit && anyMiniCritCond;
    player.kritz = player.fullCrit;
    player.burning = useCond && condBit(player, kFxCondBurning);
    player.markedOrUrine = useCond && (
      condBit(player, kFxCondUrine)
      || condBit(player, kFxCondMarkedForDeath)
      || condBit(player, kFxCondMarkedForDeathSilent));
    if (player.uber) ++reading.uberPlayers;
    if (player.kritz) ++reading.kritzPlayers;
    if (player.fullCrit) ++reading.fullCritPlayers;
    if (player.miniCrit) ++reading.miniCritPlayers;
    if (player.burning) ++reading.burningPlayers;
    if ((player.uberFromMedigun && !player.uberFromCond) || (player.critFromMedigun && !player.critFromCond)) {
      ++reading.medigunOnly;
    }
    if ((player.uberFromCond && !player.uberFromMedigun) || (player.critFromCond && !player.critFromMedigun)) {
      ++reading.condOnly;
    }
  }
  return reading;
}

GameplayFxDrawList buildGameplayFxDrawList(const GameplayFxReading& reading,
                                           std::int32_t tick,
                                           const FxBuildOptions& options) {
  GameplayFxDrawList list;
  list.enabled = true;
  list.tick = tick;
  if (options.beam) {
    for (const auto& gun : reading.mediguns) {
      if (!gun.healing || gun.target < 0) continue;
      if (gun.ownerActiveKnown && !gun.ownerActive) continue;
      const FxPlayer* medic = reading.player(gun.owner);
      const FxPlayer* target = reading.player(gun.target);
      if (medic == nullptr || target == nullptr || !medic->hasOrigin || !target->hasOrigin) {
        ++list.skippedNoOrigin;
        continue;
      }
      buildBeam(list, *medic, *target, gun, tick);
    }
  }
  if (options.flame) {
    for (const auto& gun : reading.flamethrowers) {
      if (!gun.firing() && !gun.airblast()) continue;
      if (gun.ownerActiveKnown && !gun.ownerActive) continue;
      const FxPlayer* pyro = reading.player(gun.owner);
      if (pyro == nullptr || !pyro->hasOrigin) {
        ++list.skippedNoOrigin;
        continue;
      }
      buildFlame(list, *pyro, gun, tick, options.tickRate, reading.projectiles);
    }
  }
  if (options.projectile) {
    for (const auto& proj : reading.projectiles) {
      buildProjectileFx(list, proj, tick);
    }
  }
  for (const auto& player : reading.players) {
    if (!player.hasOrigin) continue;
    if (options.burning && player.burning) buildBurning(list, player, tick);
    if (options.kritz && (player.fullCrit || player.miniCrit)) buildKritz(list, player, tick, options.tickRate);
    if (!options.uberAura) continue;
    float rgb[3];
    teamColor(player.team, rgb);
    const V3 chest = add(originOf(player), V3{0.0f, 0.0f, 40.0f});
    if (player.uber) {
      const bool off = player.uberFading && ((tick / 5) % 2) != 0;
      if (!off) {
        pushSprite(list, chest, 38.0f, rgb, 0.16f, FxBlend::Additive);
        ++list.auras;
      }
    } else if (player.vaccinator) {
      pushSprite(list, chest, 48.0f, rgb, 0.14f, FxBlend::Alpha);
      ++list.auras;
    } else if (player.quickFix) {
      pushSprite(list, chest, 30.0f, rgb, 0.14f, FxBlend::Additive);
      ++list.auras;
    }
  }
  return list;
}

FxTint uberBodyTint(const FxPlayer& player, std::int32_t tick) {
  FxTint tint;
  if (!player.uber) return tint;
  if (player.uberFading && ((tick / 5) % 2) != 0) return tint;
  tint.active = true;
  if (player.team == kFxTeamBlue) {
    tint.rgb[0] = 0.42f; tint.rgb[1] = 0.70f; tint.rgb[2] = 1.95f;
  } else {
    tint.rgb[0] = 1.90f; tint.rgb[1] = 0.45f; tint.rgb[2] = 0.38f;
  }
  return tint;
}

FxTint critWeaponTint(const FxPlayer& player, std::int32_t tick) {
  FxTint tint;
  if (!player.fullCrit && !player.miniCrit) return tint;
  const float pulse = 0.85f + 0.15f * std::sin(static_cast<float>(tick) * 0.3f);
  tint.active = true;
  if (player.fullCrit) {
    if (player.team == kFxTeamBlue) {
      tint.rgb[0] = 0.55f * pulse; tint.rgb[1] = 0.80f * pulse; tint.rgb[2] = 1.80f * pulse;
    } else {
      tint.rgb[0] = 1.70f * pulse; tint.rgb[1] = 0.55f * pulse; tint.rgb[2] = 0.45f * pulse;
    }
  } else {
    tint.rgb[0] = 1.65f * pulse; tint.rgb[1] = 1.35f * pulse; tint.rgb[2] = 0.38f * pulse;
  }
  return tint;
}

float firstPersonHeatVignette(const FxPlayer& player, std::int32_t tick, float tickRate) {
  if (!player.burning) return 0.0f;
  const float sec = static_cast<float>(tick < 0 ? 0 : tick) / std::max(tickRate, 1.0f);
  const float breath = 0.5f + 0.5f * std::sin(sec * 5.2f);
  return 0.45f + 0.38f * breath;
}

bool firstPersonFxOverlay(const FxPlayer& player, std::int32_t tick, float arms[4], float weapon[4],
                          std::uint32_t* critKindOut) {
  for (int i = 0; i < 4; ++i) { arms[i] = 0.0f; weapon[i] = 0.0f; }
  if (critKindOut != nullptr) *critKindOut = 0u;
  float uberRgb[3];
  if (player.team == kFxTeamBlue) { uberRgb[0] = 0.20f; uberRgb[1] = 0.45f; uberRgb[2] = 1.00f; }
  else { uberRgb[0] = 1.00f; uberRgb[1] = 0.18f; uberRgb[2] = 0.12f; }
  bool any = false;
  if (player.uber && !(player.uberFading && ((tick / 5) % 2) != 0)) {
    for (int i = 0; i < 3; ++i) { arms[i] = uberRgb[i]; weapon[i] = uberRgb[i]; }
    arms[3] = 0.55f;
    weapon[3] = 0.55f;
    any = true;
  }
  if (player.fullCrit || player.miniCrit) {
    const bool miniOnly = !player.fullCrit && player.miniCrit;
    float critRgb[3];
    critColorRgb(player.team, miniOnly, critRgb);
    const float pulse = (miniOnly ? 0.36f : 0.48f) + 0.14f * std::sin(static_cast<float>(tick) * 0.3f);
    for (int i = 0; i < 3; ++i) weapon[i] = critRgb[i];
    weapon[3] = std::max(weapon[3], pulse);
    if (critKindOut != nullptr) *critKindOut = miniOnly ? 2u : 1u;
    any = true;
  }
  return any;
}

std::vector<BuildingDebrisSegment> simulateBuildingDebris(
    std::int32_t eventTick, std::int32_t currentTick, double tickRate,
    const float origin[3], std::int32_t entityIndex) {
  std::vector<BuildingDebrisSegment> segments;
  if (origin == nullptr || !std::isfinite(origin[0]) || !std::isfinite(origin[1]) || !std::isfinite(origin[2])) {
    return segments;
  }
  const double effectiveRate = (std::isfinite(tickRate) && tickRate > 0.0) ? tickRate : 66.666667;
  constexpr float kLifetimeSeconds = 1.0f;
  constexpr float kGravity = 800.0f; // [S] sv_gravity default 800 units/s^2
  constexpr float kFloorOffset = 16.0f;
  constexpr float kRestitution = 0.35f;
  constexpr std::uint32_t kFragmentCount = 16u;
  const float t = static_cast<float>(static_cast<double>(currentTick - eventTick) / effectiveRate);
  if (!std::isfinite(t) || t < 0.0f || t >= kLifetimeSeconds) return segments;

  const float lifeRatio = t / kLifetimeSeconds;
  const float fade = std::clamp(1.0f - lifeRatio * lifeRatio, 0.0f, 1.0f);
  const float floorZ = origin[2] - kFloorOffset;
  const std::uint32_t entSeed = static_cast<std::uint32_t>(entityIndex);
  const std::uint32_t tickSeed = static_cast<std::uint32_t>(eventTick);
  segments.reserve(kFragmentCount);

  for (std::uint32_t i = 0; i < kFragmentCount; ++i) {
    const std::uint32_t h0 = hash3(entSeed, tickSeed, i * 4u + 0u);
    const std::uint32_t h1 = hash3(entSeed, tickSeed, i * 4u + 1u);
    const std::uint32_t h2 = hash3(entSeed, tickSeed, i * 4u + 2u);
    const std::uint32_t h3 = hash3(entSeed, tickSeed, i * 4u + 3u);

    const float azimuth = unit(h0) * (2.0f * kPi);
    const float horizSpeed = 90.0f + unit(h1) * 190.0f;
    const float vz0 = 140.0f + unit(h2) * 220.0f;
    const float vx0 = std::cos(azimuth) * horizSpeed;
    const float vy0 = std::sin(azimuth) * horizSpeed;

    const float px0 = origin[0] + (unit(h1) - 0.5f) * 14.0f;
    const float py0 = origin[1] + (unit(h2) - 0.5f) * 14.0f;
    const float pz0 = origin[2] + unit(h0) * 10.0f;

    float px = px0 + vx0 * t;
    float py = py0 + vy0 * t;
    float pz = pz0 + vz0 * t - 0.5f * kGravity * t * t;
    if (pz < floorZ) {
      const float penetration = floorZ - pz;
      pz = floorZ + penetration * kRestitution;
      if (pz < floorZ) pz = floorZ;
      // Horizontal drag after bounce.
      px = px0 + vx0 * t * 0.7f;
      py = py0 + vy0 * t * 0.7f;
    }

    const float spinAngle = (unit(h3) * 10.0f + 4.0f) * t + unit(h0) * kPi;
    const float pitchAngle = (unit(h2) * 8.0f + 3.0f) * t;
    const float halfLen = 4.5f + unit(h3) * 5.5f;
    const V3 dir{
      std::cos(pitchAngle) * std::cos(spinAngle) * halfLen,
      std::cos(pitchAngle) * std::sin(spinAngle) * halfLen,
      std::sin(pitchAngle) * halfLen
    };

    BuildingDebrisSegment seg;
    seg.start[0] = px - dir.x; seg.start[1] = py - dir.y; seg.start[2] = pz - dir.z;
    seg.end[0] = px + dir.x; seg.end[1] = py + dir.y; seg.end[2] = pz + dir.z;
    const bool spark = (i % 4u) == 0u;
    seg.color[0] = spark ? 1.0f * fade : 0.85f * fade;
    seg.color[1] = spark ? 0.65f * fade : (0.35f + 0.25f * unit(h3)) * fade;
    seg.color[2] = spark ? 0.15f * fade : 0.12f * fade;
    seg.color[3] = fade;
    segments.push_back(seg);
  }
  return segments;
}

}  // namespace tf2::native
