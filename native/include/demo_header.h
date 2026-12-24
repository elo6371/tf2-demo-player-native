#pragma once

#include <cstdint>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <functional>
#include <string>
#include <vector>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "audio_timeline.h"

namespace tf2::native {

enum class DemoRecordingType { Unknown, SourceTv, PovHeuristic };

struct DemoIndexEntry {
  std::int32_t tick = 0;
  std::uint8_t command = 0;
  std::size_t offset = 0;
  std::size_t payloadOffset = 0;
  std::size_t payloadSize = 0;
};

struct DemoIndex {
  bool valid = false;
  std::size_t commandCount = 0;
  std::size_t packetCount = 0;
  std::size_t malformedOffset = 0;
  std::string error;
  std::vector<DemoIndexEntry> entries;
  // task-35: the packet in/out sequence numbers (the two int32 between the
  // 76-byte cmdinfo block and the payload length). Kept per packet, in file
  // order, so the tick audit can compare a packet against its predecessor --
  // a recording that was spliced shows a backwards or missing number here.
  std::vector<std::int32_t> packetInSequence;
  std::vector<std::int32_t> packetOutSequence;
};

struct DemoHeader {
  bool valid = false;
  std::string mapName;
  std::string gameDirectory;
  std::string serverName;
  std::string clientName;
  std::int32_t demoProtocol = 0;
  std::int32_t networkProtocol = 0;
  std::int32_t ticks = 0;
  std::int32_t frames = 0;
  float playbackTime = 0.0f;
  DemoRecordingType recordingType = DemoRecordingType::Unknown;
  std::string error;
};

bool parseDemoHeader(const std::vector<std::uint8_t>& bytes, DemoHeader& header);
const char* demoRecordingTypeName(DemoRecordingType type);
bool indexDemoCommands(const std::vector<std::uint8_t>& bytes, const DemoHeader& header, DemoIndex& index);
bool parseDemoHeaderFile(const std::filesystem::path& path, DemoHeader& header);
bool indexDemoFile(const std::filesystem::path& path, const DemoHeader& header, DemoIndex& index);
bool findDemoPacketAtOrBeforeTick(const DemoIndex& index, std::int32_t tick, DemoIndexEntry& entry);
bool readDemoEntryPayload(const std::filesystem::path& path, const DemoIndexEntry& entry, std::vector<std::uint8_t>& payload, std::size_t maxBytes = 128u * 1024u * 1024u);

enum PropWatchFlag : std::uint32_t {
  kPropWatchRenderTrack = 1u << 0,
  kPropWatchPlayerVis = 1u << 1,
  kPropWatchPlayerStance = 1u << 2,
  kPropWatchViewModelSeq = 1u << 3,
  kPropWatchTransform = 1u << 4,
  kPropWatchTravelled = 1u << 5,
  kPropWatchAuditSimTime = 1u << 6,
  kPropWatchWeaponWorldModel = 1u << 7,
  kPropWatchTeamClass = 1u << 8,
  kPropWatchAuditCore = 1u << 9,
  kPropWatchAuditExtra = 1u << 10,
  kPropWatchWeaponFire = 1u << 11,
  kPropWatchAnalysisAux = 1u << 12,
};

enum class SendPropType : std::uint8_t { Int = 0, Float = 1, Vector = 2, VectorXY = 3, String = 4, Array = 5, DataTable = 6 };
struct SendPropSchema {
  SendPropType type = SendPropType::Int;
  std::string name;
  std::string ownerTable;
  std::uint16_t flags = 0;
  std::uint8_t bitCount = 0;
  std::uint16_t elementCount = 0;
  SendPropType arrayElementType = SendPropType::Int;
  std::uint16_t arrayElementFlags = 0;
  std::uint8_t arrayElementBitCount = 0;
  std::string referencedTable;
  float lowValue = 0.0f;
  float highValue = 0.0f;
  bool hasFloatRange = false;
  // CA-09: the range of the ARRAY ELEMENT prop, which is a separate prop from
  // the array itself. SENDINFO_ARRAY (source-sdk-2013 public/dt_send.h:587)
  // emits the element's SendProp just before the array prop carrying
  // SPROP_INSIDEARRAY (public/dt_common.h:59), and the decoder re-enters the
  // element type's Decode with THAT prop as the schema
  // (engine/dt_encode.cpp:921,951). So the element's 8 bits mean 0..1 for
  // m_flPoseParameter (game/shared/baseviewmodel_shared.cpp:576) only if this
  // range survives table parsing; without it the same bits are read as a raw
  // 0..255 integer.
  //
  // Appended after hasFloatRange, not inserted before it, because several
  // existing brace-initialised SendPropSchema values in demo_header_net.cpp
  // stop at hasFloatRange and rely on the remaining members defaulting.
  float arrayElementLowValue = 0.0f;
  float arrayElementHighValue = 0.0f;
  bool arrayElementHasFloatRange = false;
  // Precomputed once during flattenSendTableSchemas to avoid per-update string
  // concatenation and repeated audit-name comparisons during Stage 1 scan.
  std::string fullName;
  std::uint32_t watchMask = 0;
};
struct SendTableSchema {
  std::string name;
  bool needsDecoder = false;
  std::vector<SendPropSchema> props;
  std::vector<SendPropSchema> flattenedProps;
  mutable bool watchMaskReady = false;
  mutable std::int16_t renderModelProp = -1;
  mutable std::int16_t renderSeqProp = -1;
  mutable std::int16_t renderCycleProp = -1;
  mutable std::int16_t renderRateProp = -1;
  mutable std::int16_t renderEffectsProp = -1;
  mutable bool renderAmbiguous = false;
  mutable std::int16_t visLifeStateProp = -1;
  mutable std::int16_t visHealthProp = -1;
  mutable std::int16_t visCondProp = -1;
  mutable std::int16_t visCondBitsProp = -1;
  mutable bool visAmbiguous = false;
  mutable std::vector<std::int16_t> stancePropIndices;
  mutable std::vector<std::int16_t> vmPropIndices;
  mutable std::vector<std::int16_t> teamClassPropIndices;
};
struct ServerClassSchema {
  std::uint16_t id = 0;
  std::string name;
  std::string dataTable;
};

struct EntityPropertyValue {
  struct Overflow {
    std::string stringValue;
    std::vector<EntityPropertyValue> arrayElements;
  };

  SendPropType type = SendPropType::Int;
  std::int32_t lastWriteTick = -1;
  std::int64_t intValue = 0;
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  Overflow* overflow = nullptr;

  EntityPropertyValue() noexcept = default;
  ~EntityPropertyValue() noexcept { delete overflow; }
  EntityPropertyValue(const EntityPropertyValue& other)
      : type(other.type),
        lastWriteTick(other.lastWriteTick),
        intValue(other.intValue),
        x(other.x),
        y(other.y),
        z(other.z),
        overflow(other.overflow ? new Overflow(*other.overflow) : nullptr) {}
  EntityPropertyValue(EntityPropertyValue&& other) noexcept
      : type(other.type),
        lastWriteTick(other.lastWriteTick),
        intValue(other.intValue),
        x(other.x),
        y(other.y),
        z(other.z),
        overflow(other.overflow) {
    other.overflow = nullptr;
  }
  EntityPropertyValue& operator=(const EntityPropertyValue& other) {
    if (this == &other) return *this;
    type = other.type;
    lastWriteTick = other.lastWriteTick;
    intValue = other.intValue;
    x = other.x;
    y = other.y;
    z = other.z;
    if (other.overflow) {
      if (overflow) *overflow = *other.overflow;
      else overflow = new Overflow(*other.overflow);
    } else {
      delete overflow;
      overflow = nullptr;
    }
    return *this;
  }
  EntityPropertyValue& operator=(EntityPropertyValue&& other) noexcept {
    if (this == &other) return *this;
    delete overflow;
    type = other.type;
    lastWriteTick = other.lastWriteTick;
    intValue = other.intValue;
    x = other.x;
    y = other.y;
    z = other.z;
    overflow = other.overflow;
    other.overflow = nullptr;
    return *this;
  }

  const std::string& stringValue() const noexcept {
    static const std::string kEmpty;
    return overflow ? overflow->stringValue : kEmpty;
  }
  std::string& mutableStringValue() {
    if (!overflow) overflow = new Overflow();
    return overflow->stringValue;
  }
  const std::vector<EntityPropertyValue>& arrayElements() const noexcept {
    static const std::vector<EntityPropertyValue> kEmpty;
    return overflow ? overflow->arrayElements : kEmpty;
  }
  std::vector<EntityPropertyValue>& mutableArrayElements() {
    if (!overflow) overflow = new Overflow();
    return overflow->arrayElements;
  }
};
static_assert(sizeof(EntityPropertyValue) <= 40, "EntityPropertyValue must stay compact");

struct EntityState {
  std::int32_t classId = -1;
  std::unordered_map<std::string, EntityPropertyValue> properties;
};

struct RawSoundMessage {
  std::int32_t tick = 0;
  bool reliable = false;
  std::uint8_t count = 0;
  std::uint16_t payloadBits = 0;
  std::vector<std::uint8_t> payload;
};

struct DecodedSoundEvent {
  std::int32_t tick = 0;
  std::uint16_t soundIndex = 0;
  std::int32_t entityIndex = 0;
  std::uint16_t flags = 0;
  std::uint8_t channel = 0;
  std::uint8_t pitch = 100;
  float volume = 1.0f;
  // svc_Sounds SoundInfo_t::soundlevel: 9 bits, the per-sound attenuation level
  // the reference player turns into a reference radius. 0 is the decoder's
  // "not stored" value (the delta bit was clear and no earlier event in this
  // message set one) and is read downstream as the 60 dB default, not as a
  // silent sound.
  std::uint16_t soundLevel = 0;
  float delaySeconds = 0.0f;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  bool hasWireOrigin = false;
  bool ambient = false;
  bool sentence = false;
  bool valid = false;
  std::string resourceName;
};

// What one pass over a recording's decoded sound events produced. Every decoded
// event lands in exactly one bucket, so read == scheduled + unresolved +
// unplaceable + refused and nothing can vanish between the demo and the
// timeline.
struct SoundTimelineBuildCounts {
  std::size_t read = 0;        // decoded sound events the demo delivered
  std::size_t unresolved = 0;  // no precache entry, so no name to resolve
  std::size_t unplaceable = 0; // no usable origin, or the event precedes it
  std::size_t refused = 0;     // classified and placed, then refused by the scheduler
};

// Places a recording's decoded sound events on the playback-relative timeline
// exactly the way the product does: drop the nameless, subtract the
// packet-entry origin (a refusal when the subtraction is not possible), then
// scheduleSoundEvent so the filtered kinds stay in the timeline flagged as
// skipped rather than being silently dropped. This is the product's own
// placement, extracted so a probe cannot answer "what would the product
// schedule" with a re-implementation that disagrees. Returns the bucket counts;
// `timeline` is cleared first.
SoundTimelineBuildCounts buildSoundTimeline(const std::vector<DecodedSoundEvent>& events,
    bool originFound, std::int32_t originTick, double tickRate, SoundEventTimeline& timeline);

struct PlayerAnimEventSample {
  std::int32_t tick = 0;
  std::uint16_t entity = 0;
  std::uint16_t event = 0;
  std::int32_t data = 0;
  std::uint16_t weaponEntity = 0;  // Active weapon slot at event decode time (0 = unknown)
};

struct DemoWeaponFireEvent {
  std::int32_t tick = 0;
  std::int32_t endTick = 0;
  std::uint16_t playerEntity = 0;
  std::uint16_t entityIndex = 0;
  std::int32_t weaponId = -1;
  std::int32_t itemDefIndex = -1;
  std::string weaponClass;
  std::uint8_t source = 0;  // 0=anim, 1=clip1, 2=nextAttack, 3=projectileSpawn, 4=fireBullets
};

struct TempEntityEvent {
  std::int32_t tick = 0;
  std::string className;
  std::uint32_t classId = 0;
  bool reliable = false;
  bool hasDelay = false;
  std::uint8_t delayRaw = 0;
  std::size_t knownFieldCount = 0;
  bool hasOrigin = false;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  bool hasAngles = false;
  float angles[3] = {0.0f, 0.0f, 0.0f};
  bool hasPlayer = false;
  std::int64_t player = 0;
  bool hasWeaponId = false;
  std::int64_t weaponId = 0;
  bool hasMode = false;
  std::int64_t mode = 0;
  bool hasSeed = false;
  std::int64_t seed = 0;
  bool hasEvent = false;
  std::int64_t event = 0;
  bool hasEffectIndex = false;
  std::int64_t effectIndex = 0;
  bool hasMagnitude = false;
  std::int64_t magnitude = 0;
  bool hasScale = false;
  std::int64_t scale = 0;
  bool hasRadius = false;
  std::int64_t radius = 0;
  bool hasParticleName = false;
  std::string particleName;
  bool hasVelocity = false;
  float velocity[3] = {};
  std::int8_t shooterTeam = 0;        // Snapshot at fire tick (2=RED, 3=BLU, 0=unknown)
  std::int8_t shooterCritState = -1;  // Snapshot at fire tick (-1=unknown, 0=none, 1=crit, 2=mini)
  bool hasModelIndex = false;
  std::int64_t modelIndex = 0;
  bool hasOwner = false;
  std::int64_t owner = 0;
  bool hasLifeTime = false;
  std::int64_t lifeTime = 0;
  std::unordered_map<std::string, EntityPropertyValue> properties;
};

struct ProjectileTimelineEvent {
  std::int32_t tick = 0;
  std::string className;
  bool hasOrigin = false;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  bool hasDirection = false;
  float direction[3] = {0.0f, 0.0f, 0.0f};
  bool hasWeaponId = false;
  std::int64_t weaponId = 0;
  bool hasParticleName = false;
  std::string particleName;
  bool hasMagnitude = false;
  std::int64_t magnitude = 0;
  bool hasScale = false;
  std::int64_t scale = 0;
  bool hasRadius = false;
  std::int64_t radius = 0;
  bool hasVelocity = false;
  float velocity[3] = {};
  bool hasModelIndex = false;
  std::int64_t modelIndex = 0;
  bool hasOwner = false;
  std::int64_t owner = 0;
  bool hasLifeTime = false;
  std::int64_t lifeTime = 0;
};

struct AssetReference {
  std::uint16_t entityIndex = 0;
  std::int32_t classId = -1;
  std::string className;
  bool hasModelPath = false;
  std::string modelPath;
  // True when modelPath came from the modelprecache string table via
  // m_nModelIndex rather than from an entity string property. A real Source demo
  // only ever takes the first route, so this flag is what makes "the precache
  // lookup is the one doing the work" checkable instead of assumed.
  bool modelPathFromPrecache = false;
  // TF2 splits a weapon's model in two. DT_BaseEntity.m_nModelIndex (and
  // DT_BaseCombatWeapon.m_iViewModelIndex, which carries the same value) names
  // the first-person composite -- the class's c_*_arms model -- while
  // DT_BaseCombatWeapon.m_iWorldModelIndex names the weapon itself, which is what
  // a third-person or dropped weapon is drawn with. Measured on the POV demo at
  // server tick 55418, all eight held weapons read `modelIndex == viewModelIndex`
  // and neither equal to the world index (pistol 1097/1097 vs 255, medigun
  // 1060/1060 vs 261, knife 1088/1088 vs 240); modelprecache resolves 255 to
  // models/weapons/c_models/c_pistol/c_pistol.mdl and 1097 to
  // models/weapons/c_models/c_engineer_arms.mdl.
  bool hasWorldModelIndex = false;
  std::int64_t worldModelIndex = 0;
  bool hasViewModelIndex = false;
  std::int64_t viewModelIndex = 0;
  // True when modelPath came from m_iWorldModelIndex. Only ever set together
  // with modelPathFromPrecache: both routes go through the same table, and this
  // flag is what tells the two apart afterwards.
  bool modelPathFromWorldModelIndex = false;
  bool hasWeaponClass = false;
  std::string weaponClass;
  bool hasModelIndex = false;
  std::int64_t modelIndex = 0;
  bool hasWeapon = false;
  std::int64_t weapon = 0;
  bool hasItemDefIndex = false;
  std::int64_t itemDefIndex = 0;
  bool hasPaintKit = false;
  std::int64_t paintKit = 0;
  bool hasSkin = false;
  std::int64_t skin = 0;
  bool hasQuality = false;
  std::int64_t quality = 0;
};

// One property a packet actually wrote, addressed by its position in the
// class's flattened SendTable. Storing the index instead of the composed
// "owner.name" key keeps the record at 4 bytes + the value and makes it
// allocation-free; replay rebuilds the key from the table.
struct EntityPropChange {
  std::uint32_t propIndex = 0;
  EntityPropertyValue value;
};

struct DecodedBaselineCacheEntry {
  std::size_t generation = 0;
  const SendTableSchema* table = nullptr;
  const std::uint8_t* rawPtr = nullptr;
  std::size_t rawSize = 0;
  bool valid = false;
  bool ok = false;
  std::vector<EntityPropChange> changes;
  EntityState templateState;
};

struct EntityHistoryEvent {
  std::int32_t tick = 0;
  std::uint32_t packetOrdinal = 0;
  std::uint16_t entityIndex = 0;
  std::int32_t classId = -1;
  bool removed = false;
  // Enter events carry the complete post-update state (instance baseline plus
  // the wire properties). Preserve events carry only `changes`.
  bool fullState = false;
  // Optional so Preserve/Leave/Dormant/sharedState events avoid constructing an
  // empty std::unordered_map (2 heap allocations on MSVC STL) millions of times.
  std::optional<EntityState> state;
  // Properties touched by a Preserve update. Before this existed every event
  // deep-copied the whole EntityState; on koth_bagel_rc13 that is 1.39M copies
  // of a ~50-entry unordered_map and dominated the scan.
  std::vector<EntityPropChange> changes;
  // CA-01: PVS departure edge (updateType == 1, LeavePVS without FHDR_DELETE).
  // Source marks the entity dormant via NotifyShouldTransmit(SHOULDTRANSMIT_END)
  // (engine/cl_ents_parse.cpp:530-535, baseclientstate.cpp:243-275) while
  // keeping its last known state frozen rather than deleting or zeroing.
  bool dormant = false;
  std::uint32_t propWatchMask = 0;
  // Shared immutable Enter state used during disk-archived playback scans to avoid
  // duplicate EntityState unordered_map clones across baselines and history.
  std::shared_ptr<const EntityState> sharedState;

  const EntityState* resolvedState() const {
    if (sharedState) return sharedState.get();
    return state ? &(*state) : nullptr;
  }
};

struct ArchivedEntityStates;
struct ArchivedEntityStateCache;

struct EntityHistoryCheckpoint {
  std::int32_t tick = 0;
  std::uint32_t packetOrdinal = 0;
  std::vector<std::int32_t> classByIndex;
  std::vector<EntityState> states;
  // CA-01: PVS residency bitmap (2048 slots; 1 = dormant, 0 = resident) at the
  // checkpoint tick so live and archived snapshots retain dormancy state.
  std::vector<std::uint8_t> dormantByIndex;
  std::shared_ptr<const ArchivedEntityStates> diskStates;
  // Exact playback archives share immutable slots until each checkpoint is spilled.
  std::vector<std::shared_ptr<const EntityState>> sharedStates;
};

struct EntityHistoryPacket {
  std::int32_t tick = 0;
  std::int32_t deltaFrom = -1;
  std::uint32_t packetOrdinal = 0;
  std::size_t firstEvent = 0;
  std::size_t eventCount = 0;
  bool isDelta = false;
};

struct EntityHistoryLimits {
  std::size_t maxEvents = 8192;
  std::size_t maxCheckpoints = 8;
  std::size_t checkpointStride = 128;
  std::size_t archiveMax = 96;
  bool archiveOnDisk = false;
  bool retainArchivedDeltas = false;
};

struct ArchivedEntityHistory {
  EntityHistoryCheckpoint base;
  std::int32_t lastTick = -1;
  std::shared_ptr<const ArchivedEntityStates> deltas;
};

// ===========================================================================
// T53: PER-TICK PROJECTILE TRACK RETENTION  (ADDITIVE -- see the note below)
//
// WHY THIS EXISTS. The demo carries an observed position series for every
// projectile: on koth_bagel_rc13 an independent oracle shows
// CTFProjectile_Rocket and CTFGrenadePipebombProjectile writing m_vecOrigin on
// EVERY packet for a whole flight (entity 801 reads 75 contiguous ticks, 75
// origins, no gap), and that series contains gravity, a collision, a bounce and
// a deflection. The product could not see any of it, because
// queryEntitySnapshotAtOrBeforeTick answers with the newest retained CHECKPOINT
// at or before the requested tick -- on bagel the median gap between retained
// checkpoints is 822 ticks while a flight is 60-90 ticks, so a whole flight
// collapses into ONE frozen sample.
//
// WHY IT DOES NOT TOUCH THAT QUERY. T44, T45 and T46 assert against
// queryEntitySnapshotAtOrBeforeTick and their readings must not move, so this is
// a SECOND, independent retention with its own query. Nothing that existed
// changes behaviour; the existing path keeps its exact semantics and its exact
// readings.
//
// WHY ONLY PROJECTILES. Retaining every entity every tick is what the
// 2026-10-07 measurement priced at ~4.77 GB for this demo. A projectile row is
// small and there are ~3 live projectiles per tick, so the whole recording fits
// in a few MB. The bound is enforced (dropped rows are counted) and reported,
// not assumed.
// ===========================================================================
struct ProjectileModelSample {
  std::int32_t tick = -1;
  std::int32_t spawnTick = -1;
  std::int32_t classId = -1;
  std::uint16_t modelIndex = 0;
  std::uint32_t skin = 0;
  std::uint32_t body = 0;
  float hideSeconds = 0.0f;
  std::array<float, 12> matrix{};
};

enum class PlayerVisibility : std::uint8_t { Unknown, Alive, Hidden };

struct PlayerVisibilitySample {
  std::int32_t tick = -1;
  PlayerVisibility visibility = PlayerVisibility::Unknown;
  bool zoomed = false;
};

struct PlayerStanceSample {
  std::int32_t tick = -1;
  std::int32_t lifetime = -1;
  bool known = false;
  bool crouched = false;
  float eyeOffsetZ = 0.0f;
  std::int32_t eyeOffsetTick = -1;
};

struct RenderTrackSample {
  std::int32_t tick = -1;
  std::int32_t classId = -1;
  std::int32_t sequence = -1;
  float cycle = 0.0f;
  float playbackRate = 0.0f;
  std::int32_t modelIndex = -1;
  std::uint32_t effects = 0;
  bool hasCycle = false;
  bool hasPlaybackRate = false;
};

struct ViewModelSequenceSample {
  std::int32_t tick = -1;
  std::int32_t startTick = -1;
  std::int32_t sequence = -1;
  std::uint32_t owner = 0;
  std::uint32_t weapon = 0;
  std::uint32_t model = 0;
  std::uint32_t weaponModel = 0;
  std::int32_t weaponClass = -1;
  std::uint8_t viewModelIndex = 0;
  bool hidden = false;
  float playbackRate = 1.0f;
  float cycle = 0.0f;
  bool hasPlaybackRate = false;
  bool hasCycle = false;
};

struct ProjectileTrackSample {
  std::int32_t tick = 0;
  std::uint16_t entityIndex = 0;
  // WHICH LIFETIME OF THIS SLOT THE ROW BELONGS TO.
  //
  // Source reuses entity slots the moment a projectile is destroyed, so an index
  // does NOT identify a projectile -- it identifies a slot that many projectiles
  // pass through. Measured on bagel, slot 377 carries 25 separate projectile
  // lifetimes plus dozens of CSceneEntity ones, and the first version of this
  // layer merged all of them into one "series" of 12057 samples spanning 70,596
  // ticks. The merged series then reported a constant-velocity error of 1.27
  // million units on a map about 3400 units across -- a number that is pure
  // artifact, and exactly the kind of plausible-looking nonsense this whole
  // task exists to avoid.
  //
  // generation is incremented on every Enter/Delete transition of a slot, so
  // (entityIndex, generation) identifies one projectile and one only. A series is
  // built per (entityIndex, generation) pair, never per entityIndex.
  std::uint32_t generation = 0;
  std::int32_t classId = -1;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  // The team the projectile carried, when it carried one. Kept raw: the mapping
  // to RED/BLU belongs to the overlay, not to the decoder.
  bool hasTeam = false;
  std::int64_t teamRaw = 0;
  // The player handle the projectile names as its thrower/launcher, when it
  // names one. DT_BaseProjectile.m_hOriginalLauncher / DT_TFBaseRocket.m_hLauncher
  // / DT_BaseGrenade.m_hThrower / DT_BaseEntity.m_hOwnerEntity -- the first one
  // present wins, because on this corpus they agree when more than one is
  // written (rocket 683's Enter carries hOwnerEntity 679948 with
  // hOriginalLauncher and hLauncher both 895499, which decode to the same
  // player slot).
  bool hasOwner = false;
  std::uint32_t ownerHandle = 0;
  std::uint16_t ownerIndex = 0;
  bool critical = false;
  std::int32_t deflected = 0;
  std::int32_t type = 0;
};

struct ProjectileTrackLimits {
  // OPT-IN RETENTION, DEFAULT OFF.
  //
  // The rows below are read by projectile_track_probe and by nothing else: the
  // product and entity_protocol_probe scan a demo and never look at them. Paying
  // for them on every scan made opening one 70 MB corpus demo take 900 s -- the
  // bound was reached and each append then memmoved 400k rows to drop one. A
  // product run has no reading to show for that work, so collection is opt-in
  // for the same reason measureAppendCost is: a run pays only for readings it
  // asked for.
  bool enabled = false;
  // Rows retained, oldest dropped first. 400k rows is ~1M live projectiles'
  // worth of a 30-minute recording; the two demos measured here need ~15k each,
  // so the bound is loose in practice and its collision is counted.
  std::size_t maxSamples = 400000;
  // OPT-IN APPEND TIMING, DEFAULT OFF.
  //
  // The append is the one part of this layer that runs on the decode path, and
  // the judge rule for it is "median <= 0.5 ms and max <= 5 ms per packet". That
  // has to be a measurement, not an inference from "the decode is already doing
  // more work than this". Timing is behind a flag because a product run must not
  // pay a clock read per packet for a reading nobody asked for; the probe and the
  // gate turn it on and report the distribution.
  bool measureAppendCost = false;
};

// ===========================================================================
// N12-C: THE CAMERA TICK TRACK -- one narrow row per packet for the ONE entity
// the camera is looking at.
// ===========================================================================
//
// WHY THIS EXISTS. The first-person camera reads one entity's properties at the
// tick being drawn, and the only retention that answers "those properties at
// tick T" is entityHistory above -- whose entries are checkpoints spaced
// EntityHistoryLimits::checkpointStride apart and then thinned to archiveMax
// rows. So the answer is an at-or-before answer, and its age grows with that
// spacing: on the POV demo measured for this round, 96 archived rows sit 3152
// ticks apart (worst 4612), so a playback tick reads a snapshot 1707.8 ticks
// old on average and 4576 at worst (LEAD/n12c-retention-rootcause.md). The
// spacing is not loose by accident: one checkpoint of that demo is 8,701,402 B,
// and retaining every tick at that width is 2.41 TiB for one recording.
//
// WHAT IT IS INSTEAD. The camera needs ONE entity per tick, not every entity's
// properties per tick, so this retains a fixed-width row for the view target
// only -- the same trade T53 makes just above for projectiles, for the same
// reason. A row's tick is the packet's finalNetworkTick, which is the SAME value
// the playback clock publishes for that packet in packetServerTicks[row], so a
// playback position names its row by equality instead of falling back to the
// nearest older answer.
//
// WHAT IT IS NOT. It does not change what queryEntitySnapshotAtOrBeforeTick
// answers, what entityHistory retains, when it flushes, or how resolvePovEye
// reads today. It is a second retention with its own reader; the reader is step
// two and is not wired here.
//
// SIZING: 56 B per row (asserted in demo_header_camera.cpp). The POV demo
// appends 300,618 rows -- 16.1 MiB -- against entityHistoryArchive's 96 rows.
struct CameraTickSample {
  // The packet's server tick. Non-decreasing across the vector; see
  // cameraTickOrderingHolds.
  std::int32_t tick = -1;
  // WHICH entity this row is about, and which lifetime of it. entityIndex alone
  // is not an identity -- the slot can be recycled -- so (entityIndex,
  // generation) is, with generation the per-slot counter bumped on every Enter
  // and Delete (projectileTrackSlotGeneration, which this shares rather than
  // duplicating).
  std::uint16_t entityIndex = 0;
  std::uint16_t reserved = 0;  // explicit padding: keeps the row 4-byte aligned
  std::int32_t classId = -1;
  std::uint32_t generation = 0;
  float origin[3] = {};  // m_vecOrigin, map units
  // The player's own view offset, AS READ. This is a reading, not a camera:
  // the (0, 300] plausibility gate the POV path applies to it is consumer
  // policy (main.cpp:517-523) and is deliberately not applied here.
  float viewOffsetZ = 0.0f;
  float angles[3] = {};  // m_angEyeAngles / m_angRotation, degrees
  std::int32_t lifeState = 0;    // m_lifeState / m_iLifeState raw, when present
  std::int32_t observerMode = 0; // m_iObserverMode raw, when present
  // Which readings above were actually present in the entity state. A set bit
  // means "the value was read", never "the value is plausible"; see the note on
  // viewOffsetZ. Bits are the kCameraHas* constants below.
  std::uint32_t flags = 0;
};

// Bit values for CameraTickSample::flags. constexpr rather than enum class so a
// row reads as a plain mask (row.flags & kCameraHasOrigin) with no cast.
constexpr std::uint32_t kCameraHasOrigin = 1u << 0;
constexpr std::uint32_t kCameraHasViewOffset = 1u << 1;
constexpr std::uint32_t kCameraHasAngles = 1u << 2;
constexpr std::uint32_t kCameraHasLifeState = 1u << 3;
constexpr std::uint32_t kCameraHasObserverMode = 1u << 4;

struct CameraTrackLimits {
  // OPT-IN RETENTION, DEFAULT OFF -- the same contract and the same reason as
  // ProjectileTrackLimits::enabled above: the product does not read these rows
  // (step two does), so a product scan must not pay 16 MiB of retention and a
  // per-packet append for a reading nobody asked for. The probe turns it on
  // explicitly, which is why the product's default reading is zero.
  bool enabled = false;
  // Rows retained, oldest dropped first. 400k rows covers the longest recording
  // measured here (300,618 rows) with headroom; the collision is counted, never
  // absorbed silently.
  std::size_t maxSamples = 400000;
};

// ===========================================================================
// CA-02a: THE ENTITY TRANSFORM TRACK -- one row per CHANGE of a drawable
// entity's placement, retained for the interpolation view (CA-02b).
// ===========================================================================
//
// WHY A ROW IS NOT WRITTEN EVERY TICK. A 30-minute recording holds ~70k packets
// and up to 2048 live slots; a row per slot per packet is what the 2026-10-07
// measurement priced at roughly 4.77 GB for one demo. Source itself only sends a
// field when it changes (c_baseentity.cpp:2546-2568), so the retained rows follow
// the same rule: a row exists when a drawable entity's placement differs from the
// placement last retained for that lifetime. Static geometry costs one row per
// lifetime; a moving player costs rows at the packet rate while it moves.
//
// WHAT "DRAWABLE" MEANS HERE, AND WHY IT IS A READING. The retention cannot ask
// the renderer which entities the final frame draws -- that set depends on the
// camera, and the camera is a later step (D-32). It records the entities the
// renderer COULD draw: the player classes, and any entity whose state carries a
// non-zero m_nModelIndex. The class test is a name prefix (CTFPlayer), never a
// pinned id, for the reason T53 documents: class ids belong to one recording.
// A slot that is not drawable is classified once per lifetime and skipped
// afterwards, so the walk over 2048 slots does not rescan its properties.
//
// WHO READS IT. Nothing in the product yet: CA-02a is retention and sizing.
// CA-02b adds the interpolation view and CA-02c wires it behind --entity-interp.
struct EntityTransformSample {
  std::int32_t tick = 0;         // the packet's final server tick
  std::uint16_t entityIndex = 0;
  // Which readings this row carries (kEntityTransform* below) plus the two
  // classification bits. A set bit means "the value was read", never "it is
  // interesting"; origin and angles can be absent on an attached cosmetic.
  std::uint16_t flags = 0;
  std::uint32_t generation = 0;  // (entityIndex, generation) is the identity
  std::int32_t classId = -1;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float angles[3] = {0.0f, 0.0f, 0.0f};
  // The entity this one is parented to, as an INDEX, and the attachment point.
  // -1 means "no parent". An attached entity's own origin is not what a renderer
  // uses, so CA-02b must hold rather than lerp across a parent change.
  std::int32_t moveParent = -1;
  std::int32_t parentAttachment = 0;
};
static_assert(sizeof(EntityTransformSample) == 48,
              "EntityTransformSample is the sizing unit of the CA-02a byte budget "
              "(see entity_transform_track.h); growing it changes the budget arithmetic.");

constexpr std::uint16_t kEntityTransformHasOrigin = 1u << 0;
constexpr std::uint16_t kEntityTransformHasAngles = 1u << 1;
constexpr std::uint16_t kEntityTransformHasMoveParent = 1u << 2;
constexpr std::uint16_t kEntityTransformHasParentAttachment = 1u << 3;
constexpr std::uint16_t kEntityTransformDormant = 1u << 4;
constexpr std::uint16_t kEntityTransformDrawableByModel = 1u << 5;
constexpr std::uint16_t kEntityTransformPlayerClass = 1u << 6;

struct EntityTransformLimits {
  // OPT-IN RETENTION, DEFAULT OFF -- same contract as ProjectileTrackLimits and
  // CameraTrackLimits: the product reads no row yet (CA-02b does), so a product
  // scan must not pay for them.
  bool enabled = false;
  // Rows retained. The default is set so the byte budget holds by construction:
  // 1,200,000 rows * 48 B = 57.6 MB, plus at most one 64k-row growth step (3 MB)
  // and the side tables (~14 KB), which is 60.6 MB against the 64 MB limit. A
  // recording that hits this cap stops retaining and says so; it does not silently
  // evict the oldest rows, because a playback that loses the beginning of the demo
  // is worse than one that loses the end, and both are reported either way.
  std::size_t maxSamples = 1200000;
  // Record movement at most once per N ticks per lifetime. 1 = every change. This
  // is the documented downsample for a recording that exceeds the budget: raising
  // it multiplies the covered tick range by N at the same byte cost. Structural
  // transitions (dormancy, parent, attachment) always keep their own row.
  std::int32_t minTickStride = 1;
  // OPT-IN APPEND TIMING, DEFAULT OFF, same reason as T53's: the append runs on
  // the decode path and a product run must not pay a clock read per packet.
  bool measureAppendCost = false;
  // Interactive playback samples supported classes from packet changes.
  bool interactiveClasses = false;
};
// D84-3/X1: the tick-pure animation phase's travelled-distance sink. A row is the
// cumulative XY(+Z) distance a SKINNED ENTITY (a player, or -- since the 2026-12-02
// D-26 owner ruling -- a prop/vehicle/buildable/ragdoll) has travelled since its
// lifetime began, stamped
// with the server tick it was measured on, so the phase can be a pure function of
// (tick, class, stance) instead of an accumulator that depends on which frames the
// renderer happened to draw. The 8 B row is the whole point: the transform track's
// 48 B rows exist to rebuild poses, this one only has to answer "how far by tick N".
// The identity (slot, generation) lives on the SERIES, not on every row -- widening the
// row to carry it doubles the memory for a constant.
struct TravelledSample {
  std::int32_t tick = 0;
  float travelled = 0.0f;
};

struct TravelledSeries {
  std::uint16_t slot = 0;
  std::uint32_t generation = 0;
  std::vector<TravelledSample> rows;  // strictly increasing tick
  float lastTravelled = 0.0f;
  bool hasPrevOrigin = false;
  float prevOrigin[3] = {0.0f, 0.0f, 0.0f};
  std::int32_t prevTick = -1;
};

struct TravelledTrackLimits {
  // OPT-IN RETENTION, DEFAULT OFF -- same contract as the three tracks above: the
  // product with the switch off must not pay for it.
  bool enabled = false;
  // Rows retained across ALL series. 1,540,000 rows * 8 B = 11.8 MB, plus at most one
  // 65536-row growth step per live series (0.5 MB each) -- inside the 64 MB budget the
  // other tracks share. A recording that hits this cap stops retaining and names why.
  std::size_t maxSamples = 1540000;
  // [DA] recording.rs:1585-1600 MAX_STRIDE: a single-tick jump longer than this is a
  // respawn or a teleport, not travel, so the accumulated distance restarts there.
  float maxStrideUnits = 300.0f;
};
// True when `className` is one of the projectile classes T53 tracks. THE TEST IS
// THE NAME, NEVER THE ID: class ids belong to one recording's server class table
// (CTFViewModel measures 320 on one demo and 18 on another), so a pinned id is a
// rule that quietly stops matching. The list is explicit and closed because a
// substring rule is wrong in both directions on the real table -- measured over
// bagel's 355 server classes, CTFRocketLauncher / CTFGrenadeLauncher /
// CTFPipebombLauncher / CTFFlameThrower / CTFJar / CTFBottle / CTFPowerupBottle /
// CTFRocketPack all match a projectile keyword and are weapons or held items at
// origin (0,0,0), while CTFGrenadePipebombProjectile -- the second most common
// real projectile at 774 spawns -- matches no "CTFProjectile_" prefix at all.
bool isProjectileTrackClass(const std::string& className);
const std::vector<std::string>& projectileTrackClassNames();

enum class EntitySnapshotQueryStatus {
  Available,
  Checkpoint,
  NoHistory,
  TickBeforeHistory,
  Gap,
  DeltaBaseMissing,
};

enum class DemoViewSource : std::uint8_t { None = 0, CmdInfo = 1, FixAngle = 2 };

struct DemoViewSample {
  std::int32_t tick = 0;
  std::uint32_t flags = 0;
  float origin[3] = {};
  float angles[3] = {};
  float localAngles[3] = {};
  bool hasOrigin = false;
  bool hasAngles = false;
  bool hasLocalAngles = false;
  DemoViewSource source = DemoViewSource::None;
  // T63-F1: true when this sample came from a command 1 (signon) block. The
  // signon block's entry tick is a server-connect tick (10252 on snakewater),
  // not a position in the data-packet sequence (1, 2, 3...), so a sample from
  // it must never be mixed into the ordered data-packet samples.
  bool fromSignon = false;
};

enum class DemoRecordingKind { Unknown, SourceTv, Pov };

struct DemoRecordingClassification {
  DemoRecordingKind kind = DemoRecordingKind::Unknown;
  bool headerName = false;
  bool serverInfoHltv = false;
  bool serverInfoReplayBit = false;
  std::int32_t playerSlot = -1;
  std::int32_t recorderEntityIndex = -1;
  std::string recorderName;
  const char* label = "unknown";
};

// One entry (field) of a game-event definition: the field name and its wire
// value type. The definition is the only schema a svc_GameEvent payload has --
// the wire carries no per-value type tag -- so a definition/table mismatch
// silently produces garbage values and the decoder must validate the consumed
// bit count against the event's declared length instead of trusting the table.
enum class GameEventValueType : std::uint8_t {
  None = 0,
  String = 1,
  Float = 2,
  Long = 3,
  Short = 4,
  Byte = 5,
  Boolean = 6,
  Local = 7,
};

struct GameEventEntry {
  std::string name;
  GameEventValueType kind = GameEventValueType::None;
};

// svc_GameEventList sends the whole table (414 definitions, ids 0..413 in both
// local samples). Lookup is by table POSITION, matching the reference parser's
// event_definitions.get(id): the table is sent in id order but the wire id is
// still checked against the table size before indexing, never used as an
// unchecked index.
struct GameEventDefinition {
  std::uint16_t id = 0;
  std::string name;
  std::vector<GameEventEntry> entries;
};

// One decoded svc_GameEvent, in wire order. The three coordinates
// (tick, packetOrdinal, messageBit) are the identity of an event: tick alone is
// ambiguous -- bagel has 2,915 ticks carrying more than one event and tick 334
// carries 209 of them -- so any dedupe/navigation key that drops either the
// packet ordinal or the bit offset loses events.
struct DemoGameEvent {
  std::int32_t tick = 0;
  std::uint16_t eventId = 0;
  std::string name;
  std::vector<std::pair<std::string, std::string>> fields;
  std::uint32_t packetOrdinal = 0;
  std::uint32_t messageBit = 0;
};

// A decoded entry of the "userinfo" network string table: the only place a Source
// demo carries a player's name, userid and Steam identity.
//
// WHY A STRING TABLE AND NOT svc_UserInfo
//   The 6-bit svc_ space this decoder walks has no user-info message: the local
//   Rust reference decodes every type TF2 emits (Empty..CmdKeyValues) and none of
//   them carries player identity, and the corpus confirms it -- no demo emits a
//   type outside that list (unknown_message_packets = 0 on all nine). Identity
//   instead arrives as a string table named "userinfo", one entry per client
//   slot, whose entry USER DATA is a player_info_t. Reading that table is what
//   turns every "NAME ?" placeholder into a real name.
//
// SLOT -> ENTITY
//   Source gives each client slot exactly one player entity, in slot order, with
//   entity index == slot + 1. entityIndex records that derivation; the gate
//   cross-checks it against the userid/entity pairs the game events carry.
struct DemoUserInfoEntry {
  std::uint32_t entryIndex = 0;
  std::uint32_t entityIndex = 0;
  std::uint32_t userId = 0;
  std::string name;
  // The entry's text on the wire. Kept as a cross-check against the name inside
  // the user data: a layout that decodes to a different string than the table
  // text is a layout that misread the struct, not a player who renamed.
  std::string tableText;
  std::string guid;
  std::uint32_t friendsId = 0;
  std::string friendsName;
  bool fakePlayer = false;
  bool isHltv = false;
  bool isReplay = false;
  std::int32_t firstTick = -1;
  std::int32_t lastTick = -1;
  std::uint32_t updateCount = 0;
  std::uint32_t userDataBytes = 0;
  // The raw player_info_t bytes, kept so a caller can show what was decoded
  // instead of asking the reader to trust the parse.
  std::vector<std::uint8_t> userData;
  // 0 = unversioned player_info_t (name[32] at byte 0), 1 = versioned layout
  // (version/xuid prefix, name[32] at byte 16), 0xff = user data present but no
  // layout satisfied every invariant. The id is a reading, never a guess from
  // the payload length: both layouts fit inside 132..148 bytes.
  std::uint32_t layoutId = 0xffu;
  bool parsed = false;
};

// One name observation, stamped with the server tick of the packet that carried
// it. The server re-sends a userinfo entry when a player changes their name, so
// this is the history a seek has to respect: resolving at tick T must use the
// observation with the greatest tick <= T, and must not depend on the order the
// seeks happen in.
struct DemoUserInfoSample {
  std::int32_t tick = -1;
  std::uint32_t entryIndex = 0;
  std::uint32_t userId = 0;
  std::string name;
};

// task-35: opt-in anomaly tick audit capture. Incomplete type here on purpose:
// the audit module owns it, and this header must not depend on that module.
class DemoTickAuditCapture;

// task-40: opt-in per-slot lifetime capture. Same shape and same reason as the
// audit capture above -- the module owns the type and this header stays clear of
// it. Null means off, and every hook is then a single pointer test.
struct WearableSlotCapture;

struct DemoNetworkSummary {
  // Null unless a caller asked for the tick audit. The scan feeds it packet
  // boundaries, m_flSimulationTime writes and CTEPlayerAnimEvents; when null,
  // every hook is a single pointer test.
  DemoTickAuditCapture* tickAuditCapture = nullptr;
  // task-40: null unless a caller asked for wearable attribution. The two sites
  // that advance projectileTrackSlotGeneration feed it a (slot, generation) entry
  // so a tick INSIDE the recording can be answered with the generation that was
  // live then, instead of the one the slot carries at the end of the scan.
  WearableSlotCapture* wearableSlotCapture = nullptr;
  std::size_t packetsScanned = 0;
  std::size_t malformedPackets = 0;
  std::size_t unknownMessagePackets = 0;
  std::size_t serverInfoCount = 0;
  std::size_t signonStateCount = 0;
  std::size_t classInfoCount = 0;
  std::size_t setViewCount = 0;
  std::uint32_t lastViewEntity = 0;
  std::vector<DemoViewSample> viewSamples;
  std::size_t viewSamplesDropped = 0;
  std::size_t fixAngleDecoded = 0;
  float lastFixAngle[3] = {};
  bool lastFixAngleValid = false;
  bool lastFixAngleRelative = false;
  std::uint32_t serverClassCount = 0;
  std::vector<std::string> serverClassNames;
  std::vector<std::string> serverDataTableNames;
  bool classCreateOnClient = false;
  std::uint32_t lastSignonState = 0;
  std::uint32_t signonSpawnCount = 0;
  std::size_t netTickCount = 0;
  std::int32_t lastNetworkTick = -1;
  std::uint32_t lastNetworkTickRaw = 0;
  bool lastNetworkTickRawValid = false;
  // T63-F1: the demo carries two tick spaces and they are not the same number.
  // firstSignonEntryTick is the entry tick of the first command 1 (signon)
  // block; first/lastDataEntryTick are the entry ticks of the command 2 (data)
  // blocks; firstDataNetTick is the first svc_NetTick (server tick) decoded from
  // a data packet. net_minus_entry is the constant offset between the spaces --
  // a reading, never a guess.
  std::int32_t firstSignonEntryTick = -1;
  std::int32_t firstDataEntryTick = -1;
  std::int32_t lastDataEntryTick = -1;
  std::int32_t firstDataNetTick = -1;
  std::size_t signonViewSamples = 0;
  std::size_t viewSamplesOutOfOrder = 0;
  // T63-F1 diagnosis: how many data packets carried their OWN svc_NetTick and
  // whether the first data packet did. Both readings are known ticks; the
  // distinction is whether the packet stamped it or the persistent networkTick
  // was already valid when the packet arrived (carry-over).
  std::size_t packetsWithOwnNetTick = 0;
  std::int32_t firstDataPacketOwnNetTick = -1;  // -1 not recorded, 0 no, 1 yes
  // T63-F1 fix: two tick spaces, kept apart. packetServerTicks[i] is the server
  // tick (svc_NetTick) in force at PLAYBACK tick i. The playback tick is the
  // demo tick counter, and data entry tick == firstDataEntryTick + playback
  // tick, so row i is the packet recorded at entry tick firstDataEntryTick + i
  // -- not the i-th packet: S1 drops 22 packets and S5 drops 4348, which slides
  // any packet-ordinal index by that many ticks.
  // A row with no packet of its own holds the previous recorded packet's tick,
  // because a dropped packet still renders (the entity query is at-or-before);
  // packetServerTickOwn[i] is 1 only where a packet really exists and the held
  // rows are counted in serverTickHeldCount. A tick before the first recorded
  // packet stays unknown: it is never inferred by adding an offset.
  std::vector<std::int32_t> packetServerTicks;
  std::vector<std::uint8_t> packetServerTickKnown;
  std::vector<std::uint8_t> packetServerTickOwn;
  std::size_t dataPacketCount = 0;
  std::size_t serverTickKnownCount = 0;
  std::size_t serverTickHeldCount = 0;
  std::size_t serverTickGaps = 0;    // recorded packets: table[i] > table[i-1]+1
  std::size_t serverTickStalls = 0;  // recorded packets: table[i] <= table[i-1]
  std::size_t viewSamplesOutOfOrderAfterRepair = 0;
  // Two cmdinfo samples for the same entry tick are legal (a packet can carry
  // more than one). The repair keeps the LAST one, because that is the pose the
  // decoder saw last; the count is published so a gate can see the repair did
  // something rather than assume it.
  std::size_t viewSamplesDuplicates = 0;
  // FixAngle samples carry server ticks while cmdinfo samples carry entry ticks;
  // mixing them in one vector made the sequence non-monotonic. They live here.
  std::vector<DemoViewSample> fixAngleSamples;
  bool viewSamplesOrdered = true;  // post-repair check; upper_bound needs this
  std::size_t printCount = 0;
  std::size_t setConVarCount = 0;
  std::size_t setConVarPairCount = 0;
  std::size_t tempEntitiesCount = 0;
  std::size_t tempEventCount = 0;
  std::size_t tempPayloadBits = 0;
  std::size_t tempEventHeadersDecoded = 0;
  std::size_t tempEventDecodeFailures = 0;
  std::size_t tempPropDecodedCount = 0;
  std::size_t tempClientProjectileCount = 0;
  std::size_t tempParticleEffectCount = 0;
  std::size_t tempExplosionCount = 0;
  std::size_t tempFireBulletsCount = 0;
  std::size_t tempPlayerAnimEventCount = 0;
  std::size_t tempFireBulletsFieldHits = 0;
  std::size_t tempParticleEffectFieldHits = 0;
  std::size_t tempExplosionFieldHits = 0;
  std::size_t tempPlayerAnimEventFieldHits = 0;
  // N20 step 0 (2026-11-22): tempEntityEvents keeps at most kTempEntityRetentionCap
  // rows. Every decoded event past the cap used to vanish without a count, so a
  // reader could not tell "the demo had no more effects" from "the decoder stopped
  // keeping them" (68133 decoded vs 16384 kept on the N20 sample). Both numbers
  // below count EVERY decoded event, kept or not.
  static constexpr std::size_t kTempEntityRetentionCap = 16384u;
  std::size_t tempEntityEventsDroppedCap = 0;
  // Decoded temp events by server class name (including ones past the cap). This
  // is the census N20 needs before drawing anything: which effect classes the wire
  // actually carries (CTETFParticleEffect names, CTETFBlood, ...). Read only by
  // demo_open_probe --temp-census; the product does not consult it.
  std::unordered_map<std::string, std::size_t> tempClassCensus;
  std::vector<TempEntityEvent> tempEntityEvents;
  // Third-person animation keeps the whole match independently of the cap
  // on diagnostic temporary entities and their property maps.
  std::vector<PlayerAnimEventSample> playerAnimEvents;
  std::vector<ProjectileTimelineEvent> projectileTimeline;
  std::vector<DemoWeaponFireEvent> weaponFireEvents;
  std::unordered_map<std::uint16_t, std::size_t> activeProjectileFireIndex;
  std::vector<AssetReference> assetReferences;
  std::size_t assetModelIndexKnown = 0;
  std::size_t assetWeaponKnown = 0;
  std::size_t assetItemDefKnown = 0;
  std::size_t assetPaintKitKnown = 0;
  std::size_t assetSkinKnown = 0;
  std::size_t assetQualityKnown = 0;
  std::size_t assetIdentityUnknown = 0;
  std::size_t assetModelPathKnown = 0;
  std::size_t assetModelPathFromPrecache = 0;
  // Carried an m_nModelIndex that the modelprecache table did not resolve. This
  // is the number that must be zero on a healthy demo: a non-zero value means
  // the entity referenced a model the table never declared, and the renderer has
  // no path to load.
  std::size_t assetModelIndexUnresolved = 0;
  // Carried m_nModelIndex == 0. Kept separate from the unresolved count because
  // 0 is Source's "this entity has no model" sentinel and modelprecache does not
  // declare index 0; folding the two together would bury a real table miss in
  // the noise of every trigger and logic entity in the map.
  std::size_t assetModelIndexZero = 0;
  // Carried an m_nModelIndex outside the range a precache entry can occupy.
  // Source uses negative values as the "this entity has no model" sentinel, and
  // the local demos send -22 / -4 rather than -1 for it. Those arrive here as
  // unsigned 32-bit patterns (0xFFFFFFEA / 0xFFFFFFFC) because the sendprop is
  // read without sign extension, so the test is `outside [1, 0xffff]` rather
  // than `negative` -- measuring that distinction is what this counter is for.
  std::size_t assetModelIndexOutOfRange = 0;
  // Largest unresolved in-range m_nModelIndex (1..0xffff). Only a non-zero value
  // here means the entity named a model the table never declared. The sentinels
  // above must not be allowed to fill this in, or a real miss hides among them.
  std::int64_t assetModelIndexUnresolvedMax = -1;
  // The world-model route, counted separately from the m_nModelIndex route above
  // so that adding it could not quietly move a reading the P1 round recorded.
  // `known` is presence only (the state carries m_iWorldModelIndex); the other
  // three partition it by value, mirroring the m_nModelIndex buckets exactly so
  // the two routes can be compared bucket for bucket.
  std::size_t assetWorldModelIndexKnown = 0;
  // Named a declared, non-empty modelprecache entry. Every weapon entity's world
  // index should land here on a healthy demo.
  std::size_t assetWorldModelIndexResolved = 0;
  // Held the 0 sentinel, so the m_nModelIndex route below stays in charge.
  std::size_t assetWorldModelIndexZero = 0;
  // In [1, 0xffff] but the table never declared it. The world-route counterpart
  // of assetModelIndexUnresolved, and the one that must be zero for the same
  // reason: a weapon whose world index names no entry cannot be drawn.
  std::size_t assetWorldModelIndexUnresolved = 0;
  std::size_t assetWorldModelIndexOutOfRange = 0;
  // Largest unresolved world index; -1 when none, matching the m_nModelIndex
  // convention above.
  std::int64_t assetWorldModelIndexUnresolvedMax = -1;
  // References whose modelPath came from m_iWorldModelIndex. This is the count
  // that says the wiring is doing something: before it existed every weapon
  // render request named its c_*_arms model instead of the weapon.
  std::size_t assetModelPathFromWorldModelIndex = 0;
  // The subset of those where the m_nModelIndex route could not have produced a
  // path at all -- no such property in the state, or a value that names no
  // declared entry. Measured on the nine-demo probe set this is the *only* thing
  // that makes assetModelPathKnown move: it rose 451 -> 454 on snakewater, where
  // three weapons (CTFKnife 382, CTFMinigun 428, CTFLunchBox 429) carry
  // m_iWorldModelIndex and no m_nModelIndex whatsoever, and it did not move on the
  // other eight demos, where the 32/33/58... world-model paths only *replace* a
  // path the old route would have named anyway. That makes
  // `delta(assetModelPathKnown) == assetModelPathWorldModelOnly` an identity a
  // check can assert, instead of a movement a reader has to trust.
  std::size_t assetModelPathWorldModelOnly = 0;
  // m_iViewModelIndex == m_nModelIndex. Both name the first-person composite, so
  // they agree wherever both are set. They are NOT always equal: on the POV demo
  // the syringe gun and the Crusader's Crossbow read m_iViewModelIndex 0 against
  // m_nModelIndex 249 / 381, and on both demos some weapons read 0 in the view
  // slot because no packet ever wrote it. Counting the three cases apart is what
  // keeps "0 means unset" a measurement instead of an assumption -- a real
  // conflict between the two slots would land in `Differs` and nowhere else.
  std::size_t assetWeaponViewModelIndexAgrees = 0;
  std::size_t assetWeaponViewModelIndexZero = 0;
  std::size_t assetWeaponViewModelIndexDiffers = 0;
  std::size_t assetWeaponClassKnown = 0;
  std::size_t soundMessageCount = 0;
  std::size_t soundEventCount = 0;
  std::size_t reliableSoundCount = 0;
  std::size_t soundPayloadBits = 0;
  // P3b/N21 (task B): why a sound message was not captured into rawSoundMessages. The
  // budgets themselves (64 KiB payload, 4096 messages) are unchanged; naming the reason is
  // what lets a designed drop be counted apart from a decode failure.
  // PayloadTooLarge is currently unreachable (payloadBits <= 65535, see demo_header_sound.cpp);
  // MessageCap is the budget that actually fires on the corpus. Both are named so a future wire
  // change stays countable instead of silently collapsing into "failure".
  enum class SoundDropReason { PayloadTooLarge, MessageCap };
  std::vector<RawSoundMessage> rawSoundMessages;
  // Designed-drop total. Always equals the sum of the two per-reason counters below; both are
  // maintained together in recordDroppedSoundMessage() (native/src/demo_header_sound.cpp).
  std::size_t rawSoundMessagesDropped = 0;
  std::size_t rawSoundMessagesDroppedPayloadTooLarge = 0;  // SoundDropReason::PayloadTooLarge
  std::size_t rawSoundMessagesDroppedMessageCap = 0;       // SoundDropReason::MessageCap
  std::vector<DecodedSoundEvent> decodedSoundEvents;
  // N21(c): decoded events past the 65536-event memory guard. Counted so "the list is complete"
  // is a reading: before this, the tail past 16384 was dropped with no counter at all.
  std::size_t decodedSoundEventCapDrops = 0;
  // Decode failures only: messages whose payload *was* captured and whose event block could
  // not be read. A designed drop is counted above and is never decoded, so it can never land
  // here (conflating the two is what made 20921 designed drops read as 20923 failures).
  std::size_t decodedSoundEventFailures = 0;
  std::size_t decodedSoundResourceMatches = 0;
  std::size_t decodedSoundResourceMisses = 0;
  std::size_t voiceInitCount = 0;
  std::size_t voiceDataCount = 0;
  std::size_t voicePayloadBits = 0;
  // Message types the reference parser implements and this decoder used to
  // abandon packets on. Counts are kept so "the decoder was actually reached"
  // is a reading, not an assumption about dead code.
  std::size_t fileMessageCount = 0;
  std::size_t setPauseCount = 0;
  std::size_t bspDecalCount = 0;
  std::size_t menuCount = 0;
  std::size_t cmdKeyValuesCount = 0;
  bool setPauseState = false;
  std::size_t updateStringTableCount = 0;
  std::size_t packetEntitiesCount = 0;
  std::size_t packetEntityUpdates = 0;
  std::size_t packetEntityPayloadBits = 0;
  std::size_t packetEntityHeaderUpdates = 0;
  std::size_t packetEntityEnterCount = 0;
  std::size_t packetEntityPreserveCount = 0;
  std::size_t packetEntityLeaveCount = 0;
  std::size_t packetEntityDeleteCount = 0;
  std::size_t packetEntityDeltaCount = 0;
  std::size_t packetEntityDeltaBaseUnavailableCount = 0;
  std::int32_t firstPacketEntitiesUnavailableTick = -1;
  std::int32_t firstPacketEntitiesUnavailableFrom = -1;
  std::size_t packetEntityDecodeFailures = 0;
  std::size_t entityPropMissingTableFailures = 0;
  std::size_t entityPropIndexFailures = 0;
  std::size_t entityPropValueFailures = 0;
  std::size_t entityUnknownStateFailures = 0;
  std::size_t entityUpdateHeaderFailures = 0;
  std::int32_t firstEntityUnknownStateTick = -1;
  std::int32_t firstEntityUnknownStateEntity = -1;
  std::int32_t firstEntityUnknownStateUpdate = -1;
  std::int32_t firstEntityUnknownStateMaxEntries = -1;
  std::int32_t firstEntityUnknownStateUpdatedEntries = -1;
  std::int32_t firstEntityUnknownStatePayloadBits = -1;
  std::int32_t firstEntityUnknownStateDiff = -1;
  std::int32_t firstPacketEntitiesTick = -1;
  std::int32_t firstPacketEntitiesMaxEntries = -1;
  std::int32_t firstPacketEntitiesUpdatedEntries = -1;
  std::int32_t firstPacketEntitiesPayloadBits = -1;
  std::int32_t firstPacketEntitiesDelta = -1;
  std::int32_t firstPacketEntitiesDeltaTick = -1;
  std::int32_t firstPacketEntitiesDeltaFrom = -1;
  std::int32_t firstPacketEntitiesEnterTick = -1;
  std::int32_t firstPacketEntitiesPreserveTick = -1;
  std::int64_t firstPacketEntitiesFirstUpdateBit = -1;
  std::int32_t firstPacketEntitiesFirstDiff = -1;
  std::int64_t firstPacketEntitiesMessageBit = -1;
  std::int32_t firstEntityPropFailureClass = -1;
  std::int32_t firstEntityPropFailureIndex = -1;
  std::int32_t firstEntityPropFailureTick = -1;
  std::int32_t firstEntityPropFailureEntity = -1;
  std::string firstEntityPropFailureStage;
  std::string firstEntityPropFailureName;
  std::int32_t firstEntityPropFailureType = -1;
  std::int32_t firstEntityPropFailureFlags = -1;
  std::int32_t firstEntityPropFailureBits = -1;
  std::int32_t firstTempEntityFailureTick = -1;
  std::int32_t firstTempEntityFailureClass = -1;
  std::int32_t firstTempEntityFailurePayloadBits = -1;
  std::string firstTempEntityFailureStage;
  std::string firstTempEntityFailureName;
  std::int32_t firstTempEntityFailureType = -1;
  std::int32_t firstTempEntityFailureFlags = -1;
  std::int32_t firstTempEntityFailureBits = -1;
  std::size_t activeEntityCount = 0;
  std::size_t maxActiveEntityCount = 0;
  std::vector<std::int32_t> entityClassByIndex;
  std::vector<EntityState> entityStates;
  // CA-01: PVS dormancy write path. Off by default: with this false the decoder
  // behaves like 054fb628 -- no LeavePVS history event, no bitmap allocation, no
  // counter writes -- so a default-off scan is byte-identical to the base build.
  // The caller sets it before scanning (setEntityDormantEnabled); the edge hooks
  // also check it, so a direct call cannot write while the path is disabled.
  bool entityDormantEnabled = false;
  // CA-02b: a caller that runs the interpolation check with dormancy collection
  // deliberately OFF (demo_open_probe --entity-interp-red-late) must not have it
  // re-armed underneath it. appendEntityTransformSamples() arms dormancy as a
  // late safety net for callers that forgot; this flag says "off was chosen, not
  // forgotten", so the red control can observe an empty dormant set.
  bool entityDormantSuppressed = false;
  // CA-01 / T5.3: per-slot PVS residency bitmap (2048 slots; 1 = Leave without Delete),
  // transition counters, and exact per-entity [enterTick, leaveTick) spans for seek.
  struct EntityPvsSpan {
    std::int32_t enterTick = 0;
    std::int32_t leaveTick = 0x7fffffff;
    std::uint32_t generation = 0;
  };
  std::vector<std::uint8_t> entityDormant;
  std::vector<std::vector<EntityPvsSpan>> entityPvsSpans;
  bool entityPvsSpansBuilt = false;
  std::size_t entityDormantDepartures = 0;
  std::size_t entityDormantReturns = 0;
  struct PlayerHealthDropEvent {
    std::int32_t serverTick = -1;
    std::uint16_t entityIndex = 0;
    std::int32_t drop = 0;
  };
  struct PlayerHealthTrack {
    std::int32_t health = -1;
    std::int32_t lifeState = -1;
  };
  std::vector<PlayerHealthDropEvent> playerHealthDrops;
  std::vector<PlayerHealthDropEvent> playerHealthGains;
  std::array<PlayerHealthTrack, 35> playerHealthTracks{};
  std::int32_t playerHealthClassId = -2;
  std::int32_t playerHealthHpPropIdx = -1;
  std::int32_t playerHealthLsPropIdx = -1;
  std::vector<EntityHistoryEvent> entityHistoryEvents;
  std::vector<EntityHistoryCheckpoint> entityHistoryCheckpoints;
  std::vector<EntityHistoryPacket> entityHistoryPackets;
  std::size_t entityHistoryDroppedPackets = 0;
  std::size_t entityHistoryDeltaBaseMisses = 0;
  // T-28: the highest packet tick the entity stream ever recorded, independent of
  // how much of that stream is still retained. A query for a tick above this one
  // cannot come from the requested tick at all: the newest state the demo carries
  // IS this tick. Without this the live branch replayed zero packets, wrote
  // resolvedTick = tick anyway and returned Available, i.e. it reported freshness
  // it did not have (offsetAge pinned at 0 no matter how far past the end the
  // request was). -1 means "no packet seen yet" and disables the check.
  std::int32_t entityHistoryLastTick = -1;
  bool entityHistoryHasGap = false;
  std::int32_t entityHistoryGapTick = 0;
  std::vector<EntityHistoryCheckpoint> entityHistoryArchive;
  std::vector<ArchivedEntityHistory> archivedEntityHistory;
  std::shared_ptr<ArchivedEntityStateCache> archivedEntityStateCache;
  std::size_t entityArchiveDiskWrites = 0;
  std::size_t entityArchiveDiskFallbacks = 0;
  // D-29: per-entity dual-slot instance baselines.
  //
  // This is a DIFFERENT mechanism from instanceBaselines below, which is the
  // class-keyed `instancebaseline` string table. Source keeps two baseline slots
  // per entity index and toggles between them:
  //   [DA] tf-demo-parser demo/parser/state.rs:44  `instance_baselines: [Baseline; 2]`
  //   [S]  engine/baseclientstate.cpp:1633-1697    Get/Set/CopyEntityBaseline
  // The svc_PacketEntities header carries a 1-bit baseline index naming the slot
  // the packet's EnterPVS deltas are based on ([S] common/netmessages.cpp:1657
  // writes it, :1687 reads it; engine/sv_ents_write.cpp:938). When the
  // updateBaseline bit is 1, the client copies the used slot into the other one
  // and merges each Enter entity's full state into it ([S]
  // engine/cl_ents_parse.cpp:645 and :389; [DA] state.rs:288-317). The result is
  // the client's baseline for the following delta packets; the server flips its
  // own used slot once the CLC_BaselineAck arrives ([S]
  // engine/baseclient.cpp:998-1003, flip at :1001).
  //
  // Stored through shared_ptr so a slot copy (one per baseline-update packet) is
  // a pointer copy; only the entities Entering in that packet are deep-copied.
  // A null entry means "the class baseline is used instead", matching
  // cl_ents_parse.cpp:354-370. The slot's tick is the packet tick at which that
  // slot was written, and is the tick the D-29 history-gap fallback reports.
  std::vector<std::shared_ptr<const EntityState>> entityBaselineSlots[2];
  std::int32_t entityBaselineSlotTick[2] = {-1, -1};
  std::size_t entityBaselineUpdatePackets = 0;   // packets that carried updateBaseline=1
  std::size_t entityBaselineSlotCopies = 0;      // slots successfully written
  std::size_t entityBaselineEnterWrites = 0;     // Enter entities merged into a slot
  std::size_t entityBaselineSkippedIncomplete = 0;  // updateBaseline packet that did not decode
  std::size_t entityBaselineEnterAvailable = 0;  // delta Enters whose baseline slot matched
  std::size_t entityBaselineEnterMisses = 0;     // delta Enters with no matching slot
  std::size_t entityBaselineEnterFallbacks = 0;  // such Enters decoded from the slot
  std::size_t entityBaselineEnterFallbackMisses = 0;  // gap and no slot either
  // D-29: how many times the history became unusable (false -> true). The
  // end-of-scan boolean cannot show a mid-recording gap that a later full packet
  // repaired, so this counts the transitions the repair clears.
  std::size_t entityHistoryGapEvents = 0;
  // `entityHistoryDroppedPackets` counts two different things: packets the live
  // window gave up because it had accumulated maxEvents updates, and packets
  // dropped because a delta arrived with no base. Reading them as one number hid
  // whether a change to the flush rule moved either of them, so the flush share is
  // counted separately and the gap share stays derived (dropped - flushes).
  std::size_t entityHistoryFlushes = 0;
  EntityHistoryLimits entityHistoryLimits{};
  // T53 additive retention. Written by readPacketEntities at the point the
  // packet is decoded; read by queryProjectileTracksAtTick and the analysis
  // layer. Independent of entityHistory* above, which keeps its own semantics.
  std::vector<ProjectileTrackSample> projectileTrackSamples;
  ProjectileTrackLimits projectileTrackLimits{};
  std::size_t projectileTrackSamplesDropped = 0;
  std::size_t projectileTrackPacketsScanned = 0;
  // Per-slot lifetime counter, bumped on every Enter and Delete so that
  // (entityIndex, generation) identifies one entity lifetime. See the note on
  // ProjectileTrackSample::generation for why an index alone is not an identity.
  std::vector<std::uint32_t> projectileTrackSlotGeneration;
  std::size_t projectileTrackSeriesStarted = 0;
  // T6.7: 10-bit entity serial per slot (0xffff = unset) to detect slot reuse on EnterPVS.
  std::vector<std::uint16_t> entitySerialByIndex;
  // Built on first use and reused for the whole recording. See the note in
  // appendProjectileTrackSamples -- resolving the class name per entity per packet
  // was 727k string comparisons per packet.
  std::vector<std::uint8_t> projectileTrackClassMask;
  std::vector<DecodedBaselineCacheEntry> decodedBaselineCache;
  // Model precache indices seen on projectile entities, including those deleted
  // before the scan ends. The world pass binds each live entity's current index.
  std::unordered_set<std::uint16_t> projectileModelIndices;
  // Sparse changes per slot. A zero model closes the visible lifetime.
  std::map<std::uint16_t, std::vector<ProjectileModelSample>> projectileModels;
  std::size_t projectileModelRows = 0;
  std::int32_t projectileModelLimitTick = -1;
  bool captureProjectileModels = false;
  bool capturePlayerVisibility = false;
  bool captureRenderTrack = false;
  std::map<std::uint16_t, std::vector<RenderTrackSample>> renderTrack;
  std::size_t renderTrackRows = 0;
  std::int32_t renderTrackLimitTick = -1;
  std::int32_t renderTrackLastTick = -1;
  bool renderTrackOrdered = true;
  bool capturePlayerStance = false;
  std::map<std::uint16_t, std::vector<PlayerStanceSample>> playerStance;
  std::size_t playerStanceRows = 0;
  std::int32_t playerStanceLimitTick = -1;
  bool captureViewModelSequences = false;
  bool analysisOnlyMode = false;
  std::map<std::uint16_t, std::vector<ViewModelSequenceSample>> viewModelSequences;
  std::size_t viewModelSequenceRows = 0;
  std::int32_t viewModelSequenceLimitTick = -1;
  std::map<std::uint16_t, std::vector<PlayerVisibilitySample>> playerVisibility;
  std::size_t playerVisibilityRows = 0;
  std::int32_t playerVisibilityLimitTick = -1;
  // Filled only when projectileTrackLimits.measureAppendCost is true. Real
  // elapsed time, because the rule it is held to is stated in milliseconds.
  std::vector<double> projectileTrackAppendMillis;
  // The entity count of each measured packet, index-aligned with the times above.
  // Without it the worst append is a number with no cause: "2.2 ms on packet
  // 59353" says nothing, while "2.2 ms on the packet that walked 812 live
  // entities against a median of 20" names it. Recorded only when measuring, so
  // a product run pays nothing for it.
  std::vector<std::uint32_t> projectileTrackAppendEntities;
  // 1 for a packet whose append made the samples vector GROW, 0 otherwise,
  // index-aligned with the times above.
  //
  // This column exists because the two obvious explanations for a 300x tail were
  // both wrong. It is not the host: the worst packet is at the SAME index in every
  // run (59353), which a preemption story cannot produce. It is not the walk: the
  // worst packet is not the one with the most entities. A push_back past capacity
  // copies every retained row, and it lands on a handful of specific packets, so
  // if the tail is algorithmic it is here.
  std::vector<std::uint32_t> projectileTrackAppendGrew;
  // N12-C additive camera retention. Appended by readPacketEntities at the point
  // the packet decodes completely, stamped by scanKnownDemoMessages where the
  // packet's final tick is written, read by queryCameraTickSample. Independent of
  // the entityHistory* fields above, which keep their own semantics.
  std::vector<CameraTickSample> cameraTickSamples;
  CameraTrackLimits cameraTrackLimits{};
  std::size_t cameraRows = 0;                 // rows ever appended (may exceed size() after eviction)
  std::size_t cameraRowsDropped = 0;          // evicted because maxSamples was reached
  std::size_t cameraRowsNoTick = 0;           // data packet whose final server tick is unknown
  std::size_t cameraRowsIncompletePacket = 0; // svc_PacketEntities present, packet did not decode
  std::size_t cameraRowsNoTarget = 0;         // no view target, or its slot holds no entity
  std::size_t cameraRowTickMismatch = 0;      // captured packet tick != the packet's final tick
  // A row's identity is the (entityIndex, slot generation) pair the packet ENDS
  // with. When svc_SetView ran after svc_PacketEntities the capture still
  // describes the OLD target, so the row is rebuilt at the stamp point from the
  // packet's final state instead of being discarded: discarding would punch
  // holes in exactly the ticks where the camera moved. cameraIdentityMismatch
  // counts the rows that needed that rebuild, cameraIdentityRebuilt the ones it
  // produced; the difference is the ticks the track could not describe.
  std::size_t cameraIdentityMismatch = 0;
  std::size_t cameraIdentityRebuilt = 0;
  std::int32_t cameraFirstNoTargetTick = -1;  // tick of the first cameraRowsNoTarget row
  std::size_t cameraDuplicateTickRows = 0;    // row whose tick equals the previous row's
  // Packet-internal order of svc_SetView against svc_PacketEntities, which decides
  // whether the target read at capture time is the target that applies to this
  // packet's row. Counted, not assumed: the ordering is a property of the wire
  // this layer does not control, and on this corpus it was not measured before
  // this round.
  std::size_t cameraPacketsWithSetView = 0;
  std::size_t cameraPacketsSetViewBeforeEntities = 0;
  std::size_t cameraPacketsSetViewAfterEntities = 0;
  // One packet's worth of scratch, carried between readPacketEntities (capture,
  // demo_header_entity.cpp) and scanKnownDemoMessages (stamp, demo_header.cpp).
  // Those are different translation units, so it lives here rather than on the
  // stack. Reset at the top of every message stream by
  // resetCameraCaptureForPacket.
  bool cameraCaptureSeen = false;      // this packet carried an svc_PacketEntities
  bool cameraCaptureComplete = false;  // ... and readPacketEntities reached its end
  bool cameraCaptureValid = false;     // ... and the capture built a row
  CameraTickSample cameraCaptureSample{};
  std::int32_t cameraCapturePacketTick = -1;  // tick readPacketEntities was given
  // CA-02a: change-only placement retention for the interpolation view. Written by
  // appendEntityTransformSamples at the same point as the two tracks above, read by
  // entity_transform_track.h and the probe. The PVS dormancy signal itself lives in
  // DemoNetworkSummary::entityDormant (CA-01); the readPacketEntities hooks below
  // delegate to the CA-01 residency functions instead of keeping a second copy.
  std::vector<EntityTransformSample> entityTransformSamples;
  EntityTransformLimits entityTransformLimits{};
  std::vector<std::uint32_t> entityTransformSlotSample;      // 2048: row index, 0xffffffff = none
  std::vector<std::uint32_t> entityTransformSlotGeneration;  // 2048: generation the cache describes
  std::vector<std::uint16_t> entityTransformSlotFlags;       // 2048: kEntityTransformSlotClassified etc.
  std::vector<std::uint16_t> entityTransformClassMask;       // class id -> kEntityTransformPlayerClass
  std::vector<double> entityTransformAppendMillis;           // only when measureAppendCost
  std::vector<std::uint32_t> entityTransformAppendEntities;  // only when measureAppendCost
  std::size_t entityTransformRowsDropped = 0;  // 1 when the cap stopped the capture, not a row count
  std::size_t entityTransformPacketsScanned = 0;
  std::size_t entityTransformSlotsWalked = 0;
  std::size_t entityTransformSlotsSkipped = 0;
  std::size_t entityTransformRowsUnchanged = 0;
  std::size_t entityTransformRowsStrideSkipped = 0;
  std::size_t entityTransformLifetimesNotDrawable = 0;
  bool entityTransformCaptureStopped = false;
  std::int32_t entityTransformFirstTick = -1;
  std::int32_t entityTransformLastTick = -1;
  // D84-3/X1: the travelled-distance retention for the tick-pure animation phase. Written
  // by appendTravelledSamples at the same point as the three tracks above, read by
  // queryTravelledAt from main.cpp. The limits are configuration and survive the reset in
  // demo_header.cpp for the same reason the other three do.
  TravelledTrackLimits travelledTrackLimits{};
  std::vector<TravelledSeries> travelledSeries;  // 2048: one series per entity slot
  std::vector<std::uint8_t> travelledClassMask;  // class id -> 1 when a D-26 skinned class
  std::size_t travelledTrackRows = 0;
  std::size_t travelledRowsDropped = 0;  // 1 when the cap stopped the capture, not a row count
  std::size_t travelledTrackPacketsScanned = 0;
  std::size_t travelledTrackSlotsWalked = 0;
  std::size_t travelledTrackSlotsSkipped = 0;
  std::size_t travelledTrackResets = 0;
  bool travelledTrackCaptureStopped = false;
  std::int32_t travelledTrackFirstTick = -1;
  std::int32_t travelledTrackLastTick = -1;
  // NAMED, not a bool: a feature that disables itself must say why in one string the
  // probe can print, so "no rows" is never ambiguous between "not armed" and "overflowed".
  const char* travelledTrackRejectReason = nullptr;
  bool serverInfoHltv = false;
  bool serverInfoDedicated = false;
  bool serverInfoReplayBit = false;
  std::int32_t serverInfoPlayerSlot = -1;
  std::uint32_t serverInfoMaxClients = 0;
  std::size_t entityOriginStateCount = 0;
  std::size_t entityHealthStateCount = 0;
  std::size_t entityTeamStateCount = 0;
  std::size_t entityClassStateCount = 0;
  std::size_t entityWeaponStateCount = 0;
  std::size_t entityObserverStateCount = 0;
  std::size_t gameEventListCount = 0;
  std::size_t gameEventDefinitionCount = 0;
  std::size_t gameEventCount = 0;
  std::size_t gameEventPayloadBits = 0;
  // svc_GameEventList payload, last list wins (the reference parser replaces the
  // table too). Lookup is by position in this vector.
  std::vector<GameEventDefinition> gameEventDefinitions;
  std::size_t gameEventDefinitionsParsed = 0;
  // Decoded events in wire order. Kept only when the event was structurally
  // valid: an unknown id or a value-count mismatch is counted below and NOT
  // turned into an empty event.
  std::vector<DemoGameEvent> gameEvents;
  std::size_t gameEventDecoded = 0;
  std::size_t gameEventDecodeFailures = 0;
  std::size_t gameEventUnknownId = 0;
  std::size_t userMessageCount = 0;
  std::size_t userMessagePayloadBits = 0;
  std::size_t prefetchCount = 0;
  std::size_t stringCommandCount = 0;
  std::size_t fixAngleCount = 0;
  std::size_t getCvarValueCount = 0;
  std::size_t entityMessageCount = 0;
  std::size_t entityMessagePayloadBits = 0;
  std::size_t sendTableCount = 0;
  std::size_t sendTablePayloadBits = 0;
  std::size_t dataTablePacketCount = 0;
  std::size_t dataTableDefinitionCount = 0;
  std::size_t dataTablePropCount = 0;
  std::size_t dataTableFlattenedPropCount = 0;
  std::size_t dataTableServerClassCount = 0;
  std::vector<std::string> dataTableNames;
  std::vector<std::string> dataTableServerClassNames;
  std::vector<SendTableSchema> sendTableSchemas;
  std::vector<ServerClassSchema> serverClassSchemas;
  std::vector<std::size_t> sendTableIndexByClass;
  int networkProtocol = 0;
  std::size_t stringTableCount = 0;
  // Largest user-data byte length seen on any string-table entry. The wire
  // field is 14 or 16 bits wide and the local Rust reference imposes NO upper
  // bound (work/_refs_demostf/src/demo/message/stringtable.rs, read_table_entry:
  // read the length, then skip length*8 bits). This decoder used to reject
  // anything over 1024, which turned legal data -- instancebaseline entry 3 of
  // koth_bagel_rc13 is 7669 bytes -- into a malformed packet. Recording the
  // observed maximum makes "the old cap was wrong" a checkable reading.
  std::size_t stringTableUserDataMaxBytes = 0;
  std::vector<std::uint32_t> unknownMessageTypes;
  // Per-type svc_/net_ message histogram over the whole demo. The message loop
  // has to abandon a packet when it meets a type it cannot skip (the length is
  // type-specific), so any type that appears in the histogram with a non-zero
  // count is a type whose decoder MUST exist. This turns "did we implement the
  // whole protocol?" from a guess into a reading: compare the non-zero entries
  // against the handled type list, and the set of types that are decoded but
  // never appear is the set that is untested by this corpus.
  static constexpr std::size_t kMessageTypeHistogramSize = 64;
  std::size_t messageTypeCounts[kMessageTypeHistogramSize] = {};
  std::vector<std::string> stringTableNames;
  std::unordered_map<std::uint16_t, std::string> soundPrecache;
  // modelprecache maps an entity's m_nModelIndex to its model path. Source demos
  // do not send that path as an entity string property: the path lives in this
  // table and the entity carries only the index. Without the table every
  // AssetReference has an index and no path, ModelLoader::buildRenderRequests
  // drops all of them (its first statement is `if (!hasModelPath) continue`),
  // and no entity model resolves -- which is exactly why entity_model_probe
  // reported requests=0 out of 673 references on a real demo.
  std::unordered_map<std::uint16_t, std::string> modelPrecache;
  std::size_t modelPrecacheDecodeFailures = 0;
  std::size_t modelPrecacheUpdateCount = 0;
  std::uint32_t modelPrecacheTableId = 0xffffffffu;
  std::uint32_t modelPrecacheMaxEntries = 0;
  std::uint32_t modelPrecacheFixedBits = 0;
  bool modelPrecacheCompressed = false;
  std::unordered_map<std::uint32_t, std::string> stringTableById;
  std::unordered_map<std::uint32_t, std::uint32_t> stringTableMaxEntries;
  std::size_t soundPrecacheDecodeFailures = 0;
  std::uint32_t soundPrecacheTableId = 0xffffffffu;
  std::uint32_t soundPrecacheMaxEntries = 0;
  std::uint32_t soundPrecacheFixedBits = 0;
  bool soundPrecacheCompressed = false;
  std::size_t soundPrecacheUpdateCount = 0;
  std::uint32_t lastStringTableUpdateId = 0xffffffffu;
  std::uint32_t lastStringTableUpdateEntries = 0;
  std::uint32_t lastStringTableUpdateBits = 0;
  std::vector<std::uint32_t> stringTableUpdateIds;
  std::vector<std::uint32_t> stringTableUpdateEntries;
  std::unordered_map<std::uint16_t, std::vector<std::uint8_t>> instanceBaselines;
  // The `instancebaseline` table is created at signon with the classes the
  // server already knows, but a class whose first entity enters the PVS later
  // gets its baseline through svc_UpdateStringTable. Source creates it at that
  // moment with SV_EnsureInstanceBaseline (engine/sv_packedentities.cpp:63-98),
  // so the create/update split is an artifact of WHEN the class first appears,
  // not two different mechanisms. The decoder used to handle only the create
  // path; the update path therefore dropped baselines such as class 303
  // (CTFShotgunBuildingRescue) on pl_upward, and the EnterPVS that referenced
  // them decoded with no origin/parent. These fields let the update branch find
  // the table and reuse the same entry walker.
  std::uint32_t instanceBaselineTableId = 0xffffffffu;
  std::uint32_t instanceBaselineMaxEntries = 0;
  bool instanceBaselineFixedUserData = false;
  std::uint32_t instanceBaselineFixedUserDataBits = 0;
  std::size_t instanceBaselineUpdateCount = 0;
  std::size_t instanceBaselineEntryCount = 0;
  std::size_t instanceBaselineDecodeFailures = 0;
  std::size_t instanceBaselineCompressedCount = 0;
  std::uint32_t instanceBaselineMagic = 0;
  std::uint32_t instanceBaselineCompressedBytes = 0;
  std::uint32_t instanceBaselineDecompressedBytes = 0;
  std::size_t instanceBaselineAppliedCount = 0;
  std::size_t instanceBaselineLookupMisses = 0;
  std::int32_t firstInstanceBaselineLookupClassId = -1;
  std::size_t instanceBaselineTableClassHits = 0;
  std::size_t instanceBaselineApplyFailures = 0;
  std::int32_t firstInstanceBaselineClassId = -1;
  bool firstInstanceBaselineLookupHasTable = false;
  bool firstInstanceBaselineLookupHasEntry = false;
  bool firstInstanceBaselineLookupApplied = false;
  std::size_t instanceBaselineClassTextCount = 0;
  std::size_t instanceBaselineClassParseFailures = 0;
  bool sourceTv = false;
  std::string serverName;
  std::string serverMap;
  // "userinfo" string table (player identity). See DemoUserInfoEntry for why the
  // name lives here and not in an svc_ message.
  std::vector<DemoUserInfoEntry> userInfos;
  std::vector<DemoUserInfoSample> userInfoSamples;
  std::uint32_t userInfoTableId = 0xffffffffu;
  std::uint32_t userInfoMaxEntries = 0;
  std::uint32_t userInfoFixedUserDataBits = 0;
  bool userInfoFixedUserData = false;
  std::size_t userInfoCreateCount = 0;
  std::size_t userInfoUpdateCount = 0;
  std::size_t userInfoEntryCount = 0;
  std::size_t userInfoDecodeFailures = 0;
  // Entry carried no user data at all (only text). Not a decode failure -- it is
  // the shape a table takes before the server fills it in -- but it must be a
  // reading, because "0 names" and "no user data anywhere" are different bugs.
  std::size_t userInfoMissingUserDataCount = 0;
  // User data present, but no candidate layout satisfied every invariant.
  std::size_t userInfoUnparsedCount = 0;
  std::size_t userInfoEmptyNameCount = 0;
  std::size_t userInfoTextSlotMismatchCount = 0;
  std::size_t userInfoTableResetCount = 0;
  std::uint32_t userInfoMaxUserDataBits = 0;
  // Bit set of the layouts that ever satisfied every invariant (bit 0 = the
  // unversioned player_info_t, bit 1 = the versioned one). A demo that reports
  // two layouts is a demo whose tables changed shape mid-recording.
  std::uint32_t userInfoLayoutMask = 0;

  // Transient scan caches (never serialized into playback-cache).
  struct EntitySlotPropCache {
    const SendTableSchema* table = nullptr;
    std::size_t expectedSize = 0;
    bool seededFromBaseline = false;
    std::vector<EntityPropertyValue*> props;
  };
  struct PlayerTeamClassSample {
    std::int32_t tick = 0;
    std::int32_t team = -1;
    std::int32_t playerClass = -1;
  };
  std::vector<EntitySlotPropCache> entitySlotPropCaches;
  std::unordered_map<std::uint16_t, std::vector<PlayerTeamClassSample>> playerTeamClassHistory;
  std::vector<std::vector<EntityPropChange>> entityPropChangePool;
  std::vector<std::shared_ptr<const EntityState>> entityCowStates;
  std::vector<std::uint8_t> entityCowDirty;
  std::vector<std::uint16_t> activeProjectileSlots;
  std::vector<std::uint8_t> activeProjectilePresent;
  std::vector<std::uint16_t> activeSkinnedSlots;
  std::vector<std::uint8_t> activeSkinnedPresent;
  std::vector<std::uint8_t> renderTrackHasSlot;
  std::vector<std::vector<RenderTrackSample>*> renderTrackPtrs;
  std::vector<std::uint8_t> renderTrackAmbiguousSlot;
  std::vector<std::uint8_t> projectileModelsHasSlot;
  std::vector<std::uint8_t> viewModelSeqHasSlot;
  std::vector<std::uint8_t> viewModelClassMask;
  std::vector<std::uint8_t> playerClassMask;
  std::vector<std::pair<std::shared_ptr<const EntityState>, std::vector<std::uint8_t>>> lastArchivedSlotBlobs;
};
struct ProgressiveScanCursor {
  std::size_t nextEntryIndex = 0;
  std::size_t phase1EndEntryIndex = 0;
  std::uint32_t dataPacketsScanned = 0;
  bool phase1Complete = false;
  bool fullComplete = false;
};

bool scanKnownDemoMessages(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, const std::function<bool(unsigned)>& progress = {});
bool scanKnownDemoMessagesPhase1(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, ProgressiveScanCursor& cursor,
    std::uint32_t maxDataPackets = 32u, const std::function<bool(unsigned)>& progress = {});
bool scanKnownDemoMessagesPhase2(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, ProgressiveScanCursor& cursor,
    const std::function<bool(unsigned)>& progress = {});
void finalizeDemoNetworkSummary(DemoNetworkSummary& summary);

// Resolve the player identity that was current for `entryIndex` (client slot) at
// `tick`. Returns false when the demo carries no userinfo entry for that slot,
// or only observations recorded after the tick. `out.name` is UTF-8 exactly as
// the server sent it. The lookup is a pure function of (summary, tick): a seek
// backwards returns the same name that scanning forwards to that tick would,
// which is the property the HUD's "NAME ?" placeholder needs.
bool findUserInfoAtTick(const DemoNetworkSummary& summary, std::int32_t tick, std::uint32_t entryIndex, DemoUserInfoEntry& out);

// Every slot's identity as of `tick`, ordered by entryIndex. Slots with no
// observation at or before the tick are omitted rather than reported empty --
// "this player was not in the demo yet" is not "this player has no name".
std::vector<DemoUserInfoEntry> userInfosAtTick(const DemoNetworkSummary& summary, std::int32_t tick);

// The tick that a playback-relative timeline is measured from: the tick of the
// first recorded packet (dem_packet, command 2).
//
// WHY NOT THE FIRST COMMAND 1 OR 2 ENTRY
//   A demo opens with a signon block whose tick field holds the server's
//   absolute tick at connect, while the recorded packets carry the demo's own
//   counter, which starts near zero. Measured on
//   autorecord_2026-07-02_13-26-46.dem: the four signon entries carry
//   29368/29438/29456/29488 and every one of the 38554 packet entries carries
//   0..39122. Taking the first command 1 or 2 entry as the origin therefore puts
//   the entire recording *below* the origin, and `max(0, tick - origin)` folds
//   5555 of 5563 sound events onto relative tick 0 -- a batch flush on the first
//   frame. Against the packet-derived origin the same census folds 2.
//
// `found` is false when the demo carries no packet entry at all. That case is
// reported rather than defaulted: a caller that silently used tick 0 would place
// every event at its absolute tick and never play anything, which looks exactly
// like "this recording has no sounds".
std::int32_t firstRecordedPacketTick(const DemoIndex& index, bool& found);

// The tick rate the recording runs at: the header's own ticks/playbackTime when
// both are present, clamped to the range a real server uses, and TF2's 66.666...
// when the header cannot supply one. Measured on autorecord_2026-07-02: 66.7.
//
// Declared here rather than left inline in each caller because four callers
// already had their own copy (main.cpp, the census probe, the content-map probe,
// and the corpus scan) and a fifth was about to be written; the delay fold
// `applySoundDelayTicks` is tickRate-sensitive, so two copies that disagree put
// the same event on different ticks.
double demoTickRate(const DemoHeader& header);

bool buildAssetReferenceList(DemoNetworkSummary& summary, std::vector<AssetReference>& references);
bool findEntitySnapshotAtOrBeforeTick(const DemoNetworkSummary& summary, std::int32_t tick,
                                      std::vector<EntityState>& states);
// `resolvedTick`, when non-null, receives the tick of the snapshot the answer
// actually came from: `tick` itself when the live window replayed it exactly,
// otherwise the archived checkpoint the answer fell back to. Without it a caller
// can see *that* it got a Checkpoint but not *how old* that checkpoint is, which
// is the whole question this retention policy has to answer.
EntitySnapshotQueryStatus queryEntitySnapshotAtOrBeforeTick(
    const DemoNetworkSummary& summary, std::int32_t tick, std::vector<EntityState>& states,
    std::int32_t* resolvedTick = nullptr,
    std::vector<std::uint8_t>* dormantByIndex = nullptr);
// A caller reusing its output may supply the previous Checkpoint tick
// and every slot it edited. Only disk-backed checkpoints use this hint.
EntitySnapshotQueryStatus queryEntitySnapshotAtOrBeforeTick(
    const DemoNetworkSummary& summary, std::int32_t tick, std::vector<EntityState>& states,
    std::int32_t* resolvedTick, std::vector<std::uint8_t>* dormantByIndex,
    std::int32_t previousCheckpointTick, const std::vector<std::size_t>* editedSlots);
// CA-01: PVS residency edge hooks called from readPacketEntities on
// Leave/Enter/Preserve/Delete (engine/baseclientstate.cpp:243-275,
// cl_ents_parse.cpp:530-535).
void markEntityDormantResident(DemoNetworkSummary& summary, std::int32_t entityIndex);
void markEntityDormantDeparted(DemoNetworkSummary& summary, std::int32_t entityIndex);
void clearEntityDormantSlot(DemoNetworkSummary& summary, std::int32_t entityIndex);
// CA-01: enable/disable the dormancy write path before a scan. Disabled keeps
// the decoder byte-identical to 054fb628 (no Leave event, no bitmap/counters).
void setEntityDormantEnabled(DemoNetworkSummary& summary, bool enabled);
void appendEntityHistoryPacket(DemoNetworkSummary& summary, std::int32_t tick, bool isDelta,
                               std::int32_t deltaFrom, std::vector<EntityHistoryEvent> events);

// T53: the additive per-tick projectile query. Returns only rows for the exact
// tick asked for -- there is no at-or-before fallback, on purpose: a fallback is
// what silently turned a 75-tick flight into one frozen sample, and a caller
// that wants a nearest answer should say so explicitly. An empty result means
// "no projectile was observed at this tick", which is a real state (nothing
// alive, or the tick is outside the retained rows) and is counted by the caller
// rather than filled in.
std::vector<ProjectileTrackSample> queryProjectileTracksAtTick(
    const DemoNetworkSummary& summary, std::int32_t tick);

// Rows in [firstTick, lastTick], inclusive. Used by a consumer that wants the
// whole retained window for one entity, and by the gate to prove the retention
// spans what it claims.
std::vector<ProjectileTrackSample> queryProjectileTracksInRange(
    const DemoNetworkSummary& summary, std::int32_t firstTick, std::int32_t lastTick);

// One call per decoded packet, from readPacketEntities. Walks the live entity
// table rather than the packet's update list on purpose: a projectile that did
// not change on this packet still EXISTS at this tick, and a trail built only
// from changed entities would have gaps exactly where the projectile was
// briefly not updated. Its stored origin is the last one written, which is the
// position the entity holds at this tick.
void appendProjectileTrackSamples(DemoNetworkSummary& summary, std::int32_t tick);

// The invariant both queries' binary searches rest on: `tick` is non-decreasing
// across projectileTrackSamples, because rows are appended once per packet and
// packets arrive in non-decreasing server-tick order. Exposed because it is easy
// to break without noticing (an append reordering, a replay path, a merge) and a
// broken order turns both queries into wrong answers rather than slow ones.
// Reports the index of the first inversion when it fails.
bool projectileTrackTickOrderingHolds(const DemoNetworkSummary& summary,
                                      std::size_t* firstInversion = nullptr);

// Outcome of decoding one demo message stream (the payload of a dem_signon or
// dem_packet entry: a sequence of 6-bit-typed net messages).
struct DemoMessageStreamResult {
  std::size_t messagesDecoded = 0;  // messages whose decoder returned true
  std::size_t bitsConsumed = 0;
  bool packetValid = true;
  bool decodedAny = false;
  bool hitUnknownType = false;
  std::uint32_t unknownType = 0;
  std::int32_t lastNetworkTick = -1;
  // T63-F1: the persistent server tick at the END of this packet's message
  // stream, and whether it is known at all. A packet before the first
  // svc_NetTick has no server tick; -1 + known=0 is that state, not a guess.
  std::int32_t finalNetworkTick = -1;
  bool finalNetworkTickKnown = false;
  bool sawNetTick = false;  // this packet itself carried svc_NetTick
  // N12-C: bit offset of the last svc_SetView / svc_PacketEntities inside this
  // packet, -1 when absent. Comparing the two answers "was the view target
  // updated before or after the entity update" for this packet -- see
  // cameraPacketsSetViewBeforeEntities.
  std::int64_t lastSetViewMessageBit = -1;
  std::int64_t lastPacketEntitiesMessageBit = -1;
};

// ---------------------------------------------------------------------------
// CA-02a: the entity transform track's API. Same shape as the two tracks above --
// a capture on the decode path, plus the PVS residency hooks the decoder already
// knows the transitions for.
// ---------------------------------------------------------------------------

// Called from readPacketEntities immediately after captureCameraTickSample, on
// exactly the packets that decoded completely. Walks the live entity table and
// retains a row per CHANGE (see EntityTransformSample).
void appendEntityTransformSamples(DemoNetworkSummary& summary, std::int32_t tick,
    const std::vector<EntityHistoryEvent>* packetEvents = nullptr);

// ---------------------------------------------------------------------------
// D84-3/X1: the travelled-distance track's API. Same placement, same condition as the
// three tracks above -- one append per completely decoded packet, in packet order, which
// is already tick-ordered. Not a fourth retention in the transform table: the row layout
// is different on purpose (8 B vs 48 B) and the consumer is the animation phase, not the
// interpolation view.
// ---------------------------------------------------------------------------

// Called from readPacketEntities immediately after appendEntityTransformSamples.
void appendTravelledSamples(DemoNetworkSummary& summary, std::int32_t tick);

// Exact-tick lookup with linear interpolation between rows. Returns false when the slot has
// no series or the caller's generation does not match the slot's current lifetime; the
// caller then keeps its legacy cycle rather than borrowing a stranger's distance. Before
// the first retained row the answer is 0, which is what "has not moved yet" means.
bool queryTravelledAt(const DemoNetworkSummary& summary, std::uint16_t slot,
                      std::uint32_t generation, std::int32_t tick, float* travelled);

// Retained bytes, for the probes and the budget report.
std::size_t travelledTrackRetainedBytes(const DemoNetworkSummary& summary);

// PVS residency. Resident = Preserve or Enter, departed = Leave, Delete clears the
// slot. Always maintained, retention switch or not: CA-01 reads the same signal and
// the writes are one byte per transition, cheaper than a second walk over history.
void markEntityTransformResident(DemoNetworkSummary& summary, std::int32_t entityIndex);
void markEntityTransformDeparted(DemoNetworkSummary& summary, std::int32_t entityIndex);
void clearEntityTransformSlot(DemoNetworkSummary& summary, std::int32_t entityIndex);
// ---------------------------------------------------------------------------
// N12-C: the camera tick track's API. Same shape as the projectile track above --
// a capture on the decode path, a stamp where the packet's tick becomes known, and
// an exact-tick query.
// ---------------------------------------------------------------------------

// Called from readPacketEntities once the packet has decoded COMPLETELY: the same
// return site, and the same condition, as appendProjectileTrackSamples. A packet
// that fails to decode returns before this, so a half-applied live table is never
// read as a row.
void captureCameraTickSample(DemoNetworkSummary& summary, std::int32_t packetTick);
const RenderTrackSample* queryRenderTrack(const DemoNetworkSummary& summary,
    std::uint16_t slot, std::int32_t tick, std::int32_t classId);

const PlayerStanceSample* queryPlayerStance(const DemoNetworkSummary& summary,
    std::uint16_t slot, std::int32_t snapshotTick, std::int32_t sceneTick);

// Clears the one-packet scratch; called at the top of decodeDemoMessageStream so
// the stamp can tell "this packet carried no svc_PacketEntities" (the live table
// still describes this tick) from "it carried one that did not complete" (it does
// not).
void resetCameraCaptureForPacket(DemoNetworkSummary& summary);

// Called from scanKnownDemoMessages at the point packetServerTicks[row] is written.
// Stamps the row with the packet's final tick, or counts why it cannot.
void stampCameraTickRow(DemoNetworkSummary& summary, const DemoMessageStreamResult& stream,
                        std::size_t row, bool tickKnown);

// What an exact-tick lookup found. hit is the only success signal: a miss carries
// the nearest retained ticks so a caller can report the distance, but sample stays
// null on purpose. There is deliberately no at-or-before fallback -- that fallback
// is the defect this retention exists to remove, and it lives in entityHistory
// where the measured age is 1707.8 ticks on average.
struct CameraTickQueryResult {
  bool hit = false;
  const CameraTickSample* sample = nullptr;
  std::int32_t previousTick = -1;  // nearest retained tick < tick, -1 when none
  std::int32_t nextTick = -1;      // nearest retained tick > tick, -1 when none
  // How many rows carry the sampled tick. A recording whose packets hold one
  // server tick across several playback rows appends several rows with the same
  // tick; this query returns the LAST of them, the one packet order puts latest.
  std::size_t rowsAtTick = 0;
};
CameraTickQueryResult queryCameraTickSample(const DemoNetworkSummary& summary, std::int32_t tick);

struct DemoCameraInterpolation {
  std::int32_t previousTick = -1;
  std::int32_t nextTick = -1;
  double fraction = 0.0;
  float eye[3] = {};
  float offsetZ = 0.0f;
  float angles[3] = {};
  const char* held = "missing";
};

DemoCameraInterpolation interpolateDemoCamera(const DemoNetworkSummary& summary,
    double serverTick, double entryTick, double tickRate, std::int32_t anchorTick = -1,
    bool smoothSpline = false);

// The invariant the query's binary search rests on: tick is non-decreasing across
// cameraTickSamples, because rows are appended in packet order. Exposed for the
// same reason projectileTrackTickOrderingHolds is -- it is easy to break without
// noticing, and a broken order yields wrong answers rather than slow ones.
bool cameraTickOrderingHolds(const DemoNetworkSummary& summary,
                             std::size_t* firstInversion = nullptr);

// Decodes a raw message stream exactly the way scanKnownDemoMessages does.
// Exists so tools/entity_message_fixture_probe.cpp can drive the decoders with
// synthetic wire bytes -- including message layouts that no local demo carries
// in isolation -- without fabricating a whole .dem file. `payloadBits` bounds
// the stream; bits inside the last retained byte stay readable, matching the
// byte-aligned entry lengths on the real path.
bool decodeDemoMessageStream(const std::vector<std::uint8_t>& payload,
                             std::size_t payloadBits,
                             std::int32_t entryTick,
                             std::int32_t initialNetworkTick,
                             DemoNetworkSummary& summary,
                             DemoMessageStreamResult& result,
                             std::uint32_t packetOrdinal = 0);
bool findTempEntityEventsInTickRange(const DemoNetworkSummary& summary, std::int32_t firstTick,
                                     std::int32_t lastTick, std::vector<TempEntityEvent>& events);
bool parseDemoCmdInfo(const std::uint8_t* bytes, std::size_t size, DemoViewSample& sample);
float demoBitAngleToDegrees(std::uint32_t raw, int width);
void demoViewForward(float pitchDegrees, float yawDegrees, float out[3]);
bool findObserverViewAtOrBeforeTick(const DemoNetworkSummary& summary, std::int32_t tick, DemoViewSample& sample);
bool findFixAngleViewAtOrBeforeTick(const DemoNetworkSummary& summary, std::int32_t tick, DemoViewSample& sample);
DemoRecordingClassification classifyDemoRecording(const DemoHeader& header, const DemoNetworkSummary& summary);
void applyTempEntityFields(TempEntityEvent& event);
bool projectileFromTempEntity(const TempEntityEvent& event, ProjectileTimelineEvent& timeline);

// Streams archived delta events for entity indices [1..maxEntityIndex]
// followed by the unflushed live tail without retaining decoded copies.
void forEachEntityHistoryEventInRange(
    const DemoNetworkSummary& summary,
    std::uint16_t maxEntityIndex,
    const std::function<void(const EntityHistoryEvent&)>& callback);

// Process-wide flag raised if background entity-archive spill WriteFile fails.
bool entityHistoryArchiveWriteFailed();
void resetEntityHistoryArchiveWriteFailed();

} // namespace tf2::native
