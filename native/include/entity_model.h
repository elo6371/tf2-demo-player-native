#pragma once

#include "animation_binding.h"
#include "demo_header.h"
#include "model_loader.h"
#include "viewmodel.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace tf2::native {

struct ModelInstanceTransform {
  bool hasOrigin = false;
  float origin[3] = {};
  bool hasAngles = false;
  float angles[3] = {};
  bool hasTeam = false;
  std::int64_t team = 0;
  bool hasSkin = false;
  std::int64_t skin = 0;
  bool hasPlayerClass = false;
  std::int64_t playerClass = 0;
  std::string diagnostic;
};

struct ModelInstance {
  std::uint16_t entityIndex = 0;
  std::int32_t classId = -1;
  std::string className;
  std::string modelPath;
  std::string cacheKey;
  std::uint32_t checksum = 0;
  ModelInstanceTransform transform;
  ModelAssetResolution resolution = ModelAssetResolution::Unknown;
  bool companionSetComplete = false;
  bool renderable = false;
  bool missingAssetFallback = false;
  bool playerClassFallback = false;
  bool viewModelSkipped = false;
  // This instance's path came from the entity's m_iWorldModelIndex -- the weapon
  // itself -- rather than from m_nModelIndex, which on a weapon names its class's
  // first-person arms composite.
  bool worldModelIndexPath = false;
  std::string diagnostic;
};

// A7 (task/perf-pose): ONE packed per-tick field cache per entity.
//
// EntityState::properties is an unordered_map and every snapshot consumer used
// to walk it once per suffix it wanted: extractTransform asks for up to nine
// (m_vecOrigin, its z sibling, three eye-angle families, team, skin, class),
// the animation drive asks six more and the playback reader three. On a dense
// tick those walks are repeated for every entity in the snapshot by the
// class-fallback sweep and the spectate relay, and per drawn instance by the
// animation loop.
//
// This cache records every one of those winners in a SINGLE ordered pass. It
// deliberately keeps THREE selection rules, because the consumers have three:
//   * transform fields use the ranked rule extractTransform already uses
//     (preferPropertyCandidate: later lastWriteTick, then Local < plain <
//     NonLocal, then lexicographic name). Same rule, same winner.
//   * drive/playback candidates keep their readers' rule: the LAST matching
//     entry in unordered_map iteration order wins.
//   * spectate health/lifeState/team keep readSpectateInt's rule: the FIRST
//     match wins.
// Unifying the latter two on the ranked rule would change which duplicate slot
// wins and therefore move pixels, so they are separate buckets on purpose.
// Every bucket carries its own has* flag: absent is never zero.
struct EntityPackedProperty {
  SendPropType type = SendPropType::Int;
  std::int64_t intValue = 0;
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
};

struct EntityPackedFields {
  // extractTransform winners (ranked; see extractTransform's rule)
  bool hasOriginVector = false;
  EntityPackedProperty originVector;
  bool hasOriginZ = false;
  EntityPackedProperty originZ;
  bool hasEyeAngles = false;
  EntityPackedProperty eyeAngles;
  bool hasEyePitch = false;
  EntityPackedProperty eyePitch;
  bool hasEyeYaw = false;
  EntityPackedProperty eyeYaw;
  bool hasRotation = false;
  EntityPackedProperty rotation;
  bool hasRotationAxes[3] = {false, false, false};
  EntityPackedProperty rotationAxes[3];
  bool hasTeam = false;
  EntityPackedProperty team;
  bool hasSkin = false;
  EntityPackedProperty skin;
  bool hasClass = false;
  EntityPackedProperty playerClass;

  // animation drive (last match in iteration order, as main.cpp read it)
  bool hasFlags = false;
  std::int32_t flags = 0;
  bool hasDucked = false;
  bool ducked = false;
  bool hasDucking = false;
  bool ducking = false;
  bool hasDucktime = false;
  float ducktime = 0.0f;
  bool hasHealth = false;
  std::int32_t health = 0;
  bool hasLifeState = false;
  std::int32_t lifeState = 0;

  // playback (last match in iteration order)
  bool hasSequence = false;
  std::int32_t sequence = 0;
  bool hasCycle = false;
  float cycle = 0.0f;
  bool hasPlaybackRate = false;
  float playbackRate = 0.0f;

  // spectate relay (FIRST match in iteration order, as readSpectateInt read it)
  bool hasSpectateHealth = false;
  std::int64_t spectateHealth = 0;
  bool hasSpectateLifeState = false;
  std::int64_t spectateLifeState = 0;
  bool hasSpectateTeam = false;
  std::int64_t spectateTeam = 0;

  // SM-5: cached ranked slots for buildInstances / weapon lookup
  bool hasEffects = false;
  std::int64_t effects = 0;
  bool hasRenderMode = false;
  std::int64_t renderMode = 0;
  bool hasMoveParent = false;
  std::int64_t moveParent = 0;
  bool hasActiveWeapon = false;
  std::int64_t activeWeapon = 0;
  bool hasWorldModelIndex = false;
  std::int64_t worldModelIndex = -1;
  bool hasNModelIndex = false;
  std::int64_t nModelIndex = -1;
  bool hasIModelIndex = false;
  std::int64_t iModelIndex = -1;
};

class EntityFieldCache final {
 public:
  void build(const std::vector<EntityState>& states);
  void refreshInterpolated(const std::vector<EntityState>& states,
      const std::vector<std::uint8_t>& previous, const std::vector<std::uint8_t>& current,
      const std::array<std::uint8_t, 2048>* changedSlots = nullptr);
  void clear();
  bool empty() const { return entries_.empty(); }
  std::size_t size() const { return entries_.size(); }
  const EntityPackedFields& fields(std::size_t entityIndex) const {
    return entries_[entityIndex];
  }
  ModelInstanceTransform transform(std::size_t entityIndex) const;

  // One state's one-pass pack. Public so extractTransform and the per-tick
  // cache build the fields the same way (one implementation, no drift).
  static EntityPackedFields pack(const EntityState& state,
                                 const EntityPropertyValue** eyeOffsetZ = nullptr);
  static ModelInstanceTransform transformFromFields(const EntityPackedFields& fields);

 private:
  std::vector<EntityPackedFields> entries_;
};

// Work counters for the resolver, so "how much does property lookup cost" can be
// answered from a reading instead of from an estimate. P1 asked for exactly this
// before any change: `extractTransform` scans the whole property map once per
// requested suffix, and the class-fallback sweep calls it for every entity in the
// snapshot, so the numbers worth having are how many property comparisons the
// transform path performs and how many entities it walks to find the players.
//
// These are plain counters set by the most recent buildInstances call, not
// thread-local: the resolver is called from the render loop and the probes, and
// neither runs it concurrently.
struct ResolverStats {
  std::size_t instanceRequests = 0;      // requests handed to buildInstances
  std::size_t fallbackEntitiesScanned = 0; // entities walked in the fallback sweep
  std::size_t transformsBuilt = 0;       // extractTransform calls
  std::size_t propertyComparisons = 0;   // name-vs-suffix comparisons performed
  std::size_t classLookups = 0;          // cheap pre-checks that avoided a transform
};

const ResolverStats& lastResolverStats();
void resetResolverStats();

class EntityModelResolver final {
public:
  static constexpr std::size_t kMaxInstances = 2048;

  static ModelInstanceTransform extractTransform(const EntityState& state);
  static std::string defaultPlayerModelPath(std::int64_t tfClass);
  // `fieldCache` is optional. When supplied it MUST have been built from
  // `statesByIndex` (same size and same snapshot); buildInstances falls back to
  // its own one-pass build when it is null or its size does not match.
  static std::vector<ModelInstance> buildInstances(
    const std::vector<ModelRenderRequest>& requests,
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas = {},
    std::size_t maxInstances = kMaxInstances,
    const EntityFieldCache* fieldCache = nullptr,
    const std::unordered_map<std::uint16_t, std::string>* modelPrecache = nullptr);
};

// ---- CA-02c: the duplicate-slot ranking, published as one rule --------------
// extractTransform chooses among same-suffix properties (a player carries
// m_vecOrigin twice, a Local full-precision copy and a quantized NonLocal one)
// by tick, then Local < plain < NonLocal, then lexicographic name. CA-02c's row
// readers in entity_transform_track.cpp must choose the SAME slot; they used a
// tick-only copy and had drifted. These wrappers are that one implementation, so
// a probe can also compare the two readers directly.
int propertyExclusiveRank(const std::string& name);
bool preferPropertyCandidate(const std::string& name, std::int32_t lastWriteTick,
                             const std::string& bestName, std::int32_t bestTick);
const EntityPropertyValue* findPropertyCandidate(const EntityState& state, const char* suffix);

// CA-02c plan section 4: overlay an interpolated pose onto the ranked slots
// extractTransform reads. Writes only origin/angles, never creates a slot the
// snapshot lacks, rounds Int-typed scalar slots, and leaves lastWriteTick alone.
// A channel whose flag is false is not written (the caller keeps that channel's
// snapshot value).
struct EntityPoseEdit {
  EntityPropertyValue* slot;
  std::int64_t intValue;
  float x, y, z;
};
void applyInterpolatedPose(EntityState& state,
                           const float origin[3], bool hasOrigin,
                           const float angles[3], bool hasAngles,
                           std::vector<EntityPoseEdit>* edits = nullptr);

// How a demo player's observer target resolves against one snapshot. A player
// whose entity owns the camera ("the view entity") can be watching somebody
// else: TF2 writes m_iObserverMode / m_hObserverTarget while a player is dead
// or spectating, and Source's observe_mode.h has only in-eye (4) and chase (5)
// hands the camera to the target -- 0 none, 1 deathcam, 2 freezecam, 3 fixed and
// 6 roaming all keep it elsewhere. Until this round nothing read either property.
//
// WHAT THIS DOES NOT LICENSE. It would be easy to read followsTarget and move the
// camera onto the target. When this round first measured the POV demo, doing so
// would have moved the view 2729 units off where dem_cmdinfo recorded it, because
// the coordinate the slot rule resolved for entity 3 was its
// DT_TFLocalPlayerExclusive copy -- last written at 51596, 2379 ticks behind the
// checkpoint it was answered from. The freshness round (2026-10-08) made the slot
// rule prefer the later-written slot, and that distance fell to 45 units, so the
// reason not to wire the follow is now a decision rather than a measurement. The
// resolution is reported and asserted; the renderer still does NOT follow it, and
// observer-focus-check.sh pins the 45 (and the per-axis split inside it) so whoever
// does wire it inherits the measured number rather than a memory of 2729.
//
// HANDLE LAYOUT -- Source's CBaseHandle packs the entity index into the low 11
// bits and a serial number into the next 10 (source-sdk-2013,
// public/basehandle.h: NUM_ENT_ENTRY_BITS 11, ENT_ENTRY_MASK). The serial is
// decoded and reported but NOT validated, because EntityState carries no serial:
// a handle whose slot was reused by a newer entity still resolves to that slot.
// That limit is stated here rather than worked around.
struct ObserverFocusResolution {
  bool hasMode = false;
  std::int64_t mode = 0;
  bool hasTarget = false;
  std::uint32_t targetHandle = 0;
  std::uint16_t targetIndex = 0;
  std::uint16_t targetSerial = 0;
  bool targetInRange = false;
  bool targetPresent = false;
  bool followsTarget = false;
};

ObserverFocusResolution resolveObserverFocus(
  const EntityState& viewEntity,
  const std::vector<EntityState>& statesByIndex);

// Which ViewModel entity belongs to the player the recording's camera is in, and
// what that entity's animation slots say.
//
// THE PAIRING IS READ, NOT GUESSED. `svc_SetView` names the player whose eyes
// the demo is from, and a ViewModel entity carries `m_hOwner`; the entity whose
// owner resolves to that player is the one whose sequence is in front of the
// camera. "The first ViewModel entity in the packet" would be a guess, and on
// the POV demo it would be the wrong one: there are 18 CTFViewModel entities in
// a snapshot and exactly two of them belong to the local player, because
// Source's MAX_VIEWMODELS is 2.
//
// THE CLASS TEST IS BY NAME. A class id is a property of one recording's server
// class table -- CTFViewModel was 320 and CBaseViewModel 18 on the demo measured
// on 2026-10-11 -- and the same name carries a different id on the next demo, so
// a pinned id would be a rule that quietly stops matching. The id is reported by
// the probe for diagnostics and never used as the test.
//
// THE THREE FIELDS ARE ANSWERED SEPARATELY, because their supply differs.
// DT_BaseViewModel carries m_nSequence and m_flPlaybackRate and does NOT carry
// m_flCycle, so `hasSequence` and `hasCycle` are independent answers and one
// "animation state present" flag would hide exactly the finding that matters.
struct ViewModelEntityLookup {
  bool viewEntityKnown = false;
  std::uint32_t viewEntity = 0;
  // How many entities in the snapshot are ViewModel entities at all, and how many
  // of those name the view entity in m_hOwner. Both are work counts: "no entity
  // was found" has to be distinguishable from "nothing was looked at".
  std::size_t viewModelEntitiesSeen = 0;
  std::size_t candidatesOwnedByViewEntity = 0;
  ViewModelAnimationInput input;
  // Which rule chose the entity, or why none was chosen.
  std::string reason;
};

ViewModelEntityLookup findViewModelAnimationInput(
  const std::vector<EntityState>& statesByIndex,
  const std::vector<ServerClassSchema>& classSchemas,
  bool viewEntityKnown,
  std::uint32_t viewEntity,
  const std::unordered_map<std::uint16_t, std::string>& modelPrecache);

// The recorded secondary ViewModel, sampled at server time independently of the
// primary weapon. Hidden and removed entities produce an empty input.
ViewModelAnimationInput findViewModelOffhandInput(const DemoNetworkSummary& demo,
  std::uint32_t viewEntity, int primaryEntity, std::int32_t tick);

// Which weapon entity the ViewModel entity names, and which model the weapon's
// OWN m_iWorldModelIndex resolves to. This is the second half of the first-person
// composite the T2.5 investigation established: the ViewModel entity names the
// arms (`models/weapons/c_models/c_<class>_arms.mdl`), and the weapon entity its
// `m_hWeapon` slot points at names the static weapon body through
// `DT_BaseCombatWeapon.m_iWorldModelIndex`.
//
// THE CHAIN IS WALKED FROM THE VIEWMODEL ENTITY, NOT FROM THE PLAYER. The
// ViewModel entity carries `m_hWeapon` itself -- measured on the POV recording
// (entity 1077, `m_hWeapon=2022384` -> weapon entity 1008, a CTFSniperRifle
// whose `m_iWorldModelIndex=533` -> `models/workshop/weapons/c_models/c_pro_rifle/
// c_pro_rifle.mdl`) and on bagel (entity 160 -> weapon 593, a CWeaponMedigun
// whose `m_iWorldModelIndex=374` -> `models/weapons/c_models/c_medigun/
// c_medigun.mdl`). The player's `m_hActiveWeapon` is the slot the weapon-selection
// rule already uses to CHOOSE between two ViewModel entities; this lookup starts
// from the entity that rule chose, so "which weapon" is answered by the same
// entity that answers "which arms".
//
// WHY EVERY REFUSAL IS SEPARATE. Each failure below is a different repair, and a
// single "the weapon body could not be found" would make them look the same: no
// ViewModel entity was selected at all, the entity has no m_hWeapon slot, the
// handle is the empty sentinel, the named slot is not in this snapshot (a
// temporarily absent weapon entity), the weapon carries no world index slot, the
// world index is zero (an explicit clear, not an unset), the index is out of
// range, the index names nothing in modelprecache (a resource that is declared
// nowhere), and -- the defect this round exists for -- the world index resolves
// to the arms composite itself. That last one is the signature of reading
// `m_nModelIndex` where `m_iWorldModelIndex` belongs, which is exactly the defect
// the world pass hit before `cd36db1`: on a weapon both slots sit next to each
// other, and the wrong one still resolves to a real, drawable file.
//
// `armModelPath` is the model the ViewModel entity named as its own (the arms
// composite the pass is drawing). When the world index resolves to that same
// path, this lookup refuses rather than drawing the hands a second time and
// calling it a weapon.
//
// `worldModelPath` IS NON-EMPTY IF AND ONLY IF THE LOOKUP SUCCEEDED. Every
// refusal leaves it empty, including the arms case, so a caller that only wants
// "is there a body to draw" does not have to re-derive that from the reason
// text -- and, the reason this invariant exists, a refusal that happens to name
// a real file (the arms) cannot be mistaken for a success by a caller reading
// `worldModelPath.empty()`. The refused path is named inside `reason` instead,
// where it is information rather than an output.
//
// `refusal` is the same partition as machine-readable data. The reason strings
// are for a person reading a trace; a gate that matched on their wording would
// turn any edit to a sentence into a false failure.
enum class ViewModelWeaponBodyRefusal {
  None = 0,                 // the lookup succeeded
  NoViewModelEntity,        // no ViewModel entity was selected at all
  ViewModelEntityAbsent,    // the selected slot holds no entity in this snapshot
  NoWeaponSlot,             // the ViewModel entity carries no m_hWeapon slot
  EmptyWeaponHandle,        // m_hWeapon is the empty/sentinel handle
  WeaponPastSnapshot,       // the named index is past the snapshot
  WeaponAbsent,             // the named slot holds no entity in this snapshot
  NoWorldModelSlot,         // the weapon carries no m_iWorldModelIndex slot
  WorldModelIndexZero,      // m_iWorldModelIndex is 0 (Source's "no model")
  WorldModelIndexOutOfRange,// the index is outside 1..0xffff
  WorldModelNotDeclared,    // in range, but modelprecache never declared it
  WorldModelIsArms,         // it resolves to the arms composite, not a body
};

const char* viewModelWeaponBodyRefusalName(ViewModelWeaponBodyRefusal refusal);

struct ViewModelWeaponBodyLookup {
  bool hasViewModelEntity = false;
  int viewModelEntityIndex = -1;
  bool hasWeaponHandle = false;
  std::int64_t weaponHandle = 0;
  int weaponEntityIndex = -1;
  bool weaponEntityPresent = false;
  int weaponClassId = -1;
  std::string weaponClassName;
  bool hasWorldModelIndex = false;
  std::int64_t worldModelIndex = 0;
  std::string worldModelPath;
  ViewModelWeaponBodyRefusal refusal = ViewModelWeaponBodyRefusal::NoViewModelEntity;
  // Why the lookup returned what it returned. On success it names the rule that
  // produced the path; on failure it names the one condition that refused.
  std::string reason;
};

ViewModelWeaponBodyLookup findViewModelWeaponBodyInput(
  const std::vector<EntityState>& statesByIndex,
  const std::vector<ServerClassSchema>& classSchemas,
  int viewModelEntityIndex,
  const std::string& armModelPath,
  const std::unordered_map<std::uint16_t, std::string>& modelPrecache);

// T6.12: Synthesizes a first-person ViewModel lookup for a non-recorder player
// (in POV or STV demos) from their m_iClass and m_hActiveWeapon.
const char* classFirstPersonArmsModelPath(std::int64_t tfClass);

ViewModelEntityLookup synthesizeViewModelForPlayer(
  const std::vector<EntityState>& statesByIndex,
  const std::vector<ServerClassSchema>& classSchemas,
  std::uint32_t playerEntityIndex);

ViewModelWeaponBodyLookup findPlayerActiveWeaponBodyInput(
  const std::vector<EntityState>& statesByIndex,
  const std::vector<ServerClassSchema>& classSchemas,
  int playerEntityIndex,
  const std::string& armModelPath,
  const std::unordered_map<std::uint16_t, std::string>& modelPrecache);

// Why a player's held weapon could not be named. A separate partition from
// ViewModelWeaponBodyRefusal on purpose: that one starts from a ViewModel
// entity and treats the arms composite as a failure to refuse, while this one
// starts from a PLAYER and has neither a ViewModel nor an arms case. Sharing
// the enum would have made "noPlayerEntity" read as "noViewModelEntity" in
// every trace, and the two fail for different reasons on different ticks.
enum class PlayerWeaponRefusal {
  None = 0,                  // the lookup succeeded
  NoPlayerEntity,            // the index names no player in this snapshot
  PlayerEntityAbsent,        // the index exists but holds no entity
  NoActiveWeaponSlot,        // the player carries no m_hActiveWeapon slot
  EmptyWeaponHandle,         // m_hActiveWeapon is the empty/sentinel handle
  WeaponPastSnapshot,        // the named index is past the snapshot
  WeaponAbsent,              // the named slot holds no entity in this snapshot
  NoWorldModelSlot,          // the weapon carries no m_iWorldModelIndex slot
  WorldModelIndexZero,       // m_iWorldModelIndex is 0 (Source's "no model")
  WorldModelIndexOutOfRange, // the index is outside 1..0xffff
  WorldModelNotDeclared,     // in range, but modelprecache never declared it
  // The two below are NOT resolution failures: the body was named and the weapon
  // still must not be drawn. [S] game/client/c_basecombatweapon.cpp,
  // C_BaseCombatWeapon::ShouldDraw, makes the same two admissions before :401
  // even picks the model: IsEffectActive( EF_NODRAW ) at :407 and
  // m_iState == WEAPON_IS_ACTIVE at :416 (player-owned weapons: :443-447).
  // A hidden weapon and a stowed weapon paint differently, so they get
  // different names instead of one "notShown" that a trace cannot act on.
  EffectNoDraw,              // m_fEffects has EF_NODRAW: present, hidden
  WeaponNotActive,           // m_iState != WEAPON_IS_ACTIVE: carried, not drawn
};

const char* playerWeaponRefusalName(PlayerWeaponRefusal refusal);

struct PlayerWeaponLookup {
  bool hasPlayerEntity = false;
  int playerEntityIndex = -1;
  bool hasWeaponHandle = false;
  std::int64_t weaponHandle = 0;
  int weaponEntityIndex = -1;
  bool weaponEntityPresent = false;
  int weaponClassId = -1;
  std::string weaponClassName;
  bool hasWorldModelIndex = false;
  std::int64_t worldModelIndex = 0;
  // The two admission readings the refusals above are decided on, kept so a
  // trace can print what was read instead of only that a refusal happened.
  // `has*Slot` separates "the demo sent 0" from "the demo never sent the slot":
  // only the former is a reading, and only a reading may refuse -- see the
  // comment on the check itself in entity_model.cpp.
  bool hasEffectsSlot = false;
  std::int64_t effects = 0;
  bool hasWeaponStateSlot = false;
  std::int64_t weaponState = 0;
  // Non-empty exactly when the lookup succeeded, which is the same invariant
  // ViewModelWeaponBodyLookup holds and for the same reason: a refusal must not
  // be able to pass for a success by leaving a path behind.
  std::string worldModelPath;
  PlayerWeaponRefusal refusal = PlayerWeaponRefusal::NoPlayerEntity;
  std::string reason;
};

// The player's own held weapon: m_hActiveWeapon -> weapon entity -> that
// entity's m_iWorldModelIndex -> modelprecache path. This is the third-person
// join the world pass never had (the first-person join starts from a ViewModel
// entity, which a world-space player does not own).
PlayerWeaponLookup findPlayerWeaponInput(
  const std::vector<EntityState>& statesByIndex,
  const std::vector<ServerClassSchema>& classSchemas,
  int playerEntityIndex,
  const std::unordered_map<std::uint16_t, std::string>& modelPrecache);

// One property that matches a suffix, with the tick it was last written at.
struct PropertyCandidate {
  std::string name;
  std::int32_t lastWriteTick = -1;
};

// Every property whose name matches `suffix`, best first, in the order the
// selection rule itself ranks them. Exposed so a diagnostic prints the rule's own
// ordering rather than re-implementing it: a second implementation would drift
// from the first, and the drift would be invisible exactly when the rule is the
// thing under test. `lastWriteTick` is the server tick the slot was last written
// at (-1 when it did not come from a packet) -- the quantity the rule now ranks by
// first, so rank 0 is the slot findProperty and readVectorProperty would pick.
std::vector<PropertyCandidate> rankPropertyCandidates(
  const EntityState& state, const char* suffix);

struct EntityModelWorldMap {
  float centerX = 0.0f;
  float centerY = 0.0f;
  float minZ = 0.0f;
  float horizontalScale = 1.0f;
  float zScale = 1.0f;
};

struct EntityModelInstanceRows {
  float positionRows[12] = {};
  float normalRows[9] = {};
};

// ---- G-2: the one permutation rule ----------------------------------------
// The rows either carry the historical Y-up VVD -> Z-up world permutation or
// they do not, and the renderer and the pose trace MUST ask the same question:
// a ruler that hardcodes either answer measures a matrix the GPU never drew,
// and the red it reports is then the ruler's own arithmetic (T108 review,
// 2026-11-25). This function is the only place the rule is written down; a tree
// changes THIS body, never a call site, and both sides follow.
//
// This body is the post-A1b truth: a skin matrix is boneModel (Z-up model
// space) * poseToBone (Y-up bind mesh space), so a skinned vertex already
// arrives in Z-up and skin matrices skip the permutation. The raw bind-pose
// path keeps it because there the vertex really is the Y-up VVD position.
inline bool entityDrawSkipsPermutation(bool sourceModelSpace, bool skinned) {
  return sourceModelSpace || skinned;
}

// ---- A1d: the one spelling of "how a player body is drawn" -----------------
// Source never rotates a body by the VIEW angles: m_angEyeAngles[0] is the view
// pitch (its lean arrives through the body_pitch pose parameter instead) and
// [2] is the view roll. Only yaw places a CTFPlayer. A1c fixed the body draw;
// A1d moved the rule into this function so the hat, the held weapon and the
// overlay silhouette cannot each spell it again -- the overlay's own copy of the
// raw eye angles is what made a >45 degree view tilt the ink off the body.
//
// The same entity pass also draws props (a dropped weapon, a grenade) whose
// angles are m_angRotation -- real pitch and roll -- so the clean-up is gated on
// isPlayer and every other caller passes its angles through unchanged.
inline void playerBodyDrawAngles(bool isPlayer, const float sourceAngles[3], float out[3]) {
  out[0] = isPlayer ? 0.0f : sourceAngles[0];
  out[1] = sourceAngles[1];
  out[2] = isPlayer ? 0.0f : sourceAngles[2];
}

// One Source AngleMatrix plus the world-cube normalize, for dot(row, float4(local, 1)).
// Normal rows are the same rotation without translation or scale.
//
// `sourceModelSpace` says the caller's positions are already Source Z-up model
// space, so the historical Y-up VVD permutation is skipped and the rows are the
// pure placement frame. True for map-model props and, since T108/A1b, for any
// instance drawn through uploaded skin matrices (a skin matrix already maps
// Y-up bind space into the model space the bones compose in); the raw bind-pose
// path keeps the permutation because there the vertex really is the Y-up VVD
// position.
bool buildEntityModelInstanceRows(
  const float origin[3],
  const float angles[3],
  bool hasAngles,
  const EntityModelWorldMap& world,
  EntityModelInstanceRows& rows, bool sourceModelSpace = false);

// G-2: FNV-1a (32-bit) over the 12 position rows exactly as they reach the GPU.
// The pose trace prints it for the rows it built; the renderer records it for
// the rows it uploaded; the gate refuses a reading whose two hashes differ, so
// renderer/trace drift becomes a number instead of a silent PASS.
std::uint32_t hashEntityModelInstanceRows(const EntityModelInstanceRows& rows);

// Compose a map model's live Source pose with its moveparent chain. Bone
// attachments and absent/cyclic parents are refused rather than drawn at a
// compiled map origin. The matrix is unscaled, in Source map units.
bool resolveEntityWorldMatrix(const std::vector<EntityState>& statesByIndex,
                              std::size_t entityIndex,
                              std::array<float, 12>& matrix,
                              std::string& error,
                              bool enforceRenderVisibility = false);

// T3.2: Engineer building construction unfold (m_bBuilding / m_flPercentageConstructed)
// and level 1/2/3 upgrade sequence transition interpolation reset.
struct BuildingAnimationInput {
  bool isBuilding = false;
  bool hasPercentageConstructed = false;
  float percentageConstructed = 0.0f;
  std::int64_t upgradeLevel = 1;
  std::int64_t modelIndex = -1;
  std::int32_t sequence = -1;
};

struct BuildingTransitionState {
  bool initialized = false;
  std::int64_t lastUpgradeLevel = 1;
  std::int64_t lastModelIndex = -1;
  bool lastBuilding = false;
  std::int32_t lastSequence = -1;
  AnimationSequenceTransition transition;
};

bool applyBuildingConstructionCycle(const BuildingAnimationInput& input,
  AnimationSampleRequest& request);
bool shouldResetBuildingTransition(const BuildingTransitionState& state,
  const BuildingAnimationInput& input);
bool syncBuildingTransition(BuildingTransitionState& state,
  const BuildingAnimationInput& input);

} // namespace tf2::native
