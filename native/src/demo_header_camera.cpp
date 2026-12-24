#include "demo_header.h"

#include "entity_model.h"
#include "entity_interp_quat.h"
#include "playback_control.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

namespace tf2::native {

// The row width the header's sizing comment promises. If a field is added, the
// retention cost changes, and the number in that comment has to change with it --
// this assertion is what makes the two disagree loudly instead of quietly.
static_assert(sizeof(CameraTickSample) == 56, "CameraTickSample must stay 56 bytes");

namespace {

// THE SELECTION RULE IS entity_model's, NOT A SECOND COPY OF IT.
//
// A player carries the same logical property in several slots (a Local, a
// NonLocal and sometimes a plain one), and they are not equally fresh: on the POV
// demo the LocalPlayerExclusive origin sat 2379 ticks behind the checkpoint it was
// answered from. entity_model.cpp resolved that with one rule -- rankPropertyCandidates
// (rank by lastWriteTick, then exclusive rank, then name) -- and findProperty /
// readVectorProperty apply it. A camera row that picked its own slot would answer
// a different question from the one the renderer answers today, and the two would
// disagree invisibly. So every read below goes through the same function, and the
bool cameraSuffixEndsWith(const std::string& name, const char* suffix, std::size_t length) {
  if (name.size() < length) return false;
  if (name.compare(name.size() - length, length, suffix, length) != 0) return false;
  return name.size() == length || name[name.size() - length - 1] == '.';
}

bool buildCameraTickSample(const DemoNetworkSummary& summary, std::uint32_t entityIndex,
                           CameraTickSample& sample) {
  if (entityIndex >= summary.entityStates.size()) return false;
  const EntityState& state = summary.entityStates[entityIndex];
  const std::int32_t classId = entityIndex < summary.entityClassByIndex.size()
      ? summary.entityClassByIndex[entityIndex] : -1;
  if (classId < 0) return false;

  sample = CameraTickSample{};
  sample.entityIndex = static_cast<std::uint16_t>(entityIndex);
  sample.classId = classId;
  if (entityIndex < summary.projectileTrackSlotGeneration.size()) {
    sample.generation = summary.projectileTrackSlotGeneration[entityIndex];
  }

  // Single-pass ranked extraction over state.properties (zero vector allocations
  // or string copies), applying the exact preferPropertyCandidate + vector filter
  // rules of the standalone findRankedProperty helpers.
  struct Ranked {
    const EntityPropertyValue* val = nullptr;
    const std::string* name = nullptr;
    void consider(const std::string& n, const EntityPropertyValue& v) {
      if (val == nullptr || preferPropertyCandidate(n, v.lastWriteTick, *name, val->lastWriteTick)) {
        val = &v;
        name = &n;
      }
    }
  };
  Ranked originVec, originZ, viewOffVec, viewOffZVec, viewOffZScalar;
  Ranked eyeAngVec, eyeAngZ, eyePitch, eyeYaw, rotVec, rotZ;
  Ranked lifeState, iLifeState, observerMode;

  for (const auto& entry : state.properties) {
    const std::string& name = entry.first;
    if (name.empty()) continue;
    const EntityPropertyValue& value = entry.second;
    const bool isVec = value.type == SendPropType::Vector || value.type == SendPropType::VectorXY;
    switch (name.back()) {
      case 'n':
        if (isVec && cameraSuffixEndsWith(name, "m_vecOrigin", 11)) {
          originVec.consider(name, value);
        } else if (isVec && cameraSuffixEndsWith(name, "m_angRotation", 13)) {
          rotVec.consider(name, value);
        }
        break;
      case 't':
        if (isVec && cameraSuffixEndsWith(name, "m_vecViewOffset", 15)) {
          viewOffVec.consider(name, value);
        }
        break;
      case 's':
        if (isVec && cameraSuffixEndsWith(name, "m_angEyeAngles", 14)) {
          eyeAngVec.consider(name, value);
        }
        break;
      case ']':
        if (cameraSuffixEndsWith(name, "m_vecOrigin[2]", 14)) {
          originZ.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_vecViewOffset[2]", 18)) {
          viewOffZScalar.consider(name, value);
          viewOffZVec.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_angEyeAngles[0]", 17)) {
          eyePitch.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_angEyeAngles[1]", 17)) {
          eyeYaw.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_angEyeAngles[2]", 17)) {
          eyeAngZ.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_angRotation[2]", 16)) {
          rotZ.consider(name, value);
        }
        break;
      case 'e':
        if (cameraSuffixEndsWith(name, "m_lifeState", 11)) {
          lifeState.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_iLifeState", 12)) {
          iLifeState.consider(name, value);
        } else if (cameraSuffixEndsWith(name, "m_iObserverMode", 15)) {
          observerMode.consider(name, value);
        }
        break;
      default:
        break;
    }
  }

  const auto resolveVec = [](const Ranked& vec, const Ranked& zSlot, float out[3]) -> bool {
    if (vec.val == nullptr) return false;
    const bool carriesZ = vec.val->type == SendPropType::Vector;
    out[0] = vec.val->x;
    out[1] = vec.val->y;
    out[2] = carriesZ ? vec.val->z : 0.0f;
    bool complete = carriesZ;
    if (!carriesZ && zSlot.val != nullptr) {
      out[2] = zSlot.val->x;
      complete = true;
    }
    return complete && std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
  };
  const auto readFloat = [](const Ranked& r, float* out) -> bool {
    if (r.val == nullptr) return false;
    const double raw = r.val->type == SendPropType::Int
        ? static_cast<double>(r.val->intValue) : static_cast<double>(r.val->x);
    if (!std::isfinite(raw)) return false;
    *out = static_cast<float>(raw);
    return true;
  };
  const auto readInt = [](const Ranked& r, std::int32_t* out) -> bool {
    if (r.val == nullptr) return false;
    const std::int64_t raw = r.val->type == SendPropType::Int
        ? r.val->intValue : static_cast<std::int64_t>(r.val->x);
    *out = static_cast<std::int32_t>(raw);
    return true;
  };

  if (resolveVec(originVec, originZ, sample.origin)) {
    sample.flags |= kCameraHasOrigin;
  }
  float viewOffset[3] = {};
  if (resolveVec(viewOffVec, viewOffZVec, viewOffset)) {
    sample.viewOffsetZ = viewOffset[2];
    sample.flags |= kCameraHasViewOffset;
  } else if (readFloat(viewOffZScalar, &viewOffset[2])) {
    sample.viewOffsetZ = viewOffset[2];
    sample.flags |= kCameraHasViewOffset;
  }
  if (resolveVec(eyeAngVec, eyeAngZ, sample.angles)) {
    sample.flags |= kCameraHasAngles;
  } else if (readFloat(eyePitch, &sample.angles[0]) && readFloat(eyeYaw, &sample.angles[1])) {
    sample.angles[2] = 0.0f;
    sample.flags |= kCameraHasAngles;
  } else if (resolveVec(rotVec, rotZ, sample.angles)) {
    sample.flags |= kCameraHasAngles;
  }
  std::int32_t scalar = 0;
  if (readInt(lifeState, &scalar) || readInt(iLifeState, &scalar)) {
    sample.lifeState = scalar;
    sample.flags |= kCameraHasLifeState;
  }
  if (readInt(observerMode, &scalar)) {
    sample.observerMode = scalar;
    sample.flags |= kCameraHasObserverMode;
  }
  return true;
}

// The half-open [begin, end) row range whose tick equals / lies in the range.
// Precondition, enforced by cameraTickOrderingHolds rather than assumed:
// cameraTickSamples is tick non-decreasing, because rows are appended in packet
// order.
std::size_t cameraLowerBound(const std::vector<CameraTickSample>& rows, std::int32_t tick) {
  std::size_t low = 0, high = rows.size();
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2;
    if (rows[middle].tick < tick) low = middle + 1;
    else high = middle;
  }
  return low;
}

std::size_t cameraUpperBound(const std::vector<CameraTickSample>& rows, std::int32_t tick) {
  std::size_t low = 0, high = rows.size();
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2;
    if (rows[middle].tick <= tick) low = middle + 1;
    else high = middle;
  }
  return low;
}

} // namespace

bool cameraTickOrderingHolds(const DemoNetworkSummary& summary, std::size_t* firstInversion) {
  for (std::size_t i = 1; i < summary.cameraTickSamples.size(); ++i) {
    if (summary.cameraTickSamples[i].tick < summary.cameraTickSamples[i - 1].tick) {
      if (firstInversion) *firstInversion = i;
      return false;
    }
  }
  return true;
}

void resetCameraCaptureForPacket(DemoNetworkSummary& summary) {
  summary.cameraCaptureSeen = false;
  summary.cameraCaptureComplete = false;
  summary.cameraCaptureValid = false;
  summary.cameraCapturePacketTick = -1;
  summary.cameraCaptureSample = CameraTickSample{};
}

void captureCameraTickSample(DemoNetworkSummary& summary, std::int32_t packetTick) {
  summary.cameraCaptureSeen = true;
  summary.cameraCaptureComplete = true;
  summary.cameraCaptureValid = false;
  summary.cameraCapturePacketTick = -1;
  if (!summary.cameraTrackLimits.enabled) return;
  CameraTickSample sample;
  if (!buildCameraTickSample(summary, summary.lastViewEntity, sample)) return;
  summary.cameraCaptureSample = sample;
  summary.cameraCapturePacketTick = packetTick;
  summary.cameraCaptureValid = true;
}

void stampCameraTickRow(DemoNetworkSummary& summary, const DemoMessageStreamResult& stream,
                       std::size_t row, bool tickKnown) {
  (void)row;
  if (!summary.cameraTrackLimits.enabled) return;
  // THE ORDERING MEASUREMENT COMES FIRST, because it is a fact about the packet
  // and not about whether a row could be built: the question is whether svc_SetView
  // updated the view target before or after svc_PacketEntities rewrote the entity
  // table, and that answer is needed for every packet that carries both.
  if (stream.lastSetViewMessageBit >= 0) {
    ++summary.cameraPacketsWithSetView;
    if (stream.lastPacketEntitiesMessageBit >= 0) {
      if (stream.lastSetViewMessageBit > stream.lastPacketEntitiesMessageBit) {
        ++summary.cameraPacketsSetViewAfterEntities;
      } else {
        ++summary.cameraPacketsSetViewBeforeEntities;
      }
    }
  }
  // No final tick, no row: the row's whole value is that its tick is the tick the
  // playback clock publishes for this packet, and a guess would break that
  // equality silently.
  if (!tickKnown) {
    ++summary.cameraRowsNoTick;
    return;
  }
  const std::int32_t tick = stream.finalNetworkTick;
  const std::uint32_t target = summary.lastViewEntity;
  CameraTickSample sample;
  bool haveSample = false;
  if (summary.cameraCaptureValid) {
    sample = summary.cameraCaptureSample;
    haveSample = true;
    // The capture read the table while readPacketEntities was given ITS tick; the
    // stamp uses the tick the packet ends on. They differ when svc_NetTick follows
    // svc_PacketEntities inside the same packet. Counted rather than assumed equal:
    // on this corpus the two agreed (see the impl report), but the ordering is a
    // property of the wire, not of this layer.
    if (summary.cameraCapturePacketTick != tick) ++summary.cameraRowTickMismatch;
  } else if (summary.cameraCaptureComplete) {
    // svc_PacketEntities decoded to the end, but the view target's slot held no
    // state worth describing at that point in the demo. Counted with the tick, so
    // a run of them can be located instead of merely totaled.
    if (summary.cameraFirstNoTargetTick < 0) summary.cameraFirstNoTargetTick = tick;
    ++summary.cameraRowsNoTarget;
    return;
  } else if (summary.cameraCaptureSeen) {
    // The packet carried svc_PacketEntities and did not finish decoding it: the
    // live table may be half-updated, so this tick gets counted, not described.
    ++summary.cameraRowsIncompletePacket;
    return;
  } else {
    // No svc_PacketEntities in this packet at all, so the live table still holds
    // exactly the state this tick inherits -- reading it is the tick's real state,
    // not a fallback to an older one. (The POV demo has 25 such data packets.)
    if (!buildCameraTickSample(summary, target, sample)) {
      if (summary.cameraFirstNoTargetTick < 0) summary.cameraFirstNoTargetTick = tick;
      ++summary.cameraRowsNoTarget;
      return;
    }
    haveSample = true;
  }
  // The row must describe the target this packet ENDS with. A capture made before
  // svc_SetView describes the old target; a Delete+Enter inside the packet keeps
  // the index and changes the entity, which only the generation shows. Both are
  // rebuilt here from the table as this packet left it -- that table state IS the
  // state of this tick -- rather than dropped, and the two outcomes are counted
  // separately so a reader can tell how many ticks needed repair and how many the
  // repair produced.
  bool identityMismatch = target > 0xFFFFu;
  if (!identityMismatch && haveSample
      && sample.entityIndex != static_cast<std::uint16_t>(target)) {
    identityMismatch = true;
  }
  if (!identityMismatch && haveSample
      && sample.entityIndex < summary.projectileTrackSlotGeneration.size()
      && sample.generation != summary.projectileTrackSlotGeneration[sample.entityIndex]) {
    identityMismatch = true;
  }
  if (identityMismatch) {
    ++summary.cameraIdentityMismatch;
    CameraTickSample rebuilt;
    if (!buildCameraTickSample(summary, target, rebuilt)) {
      if (summary.cameraFirstNoTargetTick < 0) summary.cameraFirstNoTargetTick = tick;
      ++summary.cameraRowsNoTarget;
      return;
    }
    sample = rebuilt;
    ++summary.cameraIdentityRebuilt;
  }

  sample.tick = tick;
  const std::size_t limit = summary.cameraTrackLimits.maxSamples > 0
      ? summary.cameraTrackLimits.maxSamples : 1;
  // Grow for the packet in hand, not for the whole cap: maxSamples defaults to
  // 400k rows (22.4 MB) and a single pass over a 300k-packet demo would allocate
  // all of it up front for a vector that grows to whatever the demo actually
  // holds. The doubling cost is far below an unused reservation of that size.
  if (summary.cameraTickSamples.capacity() == 0) {
    summary.cameraTickSamples.reserve(std::min<std::size_t>(limit, 4096));
  }
  if (summary.cameraTickSamples.size() >= limit) {
    // Evict in batches (10%) instead of O(n) single-element shift on every packet past cap.
    const std::size_t drop = std::max<std::size_t>(1u, limit / 10u);
    const std::size_t actualDrop = std::min(drop, summary.cameraTickSamples.size());
    summary.cameraTickSamples.erase(summary.cameraTickSamples.begin(),
      summary.cameraTickSamples.begin() + static_cast<std::ptrdiff_t>(actualDrop));
    summary.cameraRowsDropped += actualDrop;
  }
  if (!summary.cameraTickSamples.empty() && summary.cameraTickSamples.back().tick == tick) {
    // Several playback rows share one server tick when the recording holds a tick
    // across packets; the query answers with the last of them.
    ++summary.cameraDuplicateTickRows;
  }
  summary.cameraTickSamples.push_back(sample);
  ++summary.cameraRows;
}

CameraTickQueryResult queryCameraTickSample(const DemoNetworkSummary& summary, std::int32_t tick) {
  // Exact tick only. There is deliberately no at-or-before fallback: that fallback
  // is what turned "the properties at this tick" into "the properties at some
  // earlier tick", and its measured age on this corpus is 1707.8 ticks on average
  // (4576 worst). A caller that wants the distance to the nearest retained tick
  // reads previousTick; it does not get a sample it did not ask for.
  CameraTickQueryResult result;
  const std::vector<CameraTickSample>& rows = summary.cameraTickSamples;
  const std::size_t lower = cameraLowerBound(rows, tick);
  if (lower > 0) result.previousTick = rows[lower - 1].tick;
  if (lower >= rows.size()) return result;
  if (rows[lower].tick != tick) {
    result.nextTick = rows[lower].tick;
    return result;
  }
  const std::size_t upper = cameraUpperBound(rows, tick);
  result.hit = true;
  result.rowsAtTick = upper - lower;
  result.sample = &rows[upper - 1];
  if (upper < rows.size()) result.nextTick = rows[upper].tick;
  return result;
}

namespace {

double wrapAngle180Deg(double deltaDeg) {
  double wrapped = std::fmod(deltaDeg + 180.0, 360.0);
  if (wrapped < 0.0) wrapped += 360.0;
  return wrapped - 180.0;
}

double catmullRomCentripetalAngle(double a0, double a1, double a2, double a3, double t) {
  // Unwrap relative to a1 along shortest arcs so +-180 crossings stay continuous.
  const double d01 = wrapAngle180Deg(a1 - a0);
  const double d12 = wrapAngle180Deg(a2 - a1);
  const double d23 = wrapAngle180Deg(a3 - a2);
  const double p0 = a1 - d01;
  const double p1 = a1;
  const double p2 = a1 + d12;
  const double p3 = p2 + d23;
  const double t2 = t * t;
  const double t3 = t2 * t;
  // Tension 0.5 mild Catmull-Rom reduces 66.67 Hz quantized STV stepping without overshoot.
  const double m1 = 0.5 * (p2 - p0);
  const double m2 = 0.5 * (p3 - p1);
  const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
  const double h10 = t3 - 2.0 * t2 + t;
  const double h01 = -2.0 * t3 + 3.0 * t2;
  const double h11 = t3 - t2;
  return wrapAngle180Deg(h00 * p1 + h10 * m1 + h01 * p2 + h11 * m2);
}

} // namespace

DemoCameraInterpolation interpolateDemoCamera(const DemoNetworkSummary& summary,
    double serverTick, double entryTick, double tickRate, std::int32_t anchorTick,
    bool smoothSpline) {
  DemoCameraInterpolation result;
  if (!(serverTick >= 0.0 && serverTick <= INT32_MAX) || !(tickRate > 0.0)
      || !std::isfinite(entryTick) || !summary.viewSamplesOrdered) return result;
  const auto atTick = queryCameraTickSample(summary, static_cast<std::int32_t>(serverTick));
  result.previousTick = atTick.hit ? atTick.sample->tick : atTick.previousTick;
  result.nextTick = atTick.nextTick;
  if (result.previousTick < 0 || result.nextTick < 0) return result;
  const auto before = atTick.hit ? atTick : queryCameraTickSample(summary, result.previousTick);
  const auto after = queryCameraTickSample(summary, result.nextTick);
  if (!before.hit || !after.hit) return result;
  const auto& a = *before.sample;
  const auto& b = *after.sample;
  constexpr auto stateFlags = kCameraHasLifeState | kCameraHasObserverMode;
  constexpr auto poseFlags = kCameraHasOrigin | kCameraHasViewOffset | kCameraHasAngles;
  const auto& rows = summary.cameraTickSamples;
  const auto first = anchorTick >= 0 && anchorTick < a.tick
    ? cameraLowerBound(rows, anchorTick) : cameraLowerBound(rows, a.tick);
  const auto last = cameraUpperBound(rows, (std::max)(anchorTick, b.tick));
  for (auto i = first; i < last; ++i) {
    const auto& row = rows[i];
    if (i + 1 < last && rows[i + 1].tick == row.tick) continue;
    if (a.entityIndex != row.entityIndex || a.generation != row.generation || a.classId != row.classId) {
      result.held = "identity";
      return result;
    }
    if ((a.flags & stateFlags) != (row.flags & stateFlags)
        || a.lifeState != row.lifeState || a.observerMode != row.observerMode) {
      result.held = "state";
      return result;
    }
    if ((row.flags & poseFlags) != poseFlags
        || !(row.viewOffsetZ > 0.0f && row.viewOffsetZ <= 300.0f)) return result;
  }
  const auto nextView = std::upper_bound(summary.viewSamples.begin(), summary.viewSamples.end(),
      entryTick, [](double tick, const DemoViewSample& view) { return tick < view.tick; });
  if (nextView == summary.viewSamples.begin() || nextView == summary.viewSamples.end()) return result;
  const auto& startView = *std::prev(nextView);
  if (!startView.hasAngles || !nextView->hasAngles || startView.source != nextView->source) return result;

  const double eyeTicks = b.tick - a.tick;
  const double angleTicks = nextView->tick - startView.tick;
  if (!(eyeTicks > 0.0 && angleTicks > 0.0)) return result;
  double distanceSquared = 0.0;
  for (int axis = 0; axis < 3; ++axis) {
    if (!std::isfinite(startView.angles[axis]) || !std::isfinite(nextView->angles[axis])) return result;
    const double movement = static_cast<double>(b.origin[axis]) - a.origin[axis]
      + (axis == 2 ? static_cast<double>(b.viewOffsetZ) - a.viewOffsetZ : 0.0);
    distanceSquared += movement * movement;
  }
  const auto start = interp_quat::normalizeQuaternion(interp_quat::angleQuaternion(startView.angles));
  const auto end = interp_quat::normalizeQuaternion(interp_quat::angleQuaternion(nextView->angles));
  const double dot = static_cast<double>(start.x) * end.x + static_cast<double>(start.y) * end.y
      + static_cast<double>(start.z) * end.z + static_cast<double>(start.w) * end.w;
  const double angle = 2.0 * std::acos(std::min(1.0, std::abs(dot))) * interp_quat::kRadiansToDegrees;
  // Align view-angle interpolation onto the same server-tick clock as eye position
  // and entity transforms when the packet server-tick map covers this bracket.
  // Falls back to entryTick when the table is absent (e.g. synthetic probe inputs)
  // or when the server clock is held/stalled across the bracket.
  bool hasServerAngleSpan = false;
  double startSrvTick = 0.0;
  double nextSrvTick = 0.0;
  if (!summary.packetServerTicks.empty() && summary.firstDataEntryTick >= 0) {
    const double startRow = static_cast<double>(startView.tick) - summary.firstDataEntryTick;
    const double nextRow = static_cast<double>(nextView->tick) - summary.firstDataEntryTick;
    const ServerTickSample startSrv = mapPlaybackTickToServerTick(
        summary.packetServerTicks, summary.packetServerTickKnown, startRow);
    const ServerTickSample nextSrv = mapPlaybackTickToServerTick(
        summary.packetServerTicks, summary.packetServerTickKnown, nextRow);
    if (startSrv.known && nextSrv.known && nextSrv.tick > startSrv.tick
        && serverTick >= startSrv.tick && serverTick <= nextSrv.tick) {
      hasServerAngleSpan = true;
      startSrvTick = startSrv.tick;
      nextSrvTick = nextSrv.tick;
    }
  }
  const double effectiveAngleTicks = hasServerAngleSpan ? (nextSrvTick - startSrvTick) : angleTicks;
  if (!(std::sqrt(distanceSquared) * tickRate <= 4000.0 * eyeTicks)
      || angle * tickRate > 2000.0 * effectiveAngleTicks) {
    result.held = "speed";
    return result;
  }

  const double fraction = std::clamp((serverTick - a.tick) / eyeTicks, 0.0, 1.0);
  const double angleFraction = hasServerAngleSpan
      ? std::clamp((serverTick - startSrvTick) / (nextSrvTick - startSrvTick), 0.0, 1.0)
      : std::clamp((entryTick - startView.tick) / angleTicks, 0.0, 1.0);
  result.fraction = fraction;
  result.offsetZ = static_cast<float>(a.viewOffsetZ + fraction * (b.viewOffsetZ - a.viewOffsetZ));
  for (int axis = 0; axis < 3; ++axis) {
    result.eye[axis] = static_cast<float>(a.origin[axis] + fraction * (b.origin[axis] - a.origin[axis]));
  }
  result.eye[2] += result.offsetZ;
  interp_quat::slerpAnglesDeg(startView.angles, nextView->angles, angleFraction, result.angles);
  if (smoothSpline && nextView >= summary.viewSamples.begin() + 2
      && nextView + 1 < summary.viewSamples.end()) {
    const auto& prev0 = *std::prev(nextView, 2);
    const auto& next2 = *std::next(nextView, 1);
    // Guard against Catmull-Rom overshoot on rapid flicks (>45 deg/tick yaw or >30 deg/tick pitch);
    // fall back to exact spherical slerp so the crosshair stays faithful to real eye angles.
    const bool validWindow = prev0.hasAngles && next2.hasAngles
      && prev0.source == startView.source && next2.source == nextView->source
      && (startView.tick - prev0.tick) > 0 && (next2.tick - nextView->tick) > 0
      && std::abs(wrapAngle180Deg(startView.angles[1] - prev0.angles[1])) <= 45.0
      && std::abs(wrapAngle180Deg(nextView->angles[1] - startView.angles[1])) <= 45.0
      && std::abs(wrapAngle180Deg(next2.angles[1] - nextView->angles[1])) <= 45.0
      && std::abs(wrapAngle180Deg(nextView->angles[0] - startView.angles[0])) <= 30.0
      && std::isfinite(prev0.angles[0]) && std::isfinite(prev0.angles[1])
      && std::isfinite(next2.angles[0]) && std::isfinite(next2.angles[1]);
    if (validWindow) {
      const float pitchSmooth = static_cast<float>(catmullRomCentripetalAngle(
        prev0.angles[0], startView.angles[0], nextView->angles[0], next2.angles[0], angleFraction));
      const float yawSmooth = static_cast<float>(catmullRomCentripetalAngle(
        prev0.angles[1], startView.angles[1], nextView->angles[1], next2.angles[1], angleFraction));
      result.angles[0] = std::clamp(pitchSmooth, -89.0f, 89.0f);
      result.angles[1] = yawSmooth;
    }
  }
  result.held = nullptr;
  return result;
}

} // namespace tf2::native
