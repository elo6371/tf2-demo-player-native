#pragma once

// ============================================================================
// P4 (2026-11-22): gameplay effects read from the recording's own entity state.
//
//   * the Medi Gun heal beam            CWeaponMedigun m_bHealing / m_hHealingTarget
//   * Ubercharge on the medic + target  CWeaponMedigun m_bChargeRelease (+ item kind)
//   * Kritzkrieg crit boost             same, item definition 35
//   * the flamethrower's flame/airblast CTFFlameThrower m_iWeaponState / m_bCritFire
//   * player conditions (optional)      CTFPlayer m_nPlayerCond / _condition_bits
//
// WHAT THIS FILE IS. A pure reading of ONE snapshot (readGameplayFx) and a pure
// draw list built from that reading at ONE tick (buildGameplayFxDrawList). No D3D
// type appears here, so the whole chain is testable without a device
// (temp_effect_probe --gameplay-fx) and the same tick always yields the same list:
// every "random" offset is a hash of (entity, particle, tick bucket), never a
// clock and never rand().
//
// CLEAN-ROOM NOTE. The rules below are written from the networked property names
// the demo carries and from how the effects look in the game. No game source is
// copied. Three numbers are NOT read from the wire and are therefore stated as
// assumptions, each with the census that settles it (demo_open_probe --scan
// --fx-census):
//   - the condition bits (5 invulnerable, 8 invulnerable-wearing-off,
//     11 crit-boosted, 28 mega-heal). The default uber source is the medigun, so
//     no default picture depends on them; --gameplay-fx-uber-source cond|both
//     does, and the census prints how often each bit rises next to a charge.
//   - m_iWeaponState 1/2 = firing, 3 = airblast. The census prints the values seen.
//   - item definitions 35 (Kritzkrieg), 411 (Quick-Fix), 998 (Vaccinator); every
//     other medigun is treated as a stock-style Ubercharge.
// ============================================================================

#include "demo_header.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

enum class MedigunChargeKind : std::uint8_t {
  Uber = 0,        // invulnerability (stock Medi Gun and its reskins)
  Kritz = 1,       // crit boost
  QuickFix = 2,    // mega-heal, no invulnerability
  Vaccinator = 3,  // resistance bubble
};

const char* medigunChargeKindName(MedigunChargeKind kind);
MedigunChargeKind medigunChargeKindForItem(std::int64_t itemDefinitionIndex);

// Where "this player is ubered / crit-boosted" comes from.
//   Medigun   the medigun's own charge state: its owner and its heal target.
//   Condition the player's condition bits (assumed numbering, see the header).
//   Both      either one.
enum class FxUberSource : std::uint8_t { Medigun = 0, Condition = 1, Both = 2 };

// TF2 wire team numbers.
constexpr std::int32_t kFxTeamRed = 2;
constexpr std::int32_t kFxTeamBlue = 3;

// The condition bits this module reads when asked to (see the header note).
// §19.2 (2026-12-08): TF_COND_ZOOMED is the sniper scope bit and the only
// condition that changes WHICH clip a body plays, which is why it lives here
// rather than only in the demo-visibility capture. [S]
// tf_shareddefs.h:694-698 -- ETFCond declares TF_COND_AIMING = 0 and then
// TF_COND_ZOOMED, so the index is 1; [S] tf_playeranimstate.cpp:920-935 -- while
// this bit is set a sniper rifle restarts the attack gesture with the DEPLOYED
// variant. The demo-visibility reader already uses the same index
// (native/src/demo_header_entity.cpp:739 constexpr kZoomed = 1 << 1).
constexpr std::uint32_t kFxCondAiming = 0;
constexpr std::uint32_t kFxCondZoomed = 1;
constexpr std::uint32_t kFxCondStealthed = 4;
constexpr std::uint32_t kFxCondStealthedBlink = 9;
constexpr std::uint32_t kFxCondInvulnerable = 5;
constexpr std::uint32_t kFxCondInvulnerableWearingOff = 8;
constexpr std::uint32_t kFxCondCritBoosted = 11;
constexpr std::uint32_t kFxCondOffenseBuff = 16;
constexpr std::uint32_t kFxCondEnergyBuff = 19;
constexpr std::uint32_t kFxCondBurning = 22;
constexpr std::uint32_t kFxCondUrine = 24;
constexpr std::uint32_t kFxCondMegaHeal = 28;
constexpr std::uint32_t kFxCondMarkedForDeath = 30;  // [S] tf_shareddefs.h:727
constexpr std::uint32_t kFxCondCritBoostedPumpkin = 33;
constexpr std::uint32_t kFxCondCritBoostedUserBuff = 34;
constexpr std::uint32_t kFxCondCritBoostedDemoCharge = 35;
constexpr std::uint32_t kFxCondCritBoostedFirstBlood = 37;
constexpr std::uint32_t kFxCondCritBoostedBonusTime = 38;
constexpr std::uint32_t kFxCondCritBoostedCtfCapture = 39;
constexpr std::uint32_t kFxCondCritBoostedOnKill = 40;
constexpr std::uint32_t kFxCondCritBoostedRageBuff = 44;
constexpr std::uint32_t kFxCondMarkedForDeathSilent = 48;  // [S] tf_shareddefs.h:745
constexpr std::uint32_t kFxCondCritBoostedCardEffect = 56;
constexpr std::uint32_t kFxCondMiniCritBoostedOnKill = 78;  // [S] tf_shareddefs.h:775
constexpr std::uint32_t kFxCondCritBoostedRuneTemp = 105;

// CBaseHandle -> entity index (low 11 bits). -1 for a negative value, the 2047
// "no entity" index and the all-ones wire sentinel.
std::int32_t fxHandleIndex(std::int64_t handle);

// The entity that owns a weapon or a wearable: m_hOwnerEntity, then m_hOwner.
// -1 when neither is present or the handle is empty.
std::int32_t fxOwnerEntity(const EntityState& state);

struct FxPlayer {
  std::int32_t entity = -1;
  std::int32_t team = 0;
  bool hasOrigin = false;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  bool hasVelocity = false;
  float velocity[3] = {0.0f, 0.0f, 0.0f};
  bool hasEye = false;
  float eyePitch = 0.0f;
  float eyeYaw = 0.0f;
  std::int32_t activeWeapon = -1;   // m_hActiveWeapon index, -1 unknown
  // Hoisted from this body's ACTIVE CTFMinigun so the gesture context can
  // consume one boolean per player. False unless a CTFMinigun row exists and
  // reports AC_STATE_STARTFIRING; never derived from any other weapon, which
  // is what keeps every non-Heavy body unchanged.
  bool minigunWindup = false;
  bool spy = false;
  float cloakEndsAt = 0.0f;
  bool hasCond = false;
  std::uint32_t cond[4] = {0u, 0u, 0u, 0u};  // bits 0..127

  // The decision, and where it came from. Both sources are kept so the trace
  // can say "the medigun says yes, the condition bits say no" instead of
  // collapsing it into one boolean.
  bool uber = false;
  bool uberFading = false;
  bool kritz = false;
  bool quickFix = false;
  bool vaccinator = false;
  bool uberFromMedigun = false;
  bool uberFromCond = false;
  bool critFromMedigun = false;
  bool critFromCond = false;
  bool burning = false;
  bool fullCrit = false;
  bool miniCrit = false;
  bool markedOrUrine = false;
};

// Source tf_player_shared.cpp: InvisibilityThink, and tf_viewmodel.cpp: vm_invis.
float spyCloakInvisibility(const FxPlayer& player, double serverSeconds);
float spyViewModelInvisibility(float invisibility, bool blink);

struct FxMedigun {
  std::int32_t entity = -1;
  std::int32_t owner = -1;
  std::int32_t target = -1;
  bool healing = false;
  bool chargeRelease = false;
  bool ownerActive = false;   // the owner's m_hActiveWeapon is this weapon
  bool ownerActiveKnown = false;
  bool hasChargeLevel = false;
  float chargeLevel = 0.0f;
  std::int64_t itemDefinitionIndex = -1;
  MedigunChargeKind kind = MedigunChargeKind::Uber;
};

struct FxFlamethrower {
  std::int32_t entity = -1;
  std::int32_t owner = -1;
  std::int64_t weaponState = 0;
  bool critFire = false;
  bool ownerActive = false;
  bool ownerActiveKnown = false;
  bool firing() const { return weaponState == 1 || weaponState == 2; }
  bool airblast() const { return weaponState == 3; }
};

// CTFMinigun's spin-up state, read the same way the flamethrower rows above are.
// [S] tf_weapon_minigun.h:27-35 MinigunState_t { AC_STATE_IDLE=0,
// AC_STATE_STARTFIRING=1, AC_STATE_FIRING=2, AC_STATE_SPINNING=3,
// AC_STATE_DRYFIRE=4 }; m_iWeaponState is declared as a networked SendPropInt
// (tf_weapon_minigun.cpp:51), so a demo snapshot carries it. WindUp() is what
// enters STARTFIRING (tf_weapon_minigun.cpp:734-765, SetWeaponState at :745),
// and STARTFIRING is the state §19.3 calls the windup.
struct FxMinigun {
  std::int32_t entity = -1;
  std::int32_t owner = -1;
  std::int64_t weaponState = 0;
  bool hasWeaponState = false;
  bool ownerActive = false;   // the owner's m_hActiveWeapon is this weapon
  bool ownerActiveKnown = false;
  // AC_STATE_STARTFIRING: spinning up after the trigger, before the barrel
  // can fire. Every other value (firing/spinning/dry/idle) is NOT windup and
  // must not read as one.
  bool windingUp() const { return hasWeaponState && weaponState == 1; }
};

enum class FxProjectileKind : std::uint8_t {
  Other = 0,
  Rocket = 1,
  Pipebomb = 2,
  Flare = 3,
  Arrow = 4,
  EnergyBall = 5,
  BallOfFire = 6,
};

struct FxProjectile {
  std::int32_t entity = -1;
  std::int32_t owner = -1;
  std::int32_t team = 0;
  std::uint32_t generation = 0;
  std::int32_t classId = -1;
  FxProjectileKind kind = FxProjectileKind::Other;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float dir[3] = {1.0f, 0.0f, 0.0f};
  bool hasDir = false;
  bool atRest = false;
  bool critical = false;
  std::int32_t deflected = 0;
  std::int32_t type = 0;  // TF_GL_MODE_* for pipebombs
  bool justDeflected = false;
};

struct GameplayFxReading {
  std::int32_t tick = -1;
  FxUberSource source = FxUberSource::Medigun;
  std::vector<FxPlayer> players;  // ascending entity index
  std::vector<FxMedigun> mediguns;
  std::vector<FxFlamethrower> flamethrowers;
  std::vector<FxMinigun> miniguns;   // ascending entity index
  std::vector<FxProjectile> projectiles;
  // Counters, every one a count of rows above.
  std::size_t healingBeams = 0;
  std::size_t chargesReleased = 0;
  std::size_t flamesFiring = 0;
  std::size_t airblasts = 0;
  std::size_t uberPlayers = 0;
  std::size_t kritzPlayers = 0;
  std::size_t burningPlayers = 0;
  std::size_t fullCritPlayers = 0;
  std::size_t miniCritPlayers = 0;
  std::size_t medigunOnly = 0;  // ubered/crit by the medigun, not by the bits
  std::size_t condOnly = 0;     // ubered/crit by the bits, not by a medigun
  std::size_t minigunWindups = 0;  // held miniguns in AC_STATE_STARTFIRING

  const FxPlayer* player(std::int32_t entity) const;
  // This player's minigun row, or nullptr. Same lookup shape as player(), for
  // callers that need the raw m_iWeaponState rather than the hoisted boolean.
  const FxMinigun* minigunForPlayer(std::int32_t playerEntity) const;
};

GameplayFxReading readGameplayFx(const std::vector<EntityState>& states,
                                 const DemoNetworkSummary& summary,
                                 std::int32_t tick,
                                 FxUberSource source);

// ---- the draw list -----------------------------------------------------------
// Map units, Z up, exactly like every other world vertex before the renderer's
// map-to-box transform. A sprite is a camera-facing soft disc; a ribbon is a
// camera-facing strip whose brightness falls off across its width.
enum class FxBlend : std::uint8_t { Additive = 0, Alpha = 1 };

struct FxSprite {
  float center[3] = {0.0f, 0.0f, 0.0f};
  float radius = 1.0f;
  float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  FxBlend blend = FxBlend::Additive;
  float spin = 0.0f;
  bool isFlame = false;
  bool isRing = false;
};

struct FxRibbon {
  float a[3] = {0.0f, 0.0f, 0.0f};
  float b[3] = {0.0f, 0.0f, 0.0f};
  float width = 1.0f;
  float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  FxBlend blend = FxBlend::Additive;
  std::int32_t beamOwner = -1;
  float beamMuzzleWeightA = 0.0f;
  float beamMuzzleWeightB = 0.0f;
};

struct FxBuildOptions {
  bool beam = true;
  bool flame = true;
  bool kritz = true;
  bool uberAura = true;
  bool burning = true;
  bool projectile = true;
  float tickRate = 66.666666f;
};

struct GameplayFxDrawList {
  bool enabled = false;
  std::int32_t tick = -1;
  std::vector<FxSprite> sprites;
  std::vector<FxRibbon> ribbons;
  std::size_t beams = 0;
  std::size_t chargedBeams = 0;
  std::size_t flames = 0;
  std::size_t airblasts = 0;
  std::size_t kritzSparks = 0;
  std::size_t auras = 0;
  std::size_t skippedNoOrigin = 0;  // a row whose player had no origin
  std::size_t burningFlames = 0;
  std::size_t projectileFx = 0;
  std::size_t airblastDeflections = 0;
};

GameplayFxDrawList buildGameplayFxDrawList(const GameplayFxReading& reading,
                                           std::int32_t tick,
                                           const FxBuildOptions& options);

// What the renderer's gameplay-effects pass did on the last frame it ran.
struct GameplayFxPassReading {
  bool drew = false;
  std::int32_t viewModelBeamOwner = -1;
  std::size_t sprites = 0;
  std::size_t ribbons = 0;
  std::size_t vertices = 0;
  std::size_t drawCalls = 0;
  std::size_t truncated = 0;  // primitives past the vertex cap, not drawn
};

// ---- tints -------------------------------------------------------------------
// The entity pass multiplies its instance colour into the albedo, so a tint is a
// per-channel factor. active == false means "leave the instance alone", which is
// what keeps an unaffected frame byte-identical.
struct FxTint {
  bool active = false;
  float rgb[3] = {1.0f, 1.0f, 1.0f};
};

FxTint uberBodyTint(const FxPlayer& player, std::int32_t tick);
FxTint critWeaponTint(const FxPlayer& player, std::int32_t tick);

// Returns [0, 1] vignette intensity for a first-person burning observer.
float firstPersonHeatVignette(const FxPlayer& player, std::int32_t tick, float tickRate = 66.666666f);

// First-person overlay colours (rgb + strength in .w) for the arms and for the
// weapon body. Both {0,0,0,0} when nothing applies. Returns true when either is set.
// critKindOut (optional): 0 = none/uber, 1 = full crit, 2 = mini-crit.
bool firstPersonFxOverlay(const FxPlayer& player, std::int32_t tick, float arms[4], float weapon[4],
                          std::uint32_t* critKindOut = nullptr);

// T3.4: Deterministic 3D debris physics simulation for object_destroyed.
// Uses Source sv_gravity (800 u/s^2) and deterministic hashing of
// (entityIndex, eventTick, fragmentIndex) with ground-plane bounce.
struct BuildingDebrisSegment {
  float start[3] = {0.0f, 0.0f, 0.0f};
  float end[3] = {0.0f, 0.0f, 0.0f};
  float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

std::vector<BuildingDebrisSegment> simulateBuildingDebris(
  std::int32_t eventTick, std::int32_t currentTick, double tickRate,
  const float origin[3], std::int32_t entityIndex);

}  // namespace tf2::native
