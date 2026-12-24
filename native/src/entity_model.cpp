#include "entity_model.h"
// normalizeModelPath: the shared path-comparison rule. entity_model.h does not
// pull this in because the rule is a model-loader concern, and only the one
// comparison below needs it.
#include "model_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace tf2::native {
namespace {

// Set by the most recent buildInstances call. See ResolverStats in the header.
ResolverStats g_resolverStats;

bool suffixMatch(const std::string& name, const char* suffix) {
  ++g_resolverStats.propertyComparisons;
  const auto length = std::strlen(suffix);
  if (name.size() == length && name == suffix) return true;
  if (name.size() > length && name.compare(name.size() - length, length, suffix) == 0) {
    return name[name.size() - length - 1] == '.';
  }
  return false;
}

// A7: the non-counting half of suffixMatch. The packed cache performs ONE
// traversal, so it cannot charge the legacy "one whole-map scan per suffix"
// unit per call; it reports the scan-equivalents the uncached path would have
// performed instead (legacyTransformScanCount). Keeping propertyComparisons in
// that unit is what lets entity-property-lookup-check.sh's pinned 19 -- and the
// 24 of its mutation -- remain meaningful readings rather than numbers to
// re-pin.
bool suffixEndsWith(const std::string& name, const char* suffix, std::size_t length) {
  if (name.size() < length) return false;
  // The length is supplied, so this does not re-run strlen per property.
  if (name.compare(name.size() - length, length, suffix, length) != 0) return false;
  return name.size() == length || name[name.size() - length - 1] == '.';
}

// Lower is better. A player carries its position twice: the copy the owning
// client receives (DT_TFLocalPlayerExclusive, full precision) and the quantized
// copy every other client receives (DT_TFNonLocalPlayerExclusive). Measured on
// bagel at server tick 129211 the two differ by ~4000 units -- the width of the
// map -- so picking "whichever the hash table yields first" is not a rounding
// detail, it is a teleport.
int exclusiveRank(const std::string& name) {
  if (name.find("LocalPlayerExclusive") != std::string::npos) return 0;
  if (name.find("NonLocalPlayerExclusive") != std::string::npos) return 2;
  return 1;
}

// Which of two equally-suffixed properties to use.
//
// Freshness first. Two slots can carry the same quantity while only one of them
// is still being written, and the one a later packet wrote is the one that
// describes the world now. Measured on the POV demo's entity 3 at server tick
// 53976: the Local slot was last written at 51596 and its value sits 2729 units
// from the camera the demo recorded, while the NonLocal slot was written at
// 53976 and sits 44 units from that camera. The rank rule below is exactly what
// prefers the stale one. On bagel the same rule is right -- Local written at
// 129277, NonLocal 73129 ticks stale -- which is why every count-based gate
// stayed green through both.
//
// Rank is the tie-break, not the decision, so a state that carries no packet
// ticks at all (a fixture, or any state built outside readEntityPropUpdates,
// where lastWriteTick is -1) is ordered exactly as it was before this rule
// existed. Equal ticks -- including two -1s -- therefore keep the old
// full-precision-Local-then-lexicographic order, and the choice stays a pure
// function of the state: no hash order, no wall clock.
bool preferCandidate(const std::string& name, std::int32_t lastWriteTick,
                     const std::string& bestName, std::int32_t bestTick) {
  if (lastWriteTick != bestTick) return lastWriteTick > bestTick;
  const int rank = exclusiveRank(name);
  const int bestRank = exclusiveRank(bestName);
  if (rank != bestRank) return rank < bestRank;
  return name < bestName;
}

const EntityPropertyValue* findProperty(const EntityState& state, const char* suffix,
                                        std::string* bestNameOut) {
  const std::size_t length = std::strlen(suffix);
  const char lastChar = length > 0 ? suffix[length - 1] : '\0';
  g_resolverStats.propertyComparisons += state.properties.size();
  const EntityPropertyValue* best = nullptr;
  const std::string* bestName = nullptr;
  for (const auto& [name, value] : state.properties) {
    const std::size_t nsz = name.size();
    if (nsz < length) continue;
    if (length > 0 && name[nsz - 1] != lastChar) continue;
    if (nsz > length && name[nsz - length - 1] != '.') continue;
    if (length > 0 && std::memcmp(name.data() + (nsz - length), suffix, length) != 0) continue;
    if (!best || preferCandidate(name, value.lastWriteTick, *bestName, best->lastWriteTick)) {
      best = &value;
      bestName = &name;
    }
  }
  if (bestName && bestNameOut) *bestNameOut = *bestName;
  return best;
}

const EntityPropertyValue* findProperty(const EntityState& state, const char* suffix) {
  return findProperty(state, suffix, nullptr);
}

// The winning VECTOR property for `base` under the same rule readVectorProperty
// applies. Exposed inside this translation unit because applyInterpolatedPose has
// to write exactly the slot extractTransform reads.
const EntityPropertyValue* findVectorProperty(const EntityState& state, const char* base,
                                              std::string* bestNameOut) {
  const std::size_t length = std::strlen(base);
  const char lastChar = length > 0 ? base[length - 1] : '\0';
  const EntityPropertyValue* best = nullptr;
  const std::string* bestName = nullptr;
  for (const auto& [name, value] : state.properties) {
    if (value.type != SendPropType::Vector && value.type != SendPropType::VectorXY) continue;
    const std::size_t nsz = name.size();
    if (nsz < length) continue;
    if (length > 0 && name[nsz - 1] != lastChar) continue;
    if (nsz > length && name[nsz - length - 1] != '.') continue;
    if (length > 0 && std::memcmp(name.data() + (nsz - length), base, length) != 0) continue;
    if (!best || preferCandidate(name, value.lastWriteTick, *bestName, best->lastWriteTick)) {
      best = &value;
      bestName = &name;
    }
  }
  if (bestName != nullptr && bestNameOut != nullptr) *bestNameOut = *bestName;
  return best;
}

// Reads a vector property by base name, filling in components that the vector's
// own encoding does not carry from the sibling scalar properties "<base>[i]".
//
// This is the P1 z defect: a player's m_vecOrigin is a VectorXY, so the wire
// format carries x and y only and the decoder leaves z at 0. The real z travels
// in a *separate* Float named "m_vecOrigin[2]" whose value lands in .x. Reading
// only the VectorXY's z therefore put every player on the ground plane at z = 0
// while every count-based check stayed green.
//
// The choice among duplicates is made deterministic (prefer the slot written at
// the later tick, then the full-precision Local variant, then the
// lexicographically smallest name) because EntityState::properties is an
// unordered_map and its iteration order is not specified.
bool readVectorProperty(const EntityState& state, const std::string& base, float out[3],
                        bool* complete) {
  if (complete) *complete = true;
  const EntityPropertyValue* best = findVectorProperty(state, base.c_str(), nullptr);
  if (!best) return false;
  const bool carriesZ = best->type == SendPropType::Vector;
  out[0] = best->x;
  out[1] = best->y;
  out[2] = carriesZ ? best->z : 0.0f;
  for (std::size_t component = carriesZ ? 3u : 2u; component < 3u; ++component) {
    const std::string scalar = base + "[" + std::to_string(component) + "]";
    const auto* value = findProperty(state, scalar.c_str());
    if (!value) {
      // The vector really is 2D and its z sibling is absent from this snapshot.
      // Zero is a guess, so say so rather than letting it pass as a reading.
      if (complete) *complete = false;
      continue;
    }
    out[component] = value->type == SendPropType::Int ? static_cast<float>(value->intValue) : value->x;
  }
  return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

bool isPlayerClassName(const std::string& className) {
  return className.find("TFPlayer") != std::string::npos || className.find("Player") != std::string::npos;
}

bool isViewModelPath(const std::string& path) {
  std::string lower = path;
  for (char& ch : lower) {
    if (ch == '\\') ch = '/';
    else if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  if (lower.find("/v_models/") != std::string::npos) return true;
  const auto slash = lower.find_last_of('/');
  const auto file = slash == std::string::npos ? lower : lower.substr(slash + 1);
  if (file.size() < 6 || file.compare(file.size() - 4, 4, ".mdl") != 0) return false;
  if (file.rfind("v_", 0) == 0) return true;
  if (file.rfind("c_", 0) == 0 && file.size() >= 9
      && file.compare(file.size() - 9, 9, "_arms.mdl") == 0) {
    return true;
  }
  return false;
}

// Source's CBaseHandle layout (source-sdk-2013, public/basehandle.h):
// NUM_ENT_ENTRY_BITS = 11, so the entity index is the low 11 bits and 2047 is
// the INVALID_EHANDLE_INDEX every field is initialized to. The serial number
// occupies the next 10 bits; see the header for why it is decoded but not
// validated here.
constexpr std::uint32_t kEntityHandleIndexBits = 11;
constexpr std::uint32_t kEntityHandleIndexMask = (1u << kEntityHandleIndexBits) - 1u;
constexpr std::uint32_t kInvalidEntityHandle = 0xFFFFFFFFu;
constexpr std::uint32_t kInvalidEntityIndex = kEntityHandleIndexMask;

// TF2 observer modes (source-sdk-2013, game/shared/observe_mode.h, shared by the
// server's CBasePlayer::m_iObserverMode and the client's camera logic):
//   0 none, 1 deathcam, 2 freezecam, 3 fixed, 4 in-eye, 5 chase, 6 roaming.
// Only in-eye and chase hang the camera on the target; the others move it by
// their own rules (deathcam/freezecam are scripted around the killer, fixed is
// the spectating player's own location, roaming is free movement).
constexpr std::int64_t kObserverModeInEye = 4;
constexpr std::int64_t kObserverModeChase = 5;

// [S] game/shared/shareddefs.h:260 "#define WEAPON_IS_ACTIVE 2". It is the whole
// draw admission test for a weapon whose owner is a player
// (game/client/c_basecombatweapon.cpp:416 and :443-447), which is exactly the
// case this join is asked about.
constexpr std::int64_t kWeaponStateActive = 2;

// [S] EF_NODRAW is 0x20 (const.h), read through CBaseEntity::IsEffectActive.
// The world pass reads the same bit off the same property the same way, so the
// two passes cannot disagree about what "hidden" means: main.cpp's map loop does
// readMapInt( state, "m_fEffects", 0 ) & 0x20.
constexpr std::int64_t kEffectNoDraw = 0x20;

// A ViewModel class is identified by NAME. See the header for why a pinned class
// id would be the wrong test.
bool isViewModelClassName(const std::string& className) {
  return className.find("ViewModel") != std::string::npos;
}

// The same leaf-suffix matcher the transform path uses, for the slots a ViewModel
// entity's animation state lives in. `found` is what separates "the slot is
// absent" from "the slot holds zero" -- for m_nSequence those are different
// states, and only one of them means the model should stand still.
std::int64_t readIntSlot(const EntityState& state, const char* suffix, bool& found) {
  const auto* value = findProperty(state, suffix);
  found = value != nullptr;
  if (value == nullptr) return 0;
  return value->type == SendPropType::Float
    ? static_cast<std::int64_t>(value->x) : value->intValue;
}

double readFloatSlot(const EntityState& state, const char* suffix, bool& found) {
  const auto* value = findProperty(state, suffix);
  found = value != nullptr;
  if (value == nullptr) return 0.0;
  return value->type == SendPropType::Float
    ? static_cast<double>(value->x) : static_cast<double>(value->intValue);
}

EntityPackedProperty packedProperty(const EntityPropertyValue& value) {
  EntityPackedProperty packed;
  packed.type = value.type;
  packed.intValue = value.intValue;
  packed.x = value.x;
  packed.y = value.y;
  packed.z = value.z;
  return packed;
}

bool eyeAnglesUsable(const EntityPackedFields& fields) {
  return fields.hasEyeAngles
      && (fields.eyeAngles.type == SendPropType::Vector
          || fields.eyeAngles.type == SendPropType::VectorXY)
      && std::isfinite(fields.eyeAngles.x) && std::isfinite(fields.eyeAngles.y)
      && std::isfinite(fields.eyeAngles.z);
}

bool splitAnglesUsable(const EntityPackedFields& fields) {
  return fields.hasEyePitch && fields.hasEyeYaw
      && std::isfinite(fields.eyePitch.x) && std::isfinite(fields.eyeYaw.x);
}

// The number of whole-property-map scans extractTransform would have issued for
// this state before the cache existed. Same branch shape as the old body, so
// the counter keeps one definition across the change.
std::size_t legacyTransformScanCount(const EntityPackedFields& fields) {
  std::size_t scans = 5u;  // origin, eye, team, skin, class
  if (fields.hasOriginVector && fields.originVector.type != SendPropType::Vector) {
    ++scans;  // m_vecOrigin[2] sibling
  }
  if (!eyeAnglesUsable(fields)) {
    scans += 2u;  // m_angEyeAngles[0], [1]
    if (!splitAnglesUsable(fields)) ++scans;  // m_angRotation
  }
  return scans;
}

} // namespace

// ---- CA-02c: the duplicate-slot rule as a named, callable rule ---------------
// entity_transform_track.cpp's row readers must select the same slot
// extractTransform selects, or the interpolation write-back can read the stale
// Local copy (a ~4000-unit teleport) or the wrong origin z. They were copies of
// this rule and one copy had already drifted, so the rule is published here (its
// one implementation) rather than copied a second time.
int propertyExclusiveRank(const std::string& name) { return exclusiveRank(name); }

bool preferPropertyCandidate(const std::string& name, std::int32_t lastWriteTick,
                             const std::string& bestName, std::int32_t bestTick) {
  return preferCandidate(name, lastWriteTick, bestName, bestTick);
}

const EntityPropertyValue* findPropertyCandidate(const EntityState& state, const char* suffix) {
  return findProperty(state, suffix);
}

const ResolverStats& lastResolverStats() { return g_resolverStats; }
void resetResolverStats() { g_resolverStats = ResolverStats{}; }

std::vector<PropertyCandidate> rankPropertyCandidates(const EntityState& state, const char* suffix) {
  const std::size_t length = std::strlen(suffix);
  const char lastChar = length > 0 ? suffix[length - 1] : '\0';
  g_resolverStats.propertyComparisons += state.properties.size();
  std::vector<PropertyCandidate> candidates;
  for (const auto& [name, value] : state.properties) {
    const std::size_t nsz = name.size();
    if (nsz < length) continue;
    if (length > 0 && name[nsz - 1] != lastChar) continue;
    if (nsz > length && name[nsz - length - 1] != '.') continue;
    if (length > 0 && std::memcmp(name.data() + (nsz - length), suffix, length) != 0) continue;
    candidates.push_back(PropertyCandidate{name, value.lastWriteTick});
  }
  if (candidates.size() > 1u) {
    std::sort(candidates.begin(), candidates.end(),
              [](const PropertyCandidate& left, const PropertyCandidate& right) {
                return preferCandidate(left.name, left.lastWriteTick, right.name, right.lastWriteTick);
              });
  }
  return candidates;
}

// A7: per-tick entity field packing (build/pack/transformFromFields).
void EntityFieldCache::build(const std::vector<EntityState>& states) {
  entries_.resize(states.size());
  for (std::size_t index = 0; index < states.size(); ++index) {
    entries_[index] = pack(states[index]);
  }
}

void EntityFieldCache::refreshInterpolated(const std::vector<EntityState>& states,
    const std::vector<std::uint8_t>& previous, const std::vector<std::uint8_t>& current,
    const std::array<std::uint8_t, 2048>* changedSlots) {
  if (entries_.size() != states.size()) {
    build(states);
    return;
  }
  for (std::size_t slot = 0; slot < states.size(); ++slot) {
    if ((slot < current.size() && current[slot] != 0)
        || (slot < previous.size() && previous[slot] != 0)
        || (changedSlots && slot < changedSlots->size() && (*changedSlots)[slot] != 0)) {
      entries_[slot] = pack(states[slot]);
    }
  }
}

void EntityFieldCache::clear() { entries_.clear(); }

ModelInstanceTransform EntityFieldCache::transform(std::size_t entityIndex) const {
  return transformFromFields(entries_[entityIndex]);
}

EntityPackedFields EntityFieldCache::pack(const EntityState& state,
                                         const EntityPropertyValue** eyeOffsetZ) {
  EntityPackedFields out;

  // Ranked winner for one suffix. `name`/`tick` point into the map node for the
  // duration of this pass, so a rank comparison is the same rule findProperty
  // applies, not a second opinion.
  struct Ranked {
    const EntityPropertyValue* value = nullptr;
    const std::string* name = nullptr;
    std::int32_t tick = 0;
    void consider(const std::string& candidateName, const EntityPropertyValue& candidateValue) {
      if (value == nullptr
          || preferCandidate(candidateName, candidateValue.lastWriteTick, *name, tick)) {
        value = &candidateValue;
        name = &candidateName;
        tick = candidateValue.lastWriteTick;
      }
    }
  };
  Ranked originVector, originZ, eyeAngles, eyePitch, eyeYaw, rotation, team, skin, playerClass;
  Ranked rotationAxes[3];
  Ranked viewOffsetZ;
  Ranked effects, renderMode, oldMoveParent, moveParent, activeWeapon;

  const auto asInt32 = [](const EntityPropertyValue& value) {
    return value.type == SendPropType::Float
      ? static_cast<std::int32_t>(value.x) : static_cast<std::int32_t>(value.intValue);
  };
  const auto asInt64 = [](const EntityPropertyValue& value) {
    return value.type == SendPropType::Float
      ? static_cast<std::int64_t>(value.x) : value.intValue;
  };
  const auto asFloat = [](const EntityPropertyValue& value) {
    return value.type == SendPropType::Float
      ? value.x : static_cast<float>(value.intValue);
  };

  for (const auto& entry : state.properties) {
    const std::string& name = entry.first;
    const EntityPropertyValue& value = entry.second;
    switch (name.empty() ? '\0' : name.back()) {
      case 'n':
        if (suffixEndsWith(name, "m_vecOrigin", 11)) {
          if (value.type == SendPropType::Vector || value.type == SendPropType::VectorXY) {
            originVector.consider(name, value);
          }
        } else if (suffixEndsWith(name, "m_angRotation", 13)) {
          rotation.consider(name, value);
        } else if (suffixEndsWith(name, "m_nSkin", 7)) {
          skin.consider(name, value);
        } else if (suffixEndsWith(name, "m_hActiveWeapon", 15)) {
          activeWeapon.consider(name, value);
        }
        break;
      case ']':
        if (suffixEndsWith(name, "m_vecOrigin[2]", 14)) {
          originZ.consider(name, value);
        } else if (suffixEndsWith(name, "m_angEyeAngles[0]", 17)) {
          eyePitch.consider(name, value);
        } else if (suffixEndsWith(name, "m_angEyeAngles[1]", 17)) {
          eyeYaw.consider(name, value);
        } else if (suffixEndsWith(name, "m_angRotation[0]", 16)) {
          rotationAxes[0].consider(name, value);
        } else if (suffixEndsWith(name, "m_angRotation[1]", 16)) {
          rotationAxes[1].consider(name, value);
        } else if (suffixEndsWith(name, "m_angRotation[2]", 16)) {
          rotationAxes[2].consider(name, value);
        } else if (eyeOffsetZ && suffixEndsWith(name, "m_vecViewOffset[2]",
                                                sizeof("m_vecViewOffset[2]") - 1)) {
          viewOffsetZ.consider(name, value);
        }
        break;
      case 's':
        if (suffixEndsWith(name, "m_angEyeAngles", 14)) {
          eyeAngles.consider(name, value);
        } else if (suffixEndsWith(name, "m_iClass", 8)) {
          playerClass.consider(name, value);
        } else if (suffixEndsWith(name, "m_fFlags", 8)) {
          out.hasFlags = true;
          out.flags = asInt32(value);
        } else if (suffixEndsWith(name, "m_fEffects", 10)) {
          effects.consider(name, value);
        }
        break;
      case 'e':
        if (suffixEndsWith(name, "m_flDucktime", 12)) {
          out.hasDucktime = true;
          out.ducktime = asFloat(value);
        } else if (suffixEndsWith(name, "m_lifeState", 11)) {
          out.hasLifeState = true;
          out.lifeState = asInt32(value);
          if (!out.hasSpectateLifeState) {
            out.hasSpectateLifeState = true;
            out.spectateLifeState = asInt64(value);
          }
        } else if (suffixEndsWith(name, "m_nSequence", 11)) {
          out.hasSequence = true;
          out.sequence = asInt32(value);
        } else if (suffixEndsWith(name, "m_flCycle", 9)) {
          out.hasCycle = true;
          out.cycle = asFloat(value);
        } else if (suffixEndsWith(name, "m_flPlaybackRate", 16)) {
          out.hasPlaybackRate = true;
          out.playbackRate = asFloat(value);
        } else if (suffixEndsWith(name, "m_nRenderMode", 13)) {
          renderMode.consider(name, value);
        }
        break;
      case 't':
        if (suffixEndsWith(name, "moveparent", 10)) {
          oldMoveParent.consider(name, value);
        } else if (suffixEndsWith(name, "m_hMoveParent", 13)) {
          moveParent.consider(name, value);
        }
        break;
      case 'm':
        if (suffixEndsWith(name, "m_iTeamNum", 10)) {
          team.consider(name, value);
          if (!out.hasSpectateTeam) {
            out.hasSpectateTeam = true;
            out.spectateTeam = asInt64(value);
          }
        }
        break;
      case 'd':
        if (suffixEndsWith(name, "m_bDucked", 9)) {
          out.hasDucked = true;
          out.ducked = asInt32(value) != 0;
        }
        break;
      case 'g':
        if (suffixEndsWith(name, "m_bDucking", 10)) {
          out.hasDucking = true;
          out.ducking = asInt32(value) != 0;
        }
        break;
      case 'h':
        if (suffixEndsWith(name, "m_iHealth", 9)) {
          out.hasHealth = true;
          out.health = asInt32(value);
          if (!out.hasSpectateHealth) {
            out.hasSpectateHealth = true;
            out.spectateHealth = asInt64(value);
          }
        }
        break;
      case 'x':
        if (value.type == SendPropType::Int) {
          if (!out.hasWorldModelIndex && suffixEndsWith(name, "m_iWorldModelIndex", 18)) {
            out.hasWorldModelIndex = true;
            out.worldModelIndex = value.intValue;
          } else if (!out.hasNModelIndex && suffixEndsWith(name, "m_nModelIndex", 13)) {
            out.hasNModelIndex = true;
            out.nModelIndex = value.intValue;
          } else if (!out.hasIModelIndex && suffixEndsWith(name, "m_iModelIndex", 13)) {
            out.hasIModelIndex = true;
            out.iModelIndex = value.intValue;
          }
        }
        break;
      default:
        break;
    }
  }

  if (eyeOffsetZ) *eyeOffsetZ = viewOffsetZ.value;
  if (originVector.value != nullptr) {
    out.hasOriginVector = true;
    out.originVector = packedProperty(*originVector.value);
  }
  if (originZ.value != nullptr) {
    out.hasOriginZ = true;
    out.originZ = packedProperty(*originZ.value);
  }
  if (eyeAngles.value != nullptr) {
    out.hasEyeAngles = true;
    out.eyeAngles = packedProperty(*eyeAngles.value);
  }
  if (eyePitch.value != nullptr) {
    out.hasEyePitch = true;
    out.eyePitch = packedProperty(*eyePitch.value);
  }
  if (eyeYaw.value != nullptr) {
    out.hasEyeYaw = true;
    out.eyeYaw = packedProperty(*eyeYaw.value);
  }
  if (rotation.value != nullptr) {
    out.hasRotation = true;
    out.rotation = packedProperty(*rotation.value);
  }
  for (int axis = 0; axis < 3; ++axis) {
    if (rotationAxes[axis].value != nullptr) {
      out.hasRotationAxes[axis] = true;
      out.rotationAxes[axis] = packedProperty(*rotationAxes[axis].value);
    }
  }
  if (team.value != nullptr) {
    out.hasTeam = true;
    out.team = packedProperty(*team.value);
  }
  if (skin.value != nullptr) {
    out.hasSkin = true;
    out.skin = packedProperty(*skin.value);
  }
  if (playerClass.value != nullptr) {
    out.hasClass = true;
    out.playerClass = packedProperty(*playerClass.value);
  }
  if (effects.value != nullptr) {
    out.hasEffects = true;
    out.effects = asInt64(*effects.value);
  }
  if (renderMode.value != nullptr) {
    out.hasRenderMode = true;
    out.renderMode = asInt64(*renderMode.value);
  }
  if (oldMoveParent.value != nullptr) {
    out.hasMoveParent = true;
    out.moveParent = asInt64(*oldMoveParent.value);
  } else if (moveParent.value != nullptr) {
    out.hasMoveParent = true;
    out.moveParent = asInt64(*moveParent.value);
  }
  if (activeWeapon.value != nullptr) {
    out.hasActiveWeapon = true;
    out.activeWeapon = asInt64(*activeWeapon.value);
  }
  return out;
}

ModelInstanceTransform EntityFieldCache::transformFromFields(const EntityPackedFields& fields) {
  ModelInstanceTransform transform;
  bool originComplete = true;
  if (fields.hasOriginVector) {
    const bool carriesZ = fields.originVector.type == SendPropType::Vector;
    float origin[3] = {fields.originVector.x, fields.originVector.y,
                       carriesZ ? fields.originVector.z : 0.0f};
    if (!carriesZ) {
      if (fields.hasOriginZ) {
        origin[2] = fields.originZ.type == SendPropType::Int
          ? static_cast<float>(fields.originZ.intValue) : fields.originZ.x;
      } else {
        // The vector really is 2D and its z sibling is absent from this
        // snapshot. Zero is a guess, so say so rather than letting it pass.
        originComplete = false;
      }
    }
    if (std::isfinite(origin[0]) && std::isfinite(origin[1]) && std::isfinite(origin[2])) {
      transform.hasOrigin = true;
      transform.origin[0] = origin[0];
      transform.origin[1] = origin[1];
      transform.origin[2] = origin[2];
      if (!originComplete) transform.diagnostic = "origin-z-sibling-missing";
    }
  }
  if (eyeAnglesUsable(fields)) {
    transform.hasAngles = true;
    transform.angles[0] = fields.eyeAngles.x;
    transform.angles[1] = fields.eyeAngles.y;
    transform.angles[2] = fields.eyeAngles.z;
  } else if (splitAnglesUsable(fields)) {
    transform.hasAngles = true;
    transform.angles[0] = fields.eyePitch.type == SendPropType::Int
      ? static_cast<float>(fields.eyePitch.intValue) : fields.eyePitch.x;
    transform.angles[1] = fields.eyeYaw.type == SendPropType::Int
      ? static_cast<float>(fields.eyeYaw.intValue) : fields.eyeYaw.x;
    transform.angles[2] = 0.0f;
  } else if (fields.hasRotation
             && (fields.rotation.type == SendPropType::Vector
                 || fields.rotation.type == SendPropType::VectorXY)
             && std::isfinite(fields.rotation.x) && std::isfinite(fields.rotation.y)
             && std::isfinite(fields.rotation.z)) {
    transform.hasAngles = true;
    transform.angles[0] = fields.rotation.x;
    transform.angles[1] = fields.rotation.y;
    transform.angles[2] = fields.rotation.z;
  } else if (fields.hasRotationAxes[0] || fields.hasRotationAxes[1] || fields.hasRotationAxes[2]) {
    const auto scalar = [](const EntityPackedProperty& value) {
      return value.type == SendPropType::Int ? static_cast<float>(value.intValue) : value.x;
    };
    float rot[3] = {0.0f, 0.0f, 0.0f};
    bool ok = true;
    for (int axis = 0; axis < 3; ++axis) {
      if (!fields.hasRotationAxes[axis]) continue;
      const float v = scalar(fields.rotationAxes[axis]);
      if (!std::isfinite(v)) { ok = false; break; }
      rot[axis] = v;
    }
    if (ok) {
      transform.hasAngles = true;
      transform.angles[0] = rot[0];
      transform.angles[1] = rot[1];
      transform.angles[2] = rot[2];
    }
  }
  if (fields.hasTeam && fields.team.type == SendPropType::Int) {
    transform.hasTeam = true;
    transform.team = fields.team.intValue;
  }
  if (fields.hasSkin && fields.skin.type == SendPropType::Int) {
    transform.hasSkin = true;
    transform.skin = fields.skin.intValue;
  }
  if (fields.hasClass && fields.playerClass.type == SendPropType::Int
      && fields.playerClass.intValue >= 1 && fields.playerClass.intValue <= 9) {
    transform.hasPlayerClass = true;
    transform.playerClass = fields.playerClass.intValue;
  }
  if (!transform.hasOrigin) transform.diagnostic = "origin missing";
  else if (!transform.hasAngles) transform.diagnostic = "angles missing";
  return transform;
}

ModelInstanceTransform EntityModelResolver::extractTransform(const EntityState& state) {
  ++g_resolverStats.transformsBuilt;
  const EntityPackedFields fields = EntityFieldCache::pack(state);
  g_resolverStats.propertyComparisons +=
    legacyTransformScanCount(fields) * state.properties.size();
  return EntityFieldCache::transformFromFields(fields);
}

// CA-02c plan section 4: write an interpolated pose into the same ranked slots
// extractTransform reads, so the next consumer of this snapshot sees the blend
// without re-deriving which duplicate slot won.
//
// The rule is "same slots, no new slots, no tick rewrite":
//   * origin goes to the winning m_vecOrigin property. A Vector carries z; a
//     VectorXY does not, so z goes to the winning m_vecOrigin[2] sibling when one
//     exists (the P1 defect: a VectorXY's own z is structurally 0).
//   * angles go to the winning m_angEyeAngles Vector/VectorXY; failing that, the
//     winning m_angEyeAngles[0]/[1] pair; failing that, m_angRotation. A slot the
//     demo does not carry is never created -- applyInterpolatedPose must not turn
//     "absent" into "present with a guess".
//   * Int-typed scalar slots are written rounded, because the decoder's Int slot
//     is the one the reader will convert back and a fractional value there would
//     not survive the round trip.
//   * lastWriteTick is left alone: this is a render-time overlay on a snapshot,
//     not a packet write, and the next query re-assigns states from a checkpoint
//     anyway (demo_header_entity.cpp:515,528).
void applyInterpolatedPose(EntityState& state, const float origin[3], bool hasOrigin,
                           const float angles[3], bool hasAngles,
                           std::vector<EntityPoseEdit>* edits) {
  const bool wantOrigin = hasOrigin && origin != nullptr;
  const bool wantAngles = hasAngles && angles != nullptr;
  if (!wantOrigin && !wantAngles) return;

  const auto save = [edits](EntityPropertyValue& slot) {
    if (edits) edits->push_back({&slot, slot.intValue, slot.x, slot.y, slot.z});
  };
  const auto writeScalarSlot = [&](EntityPropertyValue& slot, float value) {
    save(slot);
    if (slot.type == SendPropType::Int) {
      slot.intValue = static_cast<std::int64_t>(std::lround(value));
    } else {
      slot.x = value;
    }
  };
  const auto writeVectorSlot = [&](EntityPropertyValue& slot, const float values[3]) {
    save(slot);
    slot.x = values[0];
    slot.y = values[1];
    if (slot.type == SendPropType::Vector) slot.z = values[2];
  };

  struct Cand {
    EntityPropertyValue* slot = nullptr;
    const std::string* name = nullptr;
    void consider(const std::string& propName, EntityPropertyValue& propVal) {
      if (!slot || preferCandidate(propName, propVal.lastWriteTick, *name, slot->lastWriteTick)) {
        slot = &propVal;
        name = &propName;
      }
    }
  };

  const auto matchSuffixLit = [](const std::string& name, const char* lit, std::size_t len) -> bool {
    const std::size_t nsz = name.size();
    if (nsz < len) return false;
    if (nsz > len && name[nsz - len - 1] != '.') return false;
    return std::memcmp(name.data() + (nsz - len), lit, len) == 0;
  };

  Cand originVec;
  Cand originZ;
  Cand eyeVec;
  Cand eyePitch;
  Cand eyeYaw;
  Cand rotVec;
  Cand rotAxis[3];

  for (auto& [name, value] : state.properties) {
    if (name.empty()) continue;
    switch (name.back()) {
      case 'n':
        if (wantOrigin
            && (value.type == SendPropType::Vector || value.type == SendPropType::VectorXY)
            && matchSuffixLit(name, "m_vecOrigin", 11)) {
          originVec.consider(name, value);
        } else if (wantAngles && matchSuffixLit(name, "m_angRotation", 13)) {
          rotVec.consider(name, value);
        }
        break;
      case 's':
        if (wantAngles && matchSuffixLit(name, "m_angEyeAngles", 14)) {
          eyeVec.consider(name, value);
        }
        break;
      case ']':
        if (name.size() >= 14) {
          const char digit = name[name.size() - 2];
          if (digit == '2') {
            if (wantOrigin && matchSuffixLit(name, "m_vecOrigin[2]", 14)) {
              originZ.consider(name, value);
            } else if (wantAngles && matchSuffixLit(name, "m_angRotation[2]", 16)) {
              rotAxis[2].consider(name, value);
            }
          } else if (digit == '0') {
            if (wantAngles) {
              if (matchSuffixLit(name, "m_angEyeAngles[0]", 17)) {
                eyePitch.consider(name, value);
              } else if (matchSuffixLit(name, "m_angRotation[0]", 16)) {
                rotAxis[0].consider(name, value);
              }
            }
          } else if (digit == '1') {
            if (wantAngles) {
              if (matchSuffixLit(name, "m_angEyeAngles[1]", 17)) {
                eyeYaw.consider(name, value);
              } else if (matchSuffixLit(name, "m_angRotation[1]", 16)) {
                rotAxis[1].consider(name, value);
              }
            }
          }
        }
        break;
      default:
        break;
    }
  }

  if (wantOrigin && originVec.slot != nullptr) {
    const SendPropType originType = originVec.slot->type;
    writeVectorSlot(*originVec.slot, origin);
    if (originType != SendPropType::Vector && originZ.slot != nullptr) {
      writeScalarSlot(*originZ.slot, origin[2]);
    }
  }

  if (wantAngles) {
    if (eyeVec.slot != nullptr
        && (eyeVec.slot->type == SendPropType::Vector || eyeVec.slot->type == SendPropType::VectorXY)
        && std::isfinite(eyeVec.slot->x) && std::isfinite(eyeVec.slot->y) && std::isfinite(eyeVec.slot->z)) {
      writeVectorSlot(*eyeVec.slot, angles);
      return;
    }
    if (eyePitch.slot != nullptr && eyeYaw.slot != nullptr
        && std::isfinite(eyePitch.slot->x) && std::isfinite(eyeYaw.slot->x)) {
      writeScalarSlot(*eyePitch.slot, angles[0]);
      writeScalarSlot(*eyeYaw.slot, angles[1]);
      return;
    }
    if (rotVec.slot != nullptr
        && (rotVec.slot->type == SendPropType::Vector || rotVec.slot->type == SendPropType::VectorXY)
        && std::isfinite(rotVec.slot->x) && std::isfinite(rotVec.slot->y) && std::isfinite(rotVec.slot->z)) {
      writeVectorSlot(*rotVec.slot, angles);
      return;
    }
    for (int axis = 0; axis < 3; ++axis) {
      if (rotAxis[axis].slot != nullptr && std::isfinite(rotAxis[axis].slot->x)) {
        writeScalarSlot(*rotAxis[axis].slot, angles[axis]);
      }
    }
  }
}

ObserverFocusResolution resolveObserverFocus(
    const EntityState& viewEntity,
    const std::vector<EntityState>& statesByIndex) {
  ObserverFocusResolution result;
  if (const auto* mode = findProperty(viewEntity, "m_iObserverMode")) {
    result.hasMode = true;
    result.mode = mode->intValue;
  }
  if (const auto* target = findProperty(viewEntity, "m_hObserverTarget")) {
    result.hasTarget = true;
    const auto handle = static_cast<std::uint32_t>(target->intValue);
    result.targetHandle = handle;
    result.targetIndex = static_cast<std::uint16_t>(handle & kEntityHandleIndexMask);
    result.targetSerial = static_cast<std::uint16_t>(handle >> kEntityHandleIndexBits);
    // Three ways a handle is not a place to look: the wire sentinel 0xFFFFFFFF,
    // the 2047 index that field initialization leaves behind, and an index past
    // the snapshot. Each is checked by name so a failure says which one fired.
    const bool sentinel = handle == kInvalidEntityHandle;
    const bool invalidIndex = result.targetIndex == kInvalidEntityIndex;
    result.targetInRange = !sentinel && !invalidIndex
      && result.targetIndex < statesByIndex.size();
    if (result.targetInRange) {
      result.targetPresent = statesByIndex[result.targetIndex].classId >= 0;
    }
    result.followsTarget = result.hasMode && result.targetPresent
      && (result.mode == kObserverModeInEye || result.mode == kObserverModeChase);
  }
  return result;
}

ViewModelEntityLookup findViewModelAnimationInput(
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    bool viewEntityKnown,
    std::uint32_t viewEntity,
    const std::unordered_map<std::uint16_t, std::string>& modelPrecache) {
  ViewModelEntityLookup lookup;
  lookup.viewEntityKnown = viewEntityKnown;
  lookup.viewEntity = viewEntity;
  if (!viewEntityKnown) {
    // Without svc_SetView there is no principled way to choose between the
    // snapshot's ViewModel entities, so nothing is chosen and the caller is told
    // which of the two failures this is rather than handed an arbitrary one.
    lookup.reason = "svc_SetView did not name a view entity";
    return lookup;
  }
  std::vector<std::int32_t> viewModelClassIds;
  for (const auto& schema : classSchemas) {
    if (isViewModelClassName(schema.name)) {
      viewModelClassIds.push_back(static_cast<std::int32_t>(schema.id));
    }
  }
  if (viewModelClassIds.empty()) {
    lookup.reason = "the server class table names no ViewModel class";
    return lookup;
  }
  // The view entity's own weapon handle, used below to choose between the two
  // ViewModel entities a player owns. m_hActiveWeapon is the live one; m_hWeapon
  // is the fallback slot the same value arrives in on some recordings.
  std::int64_t viewWeapon = -1;
  bool viewHasWeapon = false;
  std::int64_t vmHandle0 = -1;
  std::int64_t vmHandle1 = -1;
  bool hasVmHandle0 = false;
  bool hasVmHandle1 = false;
  if (viewEntity < statesByIndex.size()) {
    bool hasActive = false;
    viewWeapon = readIntSlot(statesByIndex[viewEntity], "m_hActiveWeapon", hasActive);
    viewHasWeapon = hasActive;
    if (!hasActive) {
      bool hasWeapon = false;
      viewWeapon = readIntSlot(statesByIndex[viewEntity], "m_hWeapon", hasWeapon);
      viewHasWeapon = hasWeapon;
    }
    vmHandle0 = readIntSlot(statesByIndex[viewEntity], "m_hViewModel[0]", hasVmHandle0);
    vmHandle1 = readIntSlot(statesByIndex[viewEntity], "m_hViewModel[1]", hasVmHandle1);
  }
  int bestIndex = -1;
  std::int64_t bestViewModelIndex = 0;
  bool bestHandleMatches = false;
  bool bestWeaponMatches = false;
  bool bestHasModel = false;
  std::string bestModelPath;
  for (std::size_t index = 0; index < statesByIndex.size(); ++index) {
    const auto& state = statesByIndex[index];
    if (state.classId < 0) continue;
    if (std::find(viewModelClassIds.begin(), viewModelClassIds.end(), state.classId)
        == viewModelClassIds.end()) {
      continue;
    }
    ++lookup.viewModelEntitiesSeen;
    const bool handleMatches =
      (hasVmHandle0 && vmHandle0 > 0
       && static_cast<std::uint32_t>(index) == (static_cast<std::uint32_t>(vmHandle0) & kEntityHandleIndexMask))
      || (hasVmHandle1 && vmHandle1 > 0
       && static_cast<std::uint32_t>(index) == (static_cast<std::uint32_t>(vmHandle1) & kEntityHandleIndexMask));
    bool hasOwner = false;
    const std::int64_t owner = readIntSlot(state, "m_hOwner", hasOwner);
    // The same handle layout resolveObserverFocus uses: the entity index is the
    // low 11 bits. The serial above it is not validated, because EntityState
    // carries no serial -- a handle whose slot was reused still resolves to that
    // slot, and that limit is stated rather than worked around.
    const bool ownerMatches = hasOwner && owner > 0
      && (static_cast<std::uint32_t>(owner) & kEntityHandleIndexMask) == viewEntity;
    if (!ownerMatches && !handleMatches) continue;
    ++lookup.candidatesOwnedByViewEntity;
    bool hasWeapon = false;
    const std::int64_t weapon = readIntSlot(state, "m_hWeapon", hasWeapon);
    bool hasViewModelIndex = false;
    const std::int64_t viewModelIndex = readIntSlot(state, "m_nViewModelIndex", hasViewModelIndex);
    bool hasModelIndex = false;
    const std::int64_t modelIndex = readIntSlot(state, "m_nModelIndex", hasModelIndex);
    std::string entityModelPath;
    if (hasModelIndex && modelIndex >= 0 && modelIndex <= 0xffff) {
      const auto found = modelPrecache.find(static_cast<std::uint16_t>(modelIndex));
      if (found != modelPrecache.end()) entityModelPath = found->second;
    }
    const bool weaponMatches = viewHasWeapon && hasWeapon && weapon == viewWeapon;
    // A resolvable model outranks everything, and that ordering is a fix rather
    // than a preference. Measured on the POV demo: a player with no active weapon
    // carries the sentinel handle 2097151 in m_hWeapon, the EMPTY ViewModel slot
    // carries the same sentinel, and a weapon-first rule therefore selected the
    // empty slot -- whose m_nModelIndex is 0 and whose m_nSequence is a
    // trivially-in-range 0. That read as `ok` 857 times in one run while nothing
    // was actually held. An entity with no model is not the thing on screen.
    const bool hasModel = !entityModelPath.empty();
    // Then the entity holding the player's active weapon, then the lowest
    // m_nViewModelIndex (0 when the slot is absent). All three are stated because
    // choosing between two real candidates is a decision, and `reason` below
    // records which rule decided.
    const bool better = bestIndex < 0
      || (hasModel && !bestHasModel)
      || (hasModel == bestHasModel && handleMatches && !bestHandleMatches)
      || (hasModel == bestHasModel && handleMatches == bestHandleMatches
          && weaponMatches && !bestWeaponMatches)
      || (hasModel == bestHasModel && handleMatches == bestHandleMatches
          && weaponMatches == bestWeaponMatches && viewModelIndex < bestViewModelIndex);
    if (!better) continue;
    bestIndex = static_cast<int>(index);
    bestViewModelIndex = viewModelIndex;
    bestHandleMatches = handleMatches;
    bestWeaponMatches = weaponMatches;
    bestHasModel = hasModel;
    bestModelPath = entityModelPath;
  }
  if (bestIndex < 0) {
    lookup.reason = lookup.viewModelEntitiesSeen == 0
      ? "the snapshot holds no ViewModel entity"
      : "no ViewModel entity names the view entity in m_hOwner";
    return lookup;
  }
  const auto& state = statesByIndex[static_cast<std::size_t>(bestIndex)];
  lookup.input.entityPresent = true;
  lookup.input.entityIndex = bestIndex;
  bool hasSequence = false;
  const std::int64_t sequence = readIntSlot(state, "m_nSequence", hasSequence);
  lookup.input.hasSequence = hasSequence;
  lookup.input.sequence = hasSequence ? static_cast<int>(sequence) : -1;
  if (hasSequence) {
    const auto* sequenceSlot = findProperty(state, "m_nSequence");
    const auto* parity = findProperty(state, "m_nAnimationParity");
    const auto* newParity = findProperty(state, "m_nNewSequenceParity");
    const auto* weaponProp = findProperty(state, "m_hWeapon");
    const auto* modelProp = findProperty(state, "m_nModelIndex");
    lookup.input.sequenceStartTick = std::max({
      sequenceSlot->lastWriteTick,
      parity != nullptr ? parity->lastWriteTick : -1,
      newParity != nullptr ? newParity->lastWriteTick : -1,
      weaponProp != nullptr ? weaponProp->lastWriteTick : -1,
      modelProp != nullptr ? modelProp->lastWriteTick : -1
    });
  }
  bool hasRate = false;
  const double rate = readFloatSlot(state, "m_flPlaybackRate", hasRate);
  lookup.input.hasPlaybackRate = hasRate;
  lookup.input.playbackRate = hasRate ? static_cast<float>(rate) : 0.0f;
  // Read anyway and report the absence, rather than assuming it: DT_BaseViewModel
  // has no m_flCycle today, and if a protocol revision adds one this line starts
  // reporting it with no other change.
  bool hasCycle = false;
  const double cycle = readFloatSlot(state, "m_flCycle", hasCycle);
  lookup.input.hasCycle = hasCycle;
  lookup.input.cycle = hasCycle ? static_cast<float>(cycle) : 0.0f;
  lookup.input.entityModelPath = bestModelPath;
  if (bestHasModel && bestWeaponMatches) {
    lookup.reason = "the viewmodel entity with a model that holds the view entity's active weapon";
  } else if (bestHasModel) {
    lookup.reason = "the viewmodel entity with a resolvable model and the lowest m_nViewModelIndex";
  } else if (bestWeaponMatches) {
    lookup.reason = "the viewmodel entity holding the view entity's active weapon; no candidate has a resolvable model";
  } else {
    lookup.reason = "the lowest m_nViewModelIndex among the entities the view entity owns; no candidate has a resolvable model";
  }
  return lookup;
}

ViewModelAnimationInput findViewModelOffhandInput(const DemoNetworkSummary& demo,
    std::uint32_t viewEntity, int primaryEntity, std::int32_t tick) {
  ViewModelAnimationInput input;
  if (viewEntity == 0 || tick < 0
      || (demo.viewModelSequenceLimitTick >= 0 && tick >= demo.viewModelSequenceLimitTick)) {
    return input;
  }
  std::int32_t latestTick = -1;
  for (const auto& [slot, rows] : demo.viewModelSequences) {
    if (slot == primaryEntity) continue;
    const auto after = std::upper_bound(rows.begin(), rows.end(), tick,
      [](std::int32_t target, const ViewModelSequenceSample& sample) { return target < sample.tick; });
    if (after == rows.begin()) continue;
    const auto& row = *(after - 1);
    if (row.viewModelIndex != 1 || row.hidden || row.sequence < 0
        || (row.owner & kEntityHandleIndexMask) != viewEntity
        || row.model == 0 || row.model > UINT16_MAX || row.tick <= latestTick) {
      continue;
    }
    const auto model = demo.modelPrecache.find(static_cast<std::uint16_t>(row.model));
    if (model == demo.modelPrecache.end() || model->second.empty()) continue;
    latestTick = row.tick;
    input.entityPresent = true;
    input.entityIndex = slot;
    input.entityModelPath = model->second;
    input.hasOwner = true;
    input.ownerEntity = static_cast<int>(viewEntity);
    input.viewEntity = static_cast<int>(viewEntity);
    input.hasModelIndex = true;
    input.modelIndex = static_cast<int>(row.model);
    input.hasSequence = true;
    input.sequence = row.sequence;
    input.sequenceStartTick = row.startTick;
    input.hasPlaybackRate = row.hasPlaybackRate;
    input.playbackRate = row.playbackRate;
    input.hasCycle = row.hasCycle;
    input.cycle = row.cycle;
  }
  return input;
}

const char* viewModelWeaponBodyRefusalName(ViewModelWeaponBodyRefusal refusal) {
  switch (refusal) {
    case ViewModelWeaponBodyRefusal::None: return "none";
    case ViewModelWeaponBodyRefusal::NoViewModelEntity: return "noViewModelEntity";
    case ViewModelWeaponBodyRefusal::ViewModelEntityAbsent: return "viewModelEntityAbsent";
    case ViewModelWeaponBodyRefusal::NoWeaponSlot: return "noWeaponSlot";
    case ViewModelWeaponBodyRefusal::EmptyWeaponHandle: return "emptyWeaponHandle";
    case ViewModelWeaponBodyRefusal::WeaponPastSnapshot: return "weaponPastSnapshot";
    case ViewModelWeaponBodyRefusal::WeaponAbsent: return "weaponAbsent";
    case ViewModelWeaponBodyRefusal::NoWorldModelSlot: return "noWorldModelSlot";
    case ViewModelWeaponBodyRefusal::WorldModelIndexZero: return "worldModelIndexZero";
    case ViewModelWeaponBodyRefusal::WorldModelIndexOutOfRange: return "worldModelIndexOutOfRange";
    case ViewModelWeaponBodyRefusal::WorldModelNotDeclared: return "worldModelNotDeclared";
    case ViewModelWeaponBodyRefusal::WorldModelIsArms: return "worldModelIsArms";
  }
  return "unknown";
}

ViewModelWeaponBodyLookup findViewModelWeaponBodyInput(
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    int viewModelEntityIndex,
    const std::string& armModelPath,
    const std::unordered_map<std::uint16_t, std::string>& modelPrecache) {
  ViewModelWeaponBodyLookup lookup;
  if (viewModelEntityIndex < 0
      || static_cast<std::size_t>(viewModelEntityIndex) >= statesByIndex.size()) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoViewModelEntity;
    lookup.reason = "no ViewModel entity was selected, so no weapon entity can be named";
    return lookup;
  }
  const auto& viewModelState = statesByIndex[static_cast<std::size_t>(viewModelEntityIndex)];
  if (viewModelState.classId < 0) {
    // The selected index exists but holds no entity in this snapshot: the slot
    // was freed between the selection and this read. Naming it separately from
    // "the ViewModel entity has no weapon slot" is the difference between a
    // selection problem and a packet-stream problem.
    lookup.refusal = ViewModelWeaponBodyRefusal::ViewModelEntityAbsent;
    lookup.reason = "the selected ViewModel entity is not present in this snapshot";
    return lookup;
  }
  lookup.hasViewModelEntity = true;
  lookup.viewModelEntityIndex = viewModelEntityIndex;
  bool hasWeapon = false;
  const std::int64_t weaponHandle = readIntSlot(viewModelState, "m_hWeapon", hasWeapon);
  lookup.hasWeaponHandle = hasWeapon;
  if (!hasWeapon) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoWeaponSlot;
    lookup.reason = "the ViewModel entity carries no m_hWeapon slot";
    return lookup;
  }
  lookup.weaponHandle = weaponHandle;
  // The same three ways a handle is not a place to look that resolveObserverFocus
  // names: the wire sentinel 0xFFFFFFFF, the 2047 index that field
  // initialization leaves behind (the empty-slot ViewModel entities carry
  // exactly this), and an index past the snapshot.
  const std::uint32_t handle = static_cast<std::uint32_t>(weaponHandle);
  const bool sentinel = handle == kInvalidEntityHandle;
  const std::uint32_t targetIndex = handle & kEntityHandleIndexMask;
  const bool invalidIndex = targetIndex == kInvalidEntityIndex;
  if (sentinel || invalidIndex) {
    lookup.refusal = ViewModelWeaponBodyRefusal::EmptyWeaponHandle;
    lookup.reason = "the ViewModel entity's m_hWeapon is the empty handle sentinel";
    return lookup;
  }
  const int weaponIndex = static_cast<int>(targetIndex);
  lookup.weaponEntityIndex = weaponIndex;
  if (static_cast<std::size_t>(weaponIndex) >= statesByIndex.size()) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WeaponPastSnapshot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is past the snapshot";
    return lookup;
  }
  const auto& weaponState = statesByIndex[static_cast<std::size_t>(weaponIndex)];
  if (weaponState.classId < 0) {
    // `m_hWeapon` names a slot the snapshot does not hold yet -- the weapon
    // entity is temporarily absent, which is a different state from "the handle
    // is empty" and repairs differently.
    lookup.refusal = ViewModelWeaponBodyRefusal::WeaponAbsent;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is not in this snapshot";
    return lookup;
  }
  lookup.weaponEntityPresent = true;
  lookup.weaponClassId = weaponState.classId;
  for (const auto& schema : classSchemas) {
    if (schema.id == static_cast<std::uint32_t>(weaponState.classId)) {
      lookup.weaponClassName = schema.name;
      break;
    }
  }
  bool hasWorldModelIndex = false;
  const std::int64_t worldModelIndex =
    readIntSlot(weaponState, "m_iWorldModelIndex", hasWorldModelIndex);
  lookup.hasWorldModelIndex = hasWorldModelIndex;
  if (!hasWorldModelIndex) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoWorldModelSlot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex)
      + " carries no m_iWorldModelIndex slot";
    return lookup;
  }
  lookup.worldModelIndex = worldModelIndex;
  if (worldModelIndex == 0) {
    // Source's "no model" sentinel. Modelprecache does not declare index 0, so
    // this is separately reportable from "the index named nothing": only one of
    // the two is repairable by a different precache.
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIndexZero;
    lookup.reason = "the weapon's m_iWorldModelIndex is 0";
    return lookup;
  }
  if (worldModelIndex < 1 || worldModelIndex > 0xffff) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIndexOutOfRange;
    lookup.reason = "the weapon's m_iWorldModelIndex is out of range";
    return lookup;
  }
  const auto found = modelPrecache.find(static_cast<std::uint16_t>(worldModelIndex));
  if (found == modelPrecache.end() || found->second.empty()) {
    // In range but the table never declared it: the weapon names a model the
    // demo does not ship, so no draw request can be built for it.
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelNotDeclared;
    lookup.reason = "m_iWorldModelIndex " + std::to_string(worldModelIndex)
      + " is not declared in modelprecache";
    return lookup;
  }
  // The defect signature this refusal exists for. A weapon carries two indices
  // next to each other in the send table, and the WRONG one -- m_nModelIndex,
  // which names the class's first-person arms composite -- still resolves to a
  // real, drawable file. Drawing it would put a second pair of hands in front
  // of the camera and every count-based reading would stay green, which is
  // exactly what the world pass did before cd36db1. Comparing the resolved path
  // against the arms the pass is drawing is what makes that case refuse here
  // instead of rendering.
  //
  // Both sides go through normalizeModelPath. The two paths come from different
  // places -- this one from modelprecache, the other from the ViewModel entity's
  // m_nModelIndex through the same table but possibly written with the other
  // separator or a different case -- and a raw comparison would miss the match
  // and draw the arms a second time while reporting a weapon body. Measured:
  // before this used the shared rule, the probe's backslash case failed.
  if (!armModelPath.empty()
      && normalizeModelPath(found->second) == normalizeModelPath(armModelPath)) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIsArms;
    const std::string refused = found->second;
    lookup.reason = "the weapon's world model resolves to the arms composite ("
      + refused + "), not to a weapon body";
    return lookup;
  }
  // Assigned last, so `worldModelPath` is non-empty exactly when this lookup
  // succeeded -- including the refusal above, which named a real file.
  lookup.worldModelPath = found->second;
  lookup.refusal = ViewModelWeaponBodyRefusal::None;
  lookup.reason = "the weapon entity's own m_iWorldModelIndex names the weapon body";
  return lookup;
}

const char* classFirstPersonArmsModelPath(std::int64_t tfClass) {
  switch (tfClass) {
    case 1: return "models/weapons/c_models/c_scout_arms.mdl";
    case 2: return "models/weapons/c_models/c_sniper_arms.mdl";
    case 3: return "models/weapons/c_models/c_soldier_arms.mdl";
    case 4: return "models/weapons/c_models/c_demo_arms.mdl";
    case 5: return "models/weapons/c_models/c_medic_arms.mdl";
    case 6: return "models/weapons/c_models/c_heavy_arms.mdl";
    case 7: return "models/weapons/c_models/c_pyro_arms.mdl";
    case 8: return "models/weapons/c_models/c_spy_arms.mdl";
    case 9: return "models/weapons/c_models/c_engineer_arms.mdl";
    default: return nullptr;
  }
}

ViewModelEntityLookup synthesizeViewModelForPlayer(
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    std::uint32_t playerEntityIndex) {
  ViewModelEntityLookup lookup;
  lookup.viewEntityKnown = true;
  lookup.viewEntity = playerEntityIndex;
  if (playerEntityIndex == 0u || static_cast<std::size_t>(playerEntityIndex) >= statesByIndex.size()) {
    lookup.reason = "observed player is outside the entity snapshot";
    return lookup;
  }
  const auto& playerState = statesByIndex[static_cast<std::size_t>(playerEntityIndex)];
  if (playerState.classId < 0) {
    lookup.reason = "observed player is absent in this snapshot";
    return lookup;
  }
  bool isPlayer = false;
  for (const auto& schema : classSchemas) {
    if (schema.id == static_cast<std::uint32_t>(playerState.classId)) {
      isPlayer = (schema.name == "CTFPlayer");
      break;
    }
  }
  if (!isPlayer) {
    lookup.reason = "observed entity is not a CTFPlayer";
    return lookup;
  }
  bool hasLifeState = false;
  const std::int64_t lifeState = readIntSlot(playerState, "m_lifeState", hasLifeState);
  if (hasLifeState && lifeState != 0) {
    lookup.reason = "observed player is not alive";
    return lookup;
  }
  bool hasClass = false;
  const std::int64_t tfClass = readIntSlot(playerState, "m_iClass", hasClass);
  const char* armsPath = hasClass ? classFirstPersonArmsModelPath(tfClass) : nullptr;
  if (armsPath == nullptr) {
    lookup.reason = "observed player has no valid m_iClass for synthesized ViewModel";
    return lookup;
  }
  lookup.input.entityPresent = true;
  lookup.input.entityIndex = -1;
  lookup.input.hasModelIndex = true;
  lookup.input.modelIndex = 1;
  lookup.input.entityModelPath = armsPath;
  lookup.input.hasOwner = true;
  lookup.input.ownerEntity = static_cast<int>(playerEntityIndex);
  lookup.input.viewEntity = static_cast<int>(playerEntityIndex);
  lookup.reason = "synthesized ViewModel from observed player m_iClass";
  return lookup;
}

ViewModelWeaponBodyLookup findPlayerActiveWeaponBodyInput(
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    int playerEntityIndex,
    const std::string& armModelPath,
    const std::unordered_map<std::uint16_t, std::string>& modelPrecache) {
  ViewModelWeaponBodyLookup lookup;
  if (playerEntityIndex < 0 || static_cast<std::size_t>(playerEntityIndex) >= statesByIndex.size()) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoViewModelEntity;
    lookup.reason = "no observed player entity for synthesized ViewModel weapon";
    return lookup;
  }
  const auto& playerState = statesByIndex[static_cast<std::size_t>(playerEntityIndex)];
  if (playerState.classId < 0) {
    lookup.refusal = ViewModelWeaponBodyRefusal::ViewModelEntityAbsent;
    lookup.reason = "observed player entity is absent in this snapshot";
    return lookup;
  }
  bool hasWeapon = false;
  std::int64_t weaponHandle = readIntSlot(playerState, "m_hActiveWeapon", hasWeapon);
  if (!hasWeapon) weaponHandle = readIntSlot(playerState, "m_hWeapon", hasWeapon);
  lookup.hasWeaponHandle = hasWeapon;
  if (!hasWeapon) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoWeaponSlot;
    lookup.reason = "observed player carries no m_hActiveWeapon slot";
    return lookup;
  }
  lookup.weaponHandle = weaponHandle;
  const std::uint32_t handle = static_cast<std::uint32_t>(weaponHandle);
  const std::uint32_t targetIndex = handle & kEntityHandleIndexMask;
  if (handle == kInvalidEntityHandle || targetIndex == kInvalidEntityIndex) {
    lookup.refusal = ViewModelWeaponBodyRefusal::EmptyWeaponHandle;
    lookup.reason = "observed player's m_hActiveWeapon is empty";
    return lookup;
  }
  const int weaponIndex = static_cast<int>(targetIndex);
  lookup.weaponEntityIndex = weaponIndex;
  if (static_cast<std::size_t>(weaponIndex) >= statesByIndex.size()) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WeaponPastSnapshot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is past the snapshot";
    return lookup;
  }
  const auto& weaponState = statesByIndex[static_cast<std::size_t>(weaponIndex)];
  if (weaponState.classId < 0) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WeaponAbsent;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is not in this snapshot";
    return lookup;
  }
  lookup.weaponEntityPresent = true;
  lookup.weaponClassId = weaponState.classId;
  for (const auto& schema : classSchemas) {
    if (schema.id == static_cast<std::uint32_t>(weaponState.classId)) {
      lookup.weaponClassName = schema.name;
      break;
    }
  }
  bool hasWorldModelIndex = false;
  const std::int64_t worldModelIndex = readIntSlot(weaponState, "m_iWorldModelIndex", hasWorldModelIndex);
  lookup.hasWorldModelIndex = hasWorldModelIndex;
  if (!hasWorldModelIndex) {
    lookup.refusal = ViewModelWeaponBodyRefusal::NoWorldModelSlot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " carries no m_iWorldModelIndex slot";
    return lookup;
  }
  lookup.worldModelIndex = worldModelIndex;
  if (worldModelIndex == 0) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIndexZero;
    lookup.reason = "the weapon's m_iWorldModelIndex is 0";
    return lookup;
  }
  if (worldModelIndex < 1 || worldModelIndex > 0xffff) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIndexOutOfRange;
    lookup.reason = "the weapon's m_iWorldModelIndex is out of range";
    return lookup;
  }
  const auto found = modelPrecache.find(static_cast<std::uint16_t>(worldModelIndex));
  if (found == modelPrecache.end() || found->second.empty()) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelNotDeclared;
    lookup.reason = "m_iWorldModelIndex " + std::to_string(worldModelIndex) + " is not declared in modelprecache";
    return lookup;
  }
  if (!armModelPath.empty() && normalizeModelPath(found->second) == normalizeModelPath(armModelPath)) {
    lookup.refusal = ViewModelWeaponBodyRefusal::WorldModelIsArms;
    lookup.reason = "the weapon's world model resolves to the arms composite, not to a weapon body";
    return lookup;
  }
  lookup.worldModelPath = found->second;
  lookup.refusal = ViewModelWeaponBodyRefusal::None;
  lookup.reason = "synthesized from observed player's active weapon m_iWorldModelIndex";
  return lookup;
}

const char* playerWeaponRefusalName(PlayerWeaponRefusal refusal) {
  switch (refusal) {
    case PlayerWeaponRefusal::None: return "none";
    case PlayerWeaponRefusal::NoPlayerEntity: return "noPlayerEntity";
    case PlayerWeaponRefusal::PlayerEntityAbsent: return "playerEntityAbsent";
    case PlayerWeaponRefusal::NoActiveWeaponSlot: return "noActiveWeaponSlot";
    case PlayerWeaponRefusal::EmptyWeaponHandle: return "emptyWeaponHandle";
    case PlayerWeaponRefusal::WeaponPastSnapshot: return "weaponPastSnapshot";
    case PlayerWeaponRefusal::WeaponAbsent: return "weaponAbsent";
    case PlayerWeaponRefusal::NoWorldModelSlot: return "noWorldModelSlot";
    case PlayerWeaponRefusal::WorldModelIndexZero: return "worldModelIndexZero";
    case PlayerWeaponRefusal::WorldModelIndexOutOfRange: return "worldModelIndexOutOfRange";
    case PlayerWeaponRefusal::WorldModelNotDeclared: return "worldModelNotDeclared";
    case PlayerWeaponRefusal::EffectNoDraw: return "effectNoDraw";
    case PlayerWeaponRefusal::WeaponNotActive: return "weaponNotActive";
  }
  return "unknown";
}

PlayerWeaponLookup findPlayerWeaponInput(
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    int playerEntityIndex,
    const std::unordered_map<std::uint16_t, std::string>& modelPrecache) {
  PlayerWeaponLookup lookup;
  if (playerEntityIndex < 0
      || static_cast<std::size_t>(playerEntityIndex) >= statesByIndex.size()) {
    lookup.refusal = PlayerWeaponRefusal::NoPlayerEntity;
    lookup.reason = "no player entity index was supplied";
    return lookup;
  }
  const auto& playerState = statesByIndex[static_cast<std::size_t>(playerEntityIndex)];
  if (playerState.classId < 0) {
    lookup.refusal = PlayerWeaponRefusal::PlayerEntityAbsent;
    lookup.reason = "player entity " + std::to_string(playerEntityIndex)
      + " is not present in this snapshot";
    return lookup;
  }
  lookup.hasPlayerEntity = true;
  lookup.playerEntityIndex = playerEntityIndex;
  bool hasWeapon = false;
  const std::int64_t weaponHandle = readIntSlot(playerState, "m_hActiveWeapon", hasWeapon);
  lookup.hasWeaponHandle = hasWeapon;
  if (!hasWeapon) {
    lookup.refusal = PlayerWeaponRefusal::NoActiveWeaponSlot;
    lookup.reason = "player entity " + std::to_string(playerEntityIndex)
      + " carries no m_hActiveWeapon slot";
    return lookup;
  }
  lookup.weaponHandle = weaponHandle;
  const std::uint32_t handle = static_cast<std::uint32_t>(weaponHandle);
  const std::uint32_t targetIndex = handle & kEntityHandleIndexMask;
  if (handle == kInvalidEntityHandle || targetIndex == kInvalidEntityIndex) {
    lookup.refusal = PlayerWeaponRefusal::EmptyWeaponHandle;
    lookup.reason = "the player's m_hActiveWeapon is the empty handle sentinel";
    return lookup;
  }
  const int weaponIndex = static_cast<int>(targetIndex);
  lookup.weaponEntityIndex = weaponIndex;
  if (static_cast<std::size_t>(weaponIndex) >= statesByIndex.size()) {
    lookup.refusal = PlayerWeaponRefusal::WeaponPastSnapshot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is past the snapshot";
    return lookup;
  }
  const auto& weaponState = statesByIndex[static_cast<std::size_t>(weaponIndex)];
  if (weaponState.classId < 0) {
    lookup.refusal = PlayerWeaponRefusal::WeaponAbsent;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex) + " is not in this snapshot";
    return lookup;
  }
  lookup.weaponEntityPresent = true;
  lookup.weaponClassId = weaponState.classId;
  if (weaponState.classId >= 0
      && static_cast<std::size_t>(weaponState.classId) < classSchemas.size()
      && classSchemas[static_cast<std::size_t>(weaponState.classId)].id == static_cast<std::uint32_t>(weaponState.classId)) {
    lookup.weaponClassName = classSchemas[static_cast<std::size_t>(weaponState.classId)].name;
  } else {
    for (const auto& schema : classSchemas) {
      if (schema.id == static_cast<std::uint32_t>(weaponState.classId)) {
        lookup.weaponClassName = schema.name;
        break;
      }
    }
  }
  struct WeaponRanked {
    const EntityPropertyValue* value = nullptr;
    const std::string* name = nullptr;
    std::int32_t tick = 0;
    void consider(const std::string& n, const EntityPropertyValue& v) {
      if (value == nullptr || preferCandidate(n, v.lastWriteTick, *name, tick)) {
        value = &v; name = &n; tick = v.lastWriteTick;
      }
    }
  };
  WeaponRanked wmRank, effRank, stRank;
  for (const auto& [pname, pval] : weaponState.properties) {
    if (pname.empty()) continue;
    switch (pname.back()) {
      case 'x':
        if (suffixEndsWith(pname, "m_iWorldModelIndex", 18)) wmRank.consider(pname, pval);
        break;
      case 's':
        if (suffixEndsWith(pname, "m_fEffects", 10)) effRank.consider(pname, pval);
        break;
      case 'e':
        if (suffixEndsWith(pname, "m_iState", 8)) stRank.consider(pname, pval);
        break;
      default: break;
    }
  }
  const auto readRankedInt = [](const WeaponRanked& r, bool& found) -> std::int64_t {
    found = r.value != nullptr;
    if (!found) return 0;
    return r.value->type == SendPropType::Float ? static_cast<std::int64_t>(r.value->x) : r.value->intValue;
  };
  bool hasWorldModelIndex = false;
  const std::int64_t worldModelIndex = readRankedInt(wmRank, hasWorldModelIndex);
  lookup.hasWorldModelIndex = hasWorldModelIndex;
  if (!hasWorldModelIndex) {
    lookup.refusal = PlayerWeaponRefusal::NoWorldModelSlot;
    lookup.reason = "weapon entity " + std::to_string(weaponIndex)
      + " carries no m_iWorldModelIndex slot";
    return lookup;
  }
  lookup.worldModelIndex = worldModelIndex;
  if (worldModelIndex == 0) {
    lookup.refusal = PlayerWeaponRefusal::WorldModelIndexZero;
    lookup.reason = "the weapon's m_iWorldModelIndex is 0";
    return lookup;
  }
  bool hasEffects = false;
  const std::int64_t effects = readRankedInt(effRank, hasEffects);
  lookup.hasEffectsSlot = hasEffects;
  lookup.effects = effects;
  bool hasWeaponState = false;
  const std::int64_t weaponStateValue = readRankedInt(stRank, hasWeaponState);
  lookup.hasWeaponStateSlot = hasWeaponState;
  lookup.weaponState = weaponStateValue;
  // :407 -- an EF_NODRAW weapon is hidden even while its owner holds it active.
  // Bit test, not equality: the other EF_* bits travel in the same property.
  if (hasEffects && (effects & kEffectNoDraw) != 0) {
    lookup.refusal = PlayerWeaponRefusal::EffectNoDraw;
    lookup.reason = "the weapon's m_fEffects has EF_NODRAW (0x20) set";
    return lookup;
  }
  // :416 / :443-447 -- for a weapon owned by a player, m_iState ==
  // WEAPON_IS_ACTIVE is the whole draw test. The property is in the send table
  // (DT_BaseCombatWeapon.m_iState, UnsignedInt), so a value that arrived is a
  // real reading. A slot that never arrived is not a reading: refusing on
  // absence would empty every hand in a snapshot that simply did not carry the
  // slot, which is a different bug wearing this one's name.
  if (hasWeaponState && weaponStateValue != kWeaponStateActive) {
    lookup.refusal = PlayerWeaponRefusal::WeaponNotActive;
    lookup.reason = "the weapon's m_iState is " + std::to_string(weaponStateValue)
      + ", not WEAPON_IS_ACTIVE (2)";
    return lookup;
  }
  if (worldModelIndex < 1 || worldModelIndex > 0xffff) {
    lookup.refusal = PlayerWeaponRefusal::WorldModelIndexOutOfRange;
    lookup.reason = "the weapon's m_iWorldModelIndex is out of range";
    return lookup;
  }
  const auto found = modelPrecache.find(static_cast<std::uint16_t>(worldModelIndex));
  if (found == modelPrecache.end() || found->second.empty()) {
    lookup.refusal = PlayerWeaponRefusal::WorldModelNotDeclared;
    lookup.reason = "m_iWorldModelIndex " + std::to_string(worldModelIndex)
      + " is not declared in modelprecache";
    return lookup;
  }
  lookup.worldModelPath = found->second;
  lookup.refusal = PlayerWeaponRefusal::None;
  lookup.reason = "the player's m_hActiveWeapon resolves through m_iWorldModelIndex to its body";
  return lookup;
}

std::string EntityModelResolver::defaultPlayerModelPath(std::int64_t tfClass) {
  switch (tfClass) {
    case 1: return "models/player/scout.mdl";
    case 2: return "models/player/sniper.mdl";
    case 3: return "models/player/soldier.mdl";
    case 4: return "models/player/demo.mdl";
    case 5: return "models/player/medic.mdl";
    case 6: return "models/player/heavy.mdl";
    case 7: return "models/player/pyro.mdl";
    case 8: return "models/player/spy.mdl";
    case 9: return "models/player/engineer.mdl";
    default: return {};
  }
}

std::vector<ModelInstance> EntityModelResolver::buildInstances(
    const std::vector<ModelRenderRequest>& requests,
    const std::vector<EntityState>& statesByIndex,
    const std::vector<ServerClassSchema>& classSchemas,
    std::size_t maxInstances,
    const EntityFieldCache* fieldCache,
    const std::unordered_map<std::uint16_t, std::string>* modelPrecache) {
  if (maxInstances == 0 || maxInstances > kMaxInstances) maxInstances = kMaxInstances;
  g_resolverStats = ResolverStats{};
  g_resolverStats.instanceRequests = requests.size();
  std::vector<ModelInstance> instances;
  instances.reserve(std::min(requests.size() + 64u, maxInstances));
  std::unordered_set<std::uint16_t> covered;
  covered.reserve(requests.size() + 64u);

  // A7: one packed pass for every entity in this snapshot. The caller's cache
  // is used when it was built from exactly this vector; otherwise build a local
  // one, so probes and any direct caller pay the same single pass.
  EntityFieldCache localCache;
  const EntityFieldCache* cache = fieldCache;
  if (cache == nullptr || cache->size() != statesByIndex.size()) {
    localCache.build(statesByIndex);
    cache = &localCache;
  }

  // A property-map walk by name, not a copy: the name is only read here.
  auto classNameOf = [&](std::int32_t classId) -> const std::string* {
    if (classId < 0) return nullptr;
    const auto index = static_cast<std::size_t>(classId);
    if (index >= classSchemas.size()) return nullptr;
    return &classSchemas[index].name;
  };

  // The transform and the legacy scan-equivalent accounting live together so a
  // caller cannot charge one without the other.
  const auto transformOf = [&](std::size_t entityIndex) {
    ++g_resolverStats.transformsBuilt;
    const auto& packed = cache->fields(entityIndex);
    g_resolverStats.propertyComparisons +=
      legacyTransformScanCount(packed) * statesByIndex[entityIndex].properties.size();
    return EntityFieldCache::transformFromFields(packed);
  };

  const auto normalizePathKey = [](const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
      out.push_back(c == '\\' ? '/' : static_cast<char>(std::tolower(c)));
    }
    return out;
  };

  const auto resolveLivePrecacheModel = [&](std::size_t entityIdx,
                                            const EntityState& liveState,
                                            bool preferWorldModelIndex,
                                            std::string& livePathOut,
                                            bool& brushOrClearedOut) {
    livePathOut.clear();
    brushOrClearedOut = false;
    if (!modelPrecache || liveState.properties.empty()) return;
    const auto& pf = cache->fields(entityIdx);
    const bool hasWorld = pf.hasWorldModelIndex;
    const bool hasN = pf.hasNModelIndex;
    const bool hasI = pf.hasIModelIndex;
    const std::int64_t worldIdx = pf.worldModelIndex;
    const std::int64_t nIdx = pf.nModelIndex;
    const std::int64_t iIdx = pf.iModelIndex;
    if (preferWorldModelIndex && hasWorld && worldIdx > 0 && worldIdx <= 0xffff) {
      const auto found = modelPrecache->find(static_cast<std::uint16_t>(worldIdx));
      if (found != modelPrecache->end() && !found->second.empty()) {
        if (found->second[0] == '*') { brushOrClearedOut = true; return; }
        livePathOut = found->second;
        return;
      }
    }
    const bool hasIdx = hasN || hasI;
    const std::int64_t idx = hasN ? nIdx : iIdx;
    if (!hasIdx) return;
    if (idx == 0) { brushOrClearedOut = true; return; }
    if (idx > 0 && idx <= 0xffff) {
      const auto found = modelPrecache->find(static_cast<std::uint16_t>(idx));
      if (found != modelPrecache->end() && !found->second.empty()) {
        if (found->second[0] == '*') { brushOrClearedOut = true; return; }
        livePathOut = found->second;
      }
    }
  };

  for (const auto& request : requests) {
    if (instances.size() >= maxInstances) break;
    if (request.entityIndex < statesByIndex.size()) {
      const auto& liveState = statesByIndex[request.entityIndex];
      if (liveState.classId >= 0 && request.classId >= 0 && liveState.classId != request.classId) {
        // Entity slot was reused by a different server class since the end-of-demo
        // asset scan (e.g. CFuncBrush in round 1 vs CItemHealthKit in round 5).
        // Never draw the stale model at the live entity's position, and leave the
        // slot uncovered so the live entity can be resolved below if renderable.
        continue;
      }
    }
    ModelInstance instance;
    instance.entityIndex = request.entityIndex;
    instance.classId = request.classId;
    if (!request.className.empty()) {
      instance.className = request.className;
    } else if (const auto* className = classNameOf(request.classId)) {
      instance.className = *className;
    }
    instance.modelPath = request.modelPath;
    instance.cacheKey = request.cacheKey;
    instance.checksum = request.checksum;
    instance.resolution = request.resolution;
    instance.companionSetComplete = request.companionSetComplete;
    instance.renderable = request.renderable;
    instance.missingAssetFallback = !request.renderable;
    instance.viewModelSkipped = isViewModelPath(request.modelPath)
      || isViewModelClassName(instance.className);
    instance.worldModelIndexPath = request.modelPathFromWorldModelIndex;
    instance.diagnostic = request.diagnostic;
    if (instance.viewModelSkipped) {
      instance.renderable = false;
      instance.diagnostic += "; world pass skips viewmodel";
    }
    if (request.entityIndex < statesByIndex.size()) {
      const auto& liveState = statesByIndex[request.entityIndex];
      if (liveState.classId < 0) {
        instance.renderable = false;
        instance.transform.diagnostic = "entity absent from snapshot";
      } else {
        if (modelPrecache && !isPlayerClassName(instance.className)) {
          std::string liveModelPath;
          bool brushOrCleared = false;
          resolveLivePrecacheModel(request.entityIndex, liveState, request.modelPathFromWorldModelIndex, liveModelPath, brushOrCleared);
          if (brushOrCleared) {
            continue;
          }
          if (!liveModelPath.empty() && normalizePathKey(liveModelPath) != normalizePathKey(instance.modelPath)) {
            instance.modelPath = std::move(liveModelPath);
            instance.cacheKey.clear();
            instance.viewModelSkipped = isViewModelPath(instance.modelPath)
              || isViewModelClassName(instance.className);
            if (instance.viewModelSkipped) {
              instance.renderable = false;
              continue;
            }
          }
        }
        instance.transform = transformOf(request.entityIndex);
        const auto& packed = cache->fields(request.entityIndex);
        const bool hasEffects = packed.hasEffects;
        const auto effects = packed.effects;
        const bool hasRenderMode = packed.hasRenderMode;
        const auto renderMode = packed.renderMode;
        if ((hasEffects && (effects & kEffectNoDraw) != 0)
            || (hasRenderMode && renderMode == 10)) {
          instance.renderable = false;
          instance.transform.hasOrigin = false;
          instance.transform.diagnostic = "entity hidden by EF_NODRAW or kRenderNone";
        } else {
          const bool hasParent = packed.hasMoveParent;
          const auto parent = packed.moveParent;
          const auto parentBits = static_cast<std::uint32_t>(parent);
          if (hasParent && parentBits != 0x1fffffu && parentBits != UINT32_MAX) {
            std::array<float, 12> parentMatrix{};
            std::string parentError;
            if (!resolveEntityWorldMatrix(statesByIndex, request.entityIndex, parentMatrix, parentError, true)) {
              instance.renderable = false;
              instance.transform.hasOrigin = false;
              instance.transform.diagnostic = parentError;
            } else {
              instance.transform.hasOrigin = true;
              instance.transform.origin[0] = parentMatrix[3];
              instance.transform.origin[1] = parentMatrix[7];
              instance.transform.origin[2] = parentMatrix[11];
              constexpr float kRadToDeg = 57.2957795f;
              const float sinPitch = std::clamp(-parentMatrix[8], -1.0f, 1.0f);
              const float pitch = std::asin(sinPitch);
              const float cosPitch = std::cos(pitch);
              float yaw = 0.0f;
              float roll = 0.0f;
              if (std::fabs(cosPitch) > 1e-4f) {
                yaw = std::atan2(parentMatrix[4], parentMatrix[0]);
                roll = std::atan2(parentMatrix[9], parentMatrix[10]);
              } else {
                yaw = std::atan2(-parentMatrix[1], parentMatrix[5]);
                roll = 0.0f;
              }
              instance.transform.hasAngles = true;
              instance.transform.angles[0] = pitch * kRadToDeg;
              instance.transform.angles[1] = yaw * kRadToDeg;
              instance.transform.angles[2] = roll * kRadToDeg;
            }
          }
        }
      }
    } else {
      instance.transform.diagnostic = "entity index outside snapshot";
    }
    covered.insert(request.entityIndex);
    instances.push_back(std::move(instance));
  }

  for (std::size_t entityIndex = 0; entityIndex < statesByIndex.size() && instances.size() < maxInstances; ++entityIndex) {
    if (entityIndex > 0xffffu) break;
    const auto index16 = static_cast<std::uint16_t>(entityIndex);
    if (covered.count(index16)) continue;
    ++g_resolverStats.fallbackEntitiesScanned;
    const auto& state = statesByIndex[entityIndex];
    const auto* className = classNameOf(state.classId);
    if (className == nullptr) continue;
    if (!isPlayerClassName(*className)) {
      if (modelPrecache == nullptr) continue;
      const bool isLivePickupClass =
        className->rfind("CItemHealthKit", 0) == 0
        || className->rfind("CItemAmmoPack", 0) == 0
        || *className == "CTFAmmoPack"
        || *className == "CTFDroppedWeapon"
        || *className == "CCurrencyPack"
        || *className == "CTFHalloweenGiftPickup"
        || *className == "CTFHalloweenPickup"
        || *className == "CTFPumpkinBomb";
      if (!isLivePickupClass) continue;
      const auto& packed = cache->fields(entityIndex);
      if ((packed.hasEffects && (packed.effects & kEffectNoDraw) != 0)
          || (packed.hasRenderMode && packed.renderMode == 10)) {
        continue;
      }
      std::string liveModelPath;
      bool brushOrCleared = false;
      resolveLivePrecacheModel(entityIndex, state, *className == "CTFDroppedWeapon", liveModelPath, brushOrCleared);
      if (brushOrCleared || liveModelPath.empty() || isViewModelPath(liveModelPath)) continue;
      ModelInstance instance;
      instance.entityIndex = index16;
      instance.classId = state.classId;
      instance.className = *className;
      instance.modelPath = std::move(liveModelPath);
      instance.renderable = true;
      instance.transform = transformOf(entityIndex);
      if (packed.hasMoveParent) {
        const auto parentBits = static_cast<std::uint32_t>(packed.moveParent);
        if (parentBits != 0x1fffffu && parentBits != UINT32_MAX) {
          std::array<float, 12> parentMatrix{};
          std::string parentError;
          if (!resolveEntityWorldMatrix(statesByIndex, entityIndex, parentMatrix, parentError, true)) {
            continue;
          }
          instance.transform.hasOrigin = true;
          instance.transform.origin[0] = parentMatrix[3];
          instance.transform.origin[1] = parentMatrix[7];
          instance.transform.origin[2] = parentMatrix[11];
        }
      }
      if (!instance.transform.hasOrigin) continue;
      instances.push_back(std::move(instance));
      continue;
    }
    // One lookup answers "is this a class we can draw a fallback for". Only an
    // entity that passes pays for the full transform. The check is the same
    // suffix and the same value range extractTransform applies to m_iClass, so
    // the set of entities that get an instance is unchanged -- and that is what
    // the probe's instance counts are there to confirm. Kept as its own
    // findProperty call (not the cache) so entity-property-lookup-check.sh's
    // mutation, which removes exactly this guard, still describes this code.
    const auto* playerClass = findProperty(state, "m_iClass");
    if (!playerClass || playerClass->type != SendPropType::Int
        || playerClass->intValue < 1 || playerClass->intValue > 9) continue;
    ++g_resolverStats.classLookups;
    const auto transform = transformOf(entityIndex);
    if (!transform.hasPlayerClass) continue;
    const auto path = defaultPlayerModelPath(transform.playerClass);
    if (path.empty()) continue;
    ModelInstance instance;
    instance.entityIndex = index16;
    instance.classId = state.classId;
    instance.className = *className;
    instance.modelPath = path;
    instance.cacheKey = path + "#class-fallback";
    instance.transform = transform;
    instance.resolution = ModelAssetResolution::Unknown;
    instance.playerClassFallback = true;
    instance.missingAssetFallback = true;
    instance.diagnostic = "player class fallback model path";
    instances.push_back(std::move(instance));
  }
  return instances;
}

std::uint32_t hashEntityModelInstanceRows(const EntityModelInstanceRows& rows) {
  // FNV-1a over the bytes of the position rows, in the order they are handed to
  // the GPU. Position rows only: the upright reading is taken from them, and the
  // normal rows are derived from the same rotation, so hashing both would only
  // lengthen the number without strengthening the claim.
  std::uint32_t hash = 2166136261u;
  const auto* bytes = reinterpret_cast<const unsigned char*>(rows.positionRows);
  for (std::size_t i = 0; i < sizeof(rows.positionRows); ++i) {
    hash ^= static_cast<std::uint32_t>(bytes[i]);
    hash *= 16777619u;
  }
  return hash;
}

bool buildEntityModelInstanceRows(
    const float origin[3],
    const float angles[3],
    bool hasAngles,
    const EntityModelWorldMap& world,
    EntityModelInstanceRows& rows, bool sourceModelSpace) {
  if (!origin || !std::isfinite(origin[0]) || !std::isfinite(origin[1]) || !std::isfinite(origin[2])) return false;
  if (!std::isfinite(world.centerX) || !std::isfinite(world.centerY) || !std::isfinite(world.minZ)
      || !std::isfinite(world.horizontalScale) || !std::isfinite(world.zScale)
      || !(world.horizontalScale > 0.0f) || !(world.zScale > 0.0f)) return false;
  float m00 = 1.0f, m01 = 0.0f, m02 = 0.0f;
  float m10 = 0.0f, m11 = 1.0f, m12 = 0.0f;
  float m20 = 0.0f, m21 = 0.0f, m22 = 1.0f;
  if (hasAngles) {
    if (!angles || !std::isfinite(angles[0]) || !std::isfinite(angles[1]) || !std::isfinite(angles[2])) return false;
    const float deg = 0.01745329252f;
    const float sp = std::sin(angles[0] * deg), cp = std::cos(angles[0] * deg);
    const float sy = std::sin(angles[1] * deg), cy = std::cos(angles[1] * deg);
    const float sr = std::sin(angles[2] * deg), cr = std::cos(angles[2] * deg);
    m00 = cp * cy;
    m10 = cp * sy;
    m20 = -sp;
    m01 = sr * sp * cy + cr * -sy;
    m11 = sr * sp * sy + cr * cy;
    m21 = sr * cp;
    m02 = cr * sp * cy + sr * sy;
    m12 = cr * sp * sy + -sr * cy;
    m22 = cr * cp;
  }
  const float horizontal = world.horizontalScale;
  const float zScale = world.zScale;
  // T62: the VVD vertex block is Y-up (height along model +Y, forward along
  // model +Z), while the renderer's world is Z-up (X/Y horizontal, Z altitude).
  // The Source model hull in the MDL header confirms the required permutation:
  // hull x -16.23..13.49 == model z -16.23..13.07, hull y +-22.61 == model
  // x +-21.26 (dilated), hull z -3.14..82.52 == model y 0..79.68 (dilated).
  // Mapping model (x,y,z) -> Source (z,x,y) and then applying the yaw/pitch
  // rotation is what puts the player upright. Without the permutation a
  // 79.68-unit-tall body got its height multiplied by horizontalScale and was
  // laid flat, which is the collapsed blob the T62 captures kept showing.
  rows.positionRows[0] = horizontal * m01;
  rows.positionRows[1] = horizontal * m02;
  rows.positionRows[2] = horizontal * m00;
  rows.positionRows[3] = (origin[0] - world.centerX) * horizontal;
  rows.positionRows[4] = horizontal * m11;
  rows.positionRows[5] = horizontal * m12;
  rows.positionRows[6] = horizontal * m10;
  rows.positionRows[7] = (origin[1] - world.centerY) * horizontal;
  rows.positionRows[8] = zScale * m21;
  rows.positionRows[9] = zScale * m22;
  rows.positionRows[10] = zScale * m20;
  rows.positionRows[11] = (origin[2] - world.minZ) * zScale + 0.1f;
  rows.normalRows[0] = m01; rows.normalRows[1] = m02; rows.normalRows[2] = m00;
  rows.normalRows[3] = m11; rows.normalRows[4] = m12; rows.normalRows[5] = m10;
  rows.normalRows[6] = m21; rows.normalRows[7] = m22; rows.normalRows[8] = m20;
  if (sourceModelSpace) {
    for (int row = 0; row < 3; ++row) {
      const float x = rows.positionRows[row * 4];
      const float y = rows.positionRows[row * 4 + 1];
      rows.positionRows[row * 4] = rows.positionRows[row * 4 + 2];
      rows.positionRows[row * 4 + 1] = x;
      rows.positionRows[row * 4 + 2] = y;
      const float nx = rows.normalRows[row * 3];
      const float ny = rows.normalRows[row * 3 + 1];
      rows.normalRows[row * 3] = rows.normalRows[row * 3 + 2];
      rows.normalRows[row * 3 + 1] = nx;
      rows.normalRows[row * 3 + 2] = ny;
    }
  }
  return std::isfinite(rows.positionRows[3]) && std::isfinite(rows.positionRows[7]) && std::isfinite(rows.positionRows[11]);
}

bool resolveEntityWorldMatrix(const std::vector<EntityState>& statesByIndex,
    std::size_t entityIndex, std::array<float, 12>& matrix, std::string& error,
    bool enforceRenderVisibility) {
  matrix = {};
  std::size_t chain[32]{};
  std::size_t chainLen = 0;
  for (std::size_t depth = 0; ; ++depth) {
    if (entityIndex >= statesByIndex.size() || statesByIndex[entityIndex].classId < 0) {
      error = "map model parent is absent from snapshot"; return false;
    }
    if (depth >= 32) {
      error = "map model parent chain is cyclic or too deep"; return false;
    }
    for (std::size_t c = 0; c < chainLen; ++c) {
      if (chain[c] == entityIndex) {
        error = "map model parent chain is cyclic or too deep"; return false;
      }
    }
    chain[chainLen++] = entityIndex;
    bool hasParent = false;
    auto parent = readIntSlot(statesByIndex[entityIndex], "moveparent", hasParent);
    if (!hasParent) parent = readIntSlot(statesByIndex[entityIndex], "m_hMoveParent", hasParent);
    if (!hasParent || static_cast<std::uint32_t>(parent) == 0x1fffffu
        || static_cast<std::uint32_t>(parent) == UINT32_MAX) break;
    bool hasAttachment = false;
    const auto attachment = readIntSlot(statesByIndex[entityIndex], "m_iParentAttachment", hasAttachment);
    if (hasAttachment && attachment > 0) {
      error = "map model requires a parent bone attachment"; return false;
    }
    entityIndex = static_cast<std::uint32_t>(parent) & 0x7ffu;
  }
  EntityModelWorldMap world;
  world.horizontalScale = 1.0f;
  world.zScale = 1.0f;
  matrix = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  // chain[0] is the requested entity; composition walks root -> child.
  const std::size_t requestedIndex = chain[0];
  for (std::size_t rev = chainLen; rev > 0; --rev) {
    const std::size_t currentIndex = chain[rev - 1];
    const auto& currentState = statesByIndex[currentIndex];
    if (enforceRenderVisibility && currentIndex != requestedIndex) {
      // Only propagate EF_NODRAW from player parents (slots 1..33, e.g. dead/cloaked
      // players hiding attached items). Invisible nodraw func_door / func_movelinear
      // brushes commonly parent visible prop_dynamic doors (e.g. pl_upward gates).
      if (currentIndex > 0 && currentIndex <= 33) {
        bool hasParentEffects = false;
        const auto parentEffects = readIntSlot(currentState, "m_fEffects", hasParentEffects);
        if (hasParentEffects && (parentEffects & kEffectNoDraw) != 0) {
          error = "map model parent is hidden by EF_NODRAW";
          return false;
        }
      }
    }
    auto pose = EntityModelResolver::extractTransform(currentState);
    if (!pose.hasOrigin) {
      if (currentIndex == requestedIndex) {
        error = "map model has no finite live transform"; return false;
      }
      // DB-1 Class A: In pure Source CalcAbsolutePosition semantics, an ancestor
      // without m_vecOrigin/m_angRotation (e.g. networked CTFViewModel) acts as
      // an identity transform. Render-pass callers (enforceRenderVisibility=true,
      // T6.7) fail closed so uninitialized parents do not drop props at (0,0,0).
      if (!pose.hasAngles) {
        if (enforceRenderVisibility) {
          error = "map model parent has no finite live transform";
          return false;
        }
        continue;
      }
      pose.origin[0] = 0.0f;
      pose.origin[1] = 0.0f;
      pose.origin[2] = 0.0f;
    }
    EntityModelInstanceRows rows;
    if (!buildEntityModelInstanceRows(pose.origin, pose.angles,
          pose.hasAngles, world, rows, true)) {
      error = "map model has no finite live transform"; return false;
    }
    // T6.4/0.1: buildEntityModelInstanceRows already applies the renderer's
    // single +0.1 Z bias to each frame's rows; undo it per frame so composing
    // several local frames neither stacks the bias nor leaves a moving offset
    // that a rotating parent would turn into lateral error.
    rows.positionRows[11] -= 0.1f;
    std::array<float, 12> composed{};
    for (int row = 0; row < 3; ++row) {
      for (int column = 0; column < 3; ++column) {
        for (int k = 0; k < 3; ++k) {
          composed[row * 4 + column] += matrix[row * 4 + k] * rows.positionRows[k * 4 + column];
        }
      }
      composed[row * 4 + 3] = matrix[row * 4 + 3];
      for (int k = 0; k < 3; ++k) {
        composed[row * 4 + 3] += matrix[row * 4 + k] * rows.positionRows[k * 4 + 3];
      }
    }
    if (!std::all_of(composed.begin(), composed.end(), [](float value) { return std::isfinite(value); })) {
      matrix = {};
      error = "map model parent transform overflow"; return false;
    }
    matrix = composed;
  }
  error.clear();
  return true;
}

bool applyBuildingConstructionCycle(const BuildingAnimationInput& input,
    AnimationSampleRequest& request) {
  if (!input.isBuilding || !input.hasPercentageConstructed
      || !std::isfinite(input.percentageConstructed)) {
    return false;
  }
  request.hasCycle = true;
  request.cycle = std::clamp(input.percentageConstructed, 0.0f, 1.0f);
  return true;
}

bool shouldResetBuildingTransition(const BuildingTransitionState& state,
    const BuildingAnimationInput& input) {
  if (!state.initialized) return false;
  return state.lastUpgradeLevel != input.upgradeLevel
    || state.lastModelIndex != input.modelIndex
    || state.lastBuilding != input.isBuilding;
}

bool syncBuildingTransition(BuildingTransitionState& state,
    const BuildingAnimationInput& input) {
  const bool reset = shouldResetBuildingTransition(state, input);
  if (reset) state.transition = {};
  state.initialized = true;
  state.lastUpgradeLevel = input.upgradeLevel;
  state.lastModelIndex = input.modelIndex;
  state.lastBuilding = input.isBuilding;
  state.lastSequence = input.sequence;
  return reset;
}

} // namespace tf2::native
