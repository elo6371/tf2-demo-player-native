#include "demo_header.h"
#include "entity_transform_track.h"
#include "entity_interp_view.h"
#include "demo_motion_detect.h"
#include "demo_match_timeline.h"
#include "timeline_hud.h"
#include "demo_tick_audit.h"
#include "native_ui.h"
#include "collision_world.h"
#include "gameplay_effects.h"
// task-39: rankPropertyCandidates is the entity model's own suffix matcher and
// ordering, exported so a diagnostic prints what the selection rule would pick
// instead of a second implementation that can drift from it.
#include "entity_model.h"
// task-40: the wearable table needs the item schema (the path route that answers
// most of these instances) and the asset root (only to FIND items_game.txt). The
// probe links tf2_core, so both are already available here.
#include "asset_root.h"
#include "item_schema.h"
#include "wearable_instance.h"
// task-41: the bone merge and the fixture suite that proves the attribution rules
// it consumes. Both are linked into this probe only.
#include "wearable_fixture.h"
#include "grenade_barrel.h"
#include "wearable_pose.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace tf2::native {
// Defined in demo_header_net.cpp: the named reason for the most recent parser
// budget rejection. Declared here rather than in demo_header.h because F0-a is
// scoped to three files; a gate asserts on the name so a future change to a cap
// cannot silently re-use another bound's rejection.
const char* parserBudgetRejectReason();
} // namespace tf2::native

namespace {

std::wstring lastBudgetReason() {
  const char* reason = tf2::native::parserBudgetRejectReason();
  if (reason == nullptr) return std::wstring();
  return std::wstring(reason, reason + std::strlen(reason));
}

std::vector<std::uint8_t> protocol4Fixture(bool includePlayerSlot) {
  std::vector<std::uint8_t> bytes(1072, 0);
  bytes.push_back(3); // dem_synctick, no payload
  bytes.insert(bytes.end(), {0, 0, 0, 0}); // tick
  if (includePlayerSlot) bytes.push_back(0);
  if (includePlayerSlot) {
    bytes.push_back(7); // dem_stop uses a three-byte terminal tick
    bytes.insert(bytes.end(), {0, 0, 0});
  }
  return bytes;
}

bool parseHeaderWithPlaybackTime(float playbackTime) {
  std::vector<std::uint8_t> bytes(1072, 0);
  std::memcpy(bytes.data(), "HL2DEMO\0", 8);
  std::memcpy(bytes.data() + 536, "cp_test", 7);
  std::memcpy(bytes.data() + 1056, &playbackTime, sizeof(playbackTime));
  tf2::native::DemoHeader header;
  return tf2::native::parseDemoHeader(bytes, header);
}

// --- F0-a: synthetic demos for the parser budgets -------------------------
// The three bounds F0-a adds sit on the FILE path, not on the message-stream
// path: an svc_DataTable body arrives as a command-6 block and the playback row
// index comes from a command-2 entry tick, neither of which
// decodeDemoMessageStream ever sees. Rather than invent a private seam, these
// tests build a whole .dem in memory and drive the same three entry points the
// product drives: parseDemoHeader -> indexDemoCommands -> scanKnownDemoMessages.

class BitWriter {
 public:
  // MessageBits::read takes stream bit i from bit (i % 8) of byte (i / 8). A
  // fixture written in any other order is simply read as different bits, so
  // this layout is copied from the reader rather than chosen.
  void put(std::uint32_t value, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
      if (bit_ % 8u == 0) bytes_.push_back(0);
      if (((value >> i) & 1u) != 0u) bytes_.back() |= static_cast<std::uint8_t>(1u << (bit_ % 8u));
      ++bit_;
    }
  }
  void putString(const char* text) {
    for (const char* p = text; *p != 0; ++p) put(static_cast<std::uint32_t>(static_cast<unsigned char>(*p)), 8);
    put(0, 8);
  }
  std::vector<std::uint8_t> take() { return std::move(bytes_); }

 private:
  std::vector<std::uint8_t> bytes_;
  std::size_t bit_ = 0;
};

// A demo the indexer accepts: 1072-byte header, protocol-4 command framing, and
// a three-byte DEM_STOP so the indexer terminates on the real rule instead of
// running off the end.
class SyntheticDemo {
 public:
  SyntheticDemo() {
    bytes_.assign(1072, 0);
    const char signature[8] = {'H', 'L', '2', 'D', 'E', 'M', 'O', 0};
    std::memcpy(bytes_.data(), signature, 8);
    setI32(8, 4);    // demoProtocol 4: every command but DEM_STOP carries a player slot
    setI32(12, 24);  // networkProtocol > 23: svc_CreateStringTable lengths are varints
    std::memcpy(bytes_.data() + 536, "cp_synthetic", 12);
  }
  // Command 2 (packet): cmd, tick, slot, 76-byte cmdinfo + 8 bytes, length, payload.
  void addPacket(std::int32_t tick, const std::vector<std::uint8_t>& payload) {
    beginCommand(2, tick);
    bytes_.insert(bytes_.end(), 84u, 0);  // cmdinfo values are not what these tests read
    appendI32(static_cast<std::int32_t>(payload.size()));
    bytes_.insert(bytes_.end(), payload.begin(), payload.end());
  }
  // Command 6 (svc_DataTable, signon): cmd, tick, slot, length, payload.
  void addDataTableBody(std::int32_t tick, const std::vector<std::uint8_t>& payload) {
    beginCommand(6, tick);
    appendI32(static_cast<std::int32_t>(payload.size()));
    bytes_.insert(bytes_.end(), payload.begin(), payload.end());
  }
  void addStop(std::int32_t tick) {
    bytes_.push_back(7);
    for (int i = 0; i < 3; ++i) bytes_.push_back(static_cast<std::uint8_t>((tick >> (8 * i)) & 0xff));
  }
  const std::vector<std::uint8_t>& bytes() const { return bytes_; }

 private:
  void beginCommand(std::uint8_t command, std::int32_t tick) {
    bytes_.push_back(command);
    appendI32(tick);
    // The player slot comes AFTER the tick: indexDemoCommands reads cmd, then
    // the 4-byte tick (demo_header_core.cpp:120-130), then the protocol-4 slot
    // (:133-140). Writing the slot first does not break the framing -- the two
    // fields are consumed in the same total width -- but the tick then reads as
    // (slot << 24) | (tick << 8) | (tick >> 24), i.e. tick * 256 for slot 0.
    // Every fixture here used tick 0, so only the playback cases noticed.
    bytes_.push_back(0);  // player slot (protocol 4)
  }
  void appendI32(std::int32_t value) {
    const std::uint8_t raw[4] = {static_cast<std::uint8_t>(value & 0xff),
                                 static_cast<std::uint8_t>((value >> 8) & 0xff),
                                 static_cast<std::uint8_t>((value >> 16) & 0xff),
                                 static_cast<std::uint8_t>((value >> 24) & 0xff)};
    bytes_.insert(bytes_.end(), raw, raw + 4);
  }
  void setI32(std::size_t offset, std::int32_t value) { std::memcpy(bytes_.data() + offset, &value, 4); }
  std::vector<std::uint8_t> bytes_;
};

struct SyntheticScan {
  bool headerOk = false;
  bool indexOk = false;
  bool scanOk = false;
  std::string indexError;
  tf2::native::DemoNetworkSummary summary;
};

// scanKnownDemoMessages reads from a path, so the fixture has to reach disk: it
// is the only entry point that runs the command-6 and command-2 paths.
bool scanSyntheticDemo(const std::vector<std::uint8_t>& bytes, SyntheticScan& out) {
  static std::size_t sequence = 0;
  std::error_code error;
  const std::filesystem::path directory = std::filesystem::temp_directory_path(error);
  if (error) return false;
  const std::filesystem::path path = directory
      / ("t85_f0a_" + std::to_string(++sequence) + "_"
         + std::to_string(reinterpret_cast<std::uintptr_t>(&bytes)) + ".dem");
  {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) return false;
  }
  tf2::native::DemoHeader header;
  out.headerOk = tf2::native::parseDemoHeader(bytes, header);
  tf2::native::DemoIndex index;
  out.indexOk = out.headerOk && tf2::native::indexDemoCommands(bytes, header, index);
  out.indexError = index.error;
  if (out.indexOk) {
    out.summary.networkProtocol = header.networkProtocol;
    out.scanOk = tf2::native::scanKnownDemoMessages(path, index, out.summary);
  }
  std::filesystem::remove(path, error);
  return out.indexOk;
}

// A single NOP message: enough for the scan to score the packet as decoded, so
// a fixture that isolates a command-6 body is still a demo with one packet.
const std::vector<std::uint8_t>& nopPacket() {
  static const std::vector<std::uint8_t> payload(1, 0);
  return payload;
}

// A command-6 body naming "count" tables that have no properties. Each table is
// 20 bits -- hasTable(1), needsDecoder(1), empty name(8), propCount(10) -- so a
// flood of 8192 tables is a 20 KB body that still makes the parser keep one
// heap-backed SendTableSchema per 20 bits of input.
std::vector<std::uint8_t> emptyDataTableBody(std::size_t count) {
  BitWriter writer;
  for (std::size_t i = 0; i < count; ++i) {
    writer.put(1, 1);
    writer.put(0, 1);
    writer.put(0, 8);
    writer.put(0, 10);
  }
  writer.put(0, 16);  // server class count; the table loop stops at <= 16 bits left
  return writer.take();
}

// A diamond, not a chain: every non-leaf table carries two DataTable properties
// that both point at the SAME child, so a depth-k pyramid expands to 2^k leaf
// emissions while the body stays a few hundred bytes. A chain would flatten in
// linear time and prove nothing -- this is the shape QA1B-02 measured.
std::vector<std::uint8_t> diamondDataTableBody(std::size_t depth, std::size_t leafProps) {
  BitWriter writer;
  // Root first. Flatten resolves children by name, so the order does not change
  // what the pyramid expands to -- but it does change what a REJECTION leaves
  // behind: only a root-first body can be refused with zero props already
  // counted, which is the invariant the probe pins.
  for (std::size_t level = 0; level <= depth; ++level) {
    writer.put(1, 1);
    writer.put(0, 1);
    writer.putString(("T" + std::to_string(level)).c_str());
    const bool leaf = level == depth;
    writer.put(leaf ? static_cast<std::uint32_t>(leafProps) : 2u, 10);
    if (leaf) {
      for (std::size_t i = 0; i < leafProps; ++i) {
        writer.put(0, 5);   // SendPropType::Int
        writer.putString(("p" + std::to_string(i)).c_str());
        writer.put(0, 16);  // flags
        writer.put(0, 32);  // lowValue
        writer.put(0, 32);  // highValue
        writer.put(1, 7);   // bitCount
      }
    } else {
      const std::string child = "T" + std::to_string(level + 1);
      for (std::uint32_t slot = 0; slot < 2u; ++slot) {
        writer.put(6, 5);  // SendPropType::DataTable
        writer.putString(("c" + std::to_string(slot)).c_str());
        writer.put(0, 16);  // flags: no COLLAPSIBLE(4096), so the child lands in output
        writer.putString(child.c_str());
      }
    }
  }
  writer.put(0, 16);
  return writer.take();
}

// F0-a: the caps under test, copied from where they are defined so the probe can
// pin them exactly instead of merely bounding them. Duplicated on purpose: a cap
// change must make this test fail so it is made in both places consciously.
//   schema count             demo_header_net.cpp:53  kMaxSendTableSchemas
//   per-table flatten props  demo_header_net.cpp:54  kMaxFlattenedPropsPerTable
//   playback rows            demo_header.cpp:36      kMaxPlaybackRows
constexpr std::size_t kExpectedSchemaCap = 4096;
constexpr std::size_t kExpectedFlattenCap = 4096;
constexpr std::int64_t kExpectedMaxRows = 1ll << 21;

// A root that points at "childCount" distinct children, each carrying
// "propsPerChild" Int properties: flattening the root emits the product, so this
// fixture can sit exactly ON the per-table budget (8 x 512 == 4096) and one step
// past it (8 x 513 == 4104) -- the diamond cannot do that, its count is a power
// of two times the leaf size. Root first, so a rejection on it leaves no earlier
// table's props in dataTableFlattenedPropCount.
std::vector<std::uint8_t> fanDataTableBody(std::size_t childCount, std::size_t propsPerChild) {
  BitWriter writer;
  writer.put(1, 1);
  writer.put(0, 1);
  writer.putString("R");
  writer.put(static_cast<std::uint32_t>(childCount), 10);
  for (std::size_t i = 0; i < childCount; ++i) {
    writer.put(6, 5);  // SendPropType::DataTable
    writer.putString(("c" + std::to_string(i)).c_str());
    writer.put(0, 16);
    writer.putString(("C" + std::to_string(i)).c_str());
  }
  for (std::size_t child = 0; child < childCount; ++child) {
    writer.put(1, 1);
    writer.put(0, 1);
    writer.putString(("C" + std::to_string(child)).c_str());
    writer.put(static_cast<std::uint32_t>(propsPerChild), 10);
    for (std::size_t i = 0; i < propsPerChild; ++i) {
      writer.put(0, 5);   // Int
      writer.putString(("p" + std::to_string(i)).c_str());
      writer.put(0, 16);  // flags
      writer.put(0, 32);  // lowValue
      writer.put(0, 32);  // highValue
      writer.put(1, 7);   // bitCount
    }
  }
  writer.put(0, 16);
  return writer.take();
}

int runMotionContinuitySelfTest() {
  using namespace tf2::native;
  DemoNetworkSummary summary;
  summary.serverClassNames = {"CTFPlayer"};
  DemoTickAuditCapture capture;
  capture.enableMotionCensus(true);
  const auto packet = [&](int tick, float x, int life) {
    capture.beginPacket(tick - 100, 2, tick);
    EntityPropertyValue lifeState;
    lifeState.intValue = life;
    capture.observeEntityProperty(summary, tick, 1, 0, "m_lifeState", lifeState);
    EntityPropertyValue origin;
    origin.type = SendPropType::Vector;
    origin.x = x;
    capture.observeEntityProperty(summary, tick, 1, 0, "m_vecOrigin", origin);
    capture.endPacket(summary, tick, true);
  };

  packet(100, 0.0f, 0);
  packet(101, 8.0f, 0);
  capture.resetMotionEntity(1);
  packet(102, 1500.0f, 0);
  packet(103, 1508.0f, 0);
  packet(104, 2208.0f, 0);
  packet(200, 2216.0f, 1);
  packet(267, 2224.0f, 1);
  packet(268, 3024.0f, 1);

  const auto& census = capture.motionCensus();
  const auto report = detectMotionAnomalies(capture.packetRows(), census);
  MotionDetectReport review = report;
  review.anomalies = {{MotionAnomalyKind::Stall, 90, 110, 20, -1, 20.0},
    {MotionAnomalyKind::Teleport, 200, 200, 0, 1, 700.0},
    {MotionAnomalyKind::Teleport, 300, 300, 0, 2, 700.0},
    {MotionAnomalyKind::Teleport, 20200, 20200, 0, 1, 900.0},
    {MotionAnomalyKind::Teleport, 40500, 40500, 0, 1, 700.0}};
  review.hints = {{MotionAnomalyKind::SharpTurn, 300, 300, 0, 2, 185.0}};
  filterMotionReview(review);
  // DET-1: stalls do not live in anomalies, teleports are demoted into hints,
  // and sharp-turn default threshold is 180 deg/tick.
  const bool reviewFiltered = review.anomalies.empty() && review.teleports == 3
      && review.hints.size() == 3 && review.sharpTurns == 0;
  const bool pass = census.moveRates.size() == 3
      && census.moveRates[0].tick == 101 && census.moveRates[1].tick == 103
      && census.moveRates[2].tick == 104 && census.moveExcluded == 1
      && report.thresholds.sharpTurnDegPerTick == 180.0
      && !report.thresholds.rapidFireEnabled
      && report.teleportCandidates == 1 && report.teleports == 1
      && report.anomalies.empty() && reviewFiltered
      && std::any_of(report.hints.begin(), report.hints.end(), [](const auto& row) {
        return row.kind == MotionAnomalyKind::Teleport && row.entity == 1
            && row.startTick == 104 && row.endTick == 104;
      });
  std::cout << "MOTION-CONTINUITY=" << (pass ? "PASS" : "FAIL")
            << " rates=" << census.moveRates.size() << " excluded=" << census.moveExcluded
            << " candidates=" << report.teleportCandidates << " teleports=" << report.teleports
            << " reviewFiltered=" << reviewFiltered << '\n';
  return pass ? 0 : 1;
}

int runPlayerAuditReviewSelfTest() {
  using namespace tf2::native;
  DemoNetworkSummary summary;
  summary.serverClassNames = {"CTFPlayer"};
  summary.userInfos.resize(1);
  summary.userInfoSamples = {{0, 0, 19, "scout"}, {210, 0, 21, "medic"}};
  DemoTickAuditCapture capture;
  capture.enableMotionCensus(true);
  const auto packet = [&](int tick, float angle, int life, std::uint32_t condition) {
    capture.beginPacket(tick, 2, tick);
    EntityPropertyValue value;
    value.intValue = life;
    capture.observeEntityProperty(summary, tick, 1, 0, "m_lifeState", value);
    value.intValue = condition;
    capture.observeEntityProperty(summary, tick, 1, 0, "m_nPlayerCondEx2", value);
    value.type = SendPropType::Float;
    value.x = angle;
    capture.observeEntityProperty(summary, tick, 1, 0, "m_angEyeAngles[0]", value);
    capture.endPacket(summary, tick, true);
  };
  packet(1, 100.0f, 0, 0);
  packet(95, 271.0f, 0, 0);
  packet(96, 100.0f, 0, 1u << 18);
  packet(100, 100.0f, 0, 0);
  packet(101, 250.0f, 0, 0);
  packet(102, 110.0f, 1, 0);
  packet(103, 110.0f, 0, 0);
  capture.resetMotionEntity(1);
  packet(200, 110.0f, 0, 0);
  const auto& census = capture.motionCensus();
  DemoTickAuditReport audit;
  DemoTickAuditHit hit;
  hit.playerEntity = 1;
  hit.kind = "same-frame";
  hit.intervalTicks = 2;
  hit.thresholdTicks = 10;
  hit.serverTick = 105;
  audit.hits.push_back(hit);
  audit.hits.push_back(hit);
  hit.serverTick = 111;
  hit.intervalTicks = 1;
  audit.hits.push_back(hit);
  hit.serverTick = 212;
  audit.hits.push_back(hit);
  // DET-1: RapidFire is disabled by default; OutOfBoundsPitch still qualifies on
  // a single hit without needing >= 2 hits in the sliding window.
  MotionDetectReport defaultReport;
  addPlayerAuditFindings(defaultReport, audit, census, summary);
  filterMotionReview(defaultReport);
  const bool defaultSuppressedRapidFire = defaultReport.anomalies.size() == 1
      && defaultReport.anomalies[0].kind == MotionAnomalyKind::OutOfBoundsPitch;

  MotionDetectThresholds rfEnabled;
  rfEnabled.rapidFireEnabled = true;
  MotionDetectReport report;
  report.thresholds = rfEnabled;
  addPlayerAuditFindings(report, audit, census, summary, rfEnabled);
  filterMotionReview(report);
  audit.fuseTripped = true;
  MotionDetectReport fused;
  fused.thresholds = rfEnabled;
  addPlayerAuditFindings(fused, audit, census, summary, rfEnabled);
  filterMotionReview(fused);
  // Entity 1 OOB pitch (100..101) merges with RapidFire (105..111) into 1 moment
  // (100..111 <= 132 tick gap), while entity 1 at tick 212 (userId 21 != 19) is
  // filtered out because a single RapidFire hit for userId 21 fails >= 2 window.
  const bool pass = defaultSuppressedRapidFire
      && census.outOfBoundsPitch.size() == 2 && report.anomalies.size() == 1
      && census.outOfBoundsPitch[0].tick == 100 && census.outOfBoundsPitch[1].tick == 101
      && report.anomalies[0].kind == MotionAnomalyKind::OutOfBoundsPitch
      && report.anomalies[0].startTick == 100 && report.anomalies[0].endTick == 111
      && report.anomalies[0].metric == 110.0
      && report.momentsMerged >= 2 && report.playersFilteredOut == 1
      && fused.anomalies.size() == 1 && fused.anomalies[0].kind == MotionAnomalyKind::OutOfBoundsPitch;
  std::cout << "PLAYER-AUDIT-REVIEW=" << (pass ? "PASS" : "FAIL")
            << " pitchSamples=" << census.outOfBoundsPitch.size() << " rows=" << report.anomalies.size()
            << " fuseRows=" << fused.anomalies.size();
  for (const auto& sample : census.outOfBoundsPitch) {
    std::cout << " pitch@" << sample.tick << "=" << sample.perTick;
  }
  for (const auto& row : report.anomalies) {
    std::cout << " row@" << row.startTick << ":" << static_cast<int>(row.kind);
  }
  std::cout << '\n';

  // ---- T9.1-T9.5 synthetic anomaly & whitelist suite ----
  bool t9Pass = true;
  // 1) T9.1 yaw wrap + AuditContextGuard negative fixtures
  const float yawWrap = AuditContextGuard::normalizeYawDelta(179.0f, -179.0f);
  if (std::fabs(std::fabs(yawWrap) - 2.0f) > 0.01f) t9Pass = false;

  DemoNetworkSummary negSummary;
  negSummary.serverClassNames = {"CTFPlayer", "CObjectTeleporter"};
  negSummary.userInfos.resize(2);
  negSummary.userInfoSamples = {{0, 0, 101, "scout1"}, {0, 1, 102, "enemy1"}};
  negSummary.gameEvents.push_back({150, 1, "teamplay_round_start", {}});
  negSummary.gameEvents.push_back({200, 2, "player_teleported", {{"userid", "101"}}});
  negSummary.gameEvents.push_back({300, 3, "player_spawn", {{"userid", "101"}}});

  DemoTickAuditCapture negCap;
  negCap.enableMotionCensus(true);
  const auto pushNeg = [&](int tick, float x, float y, float z, float yaw, std::uint32_t condEx2) {
    negCap.beginPacket(tick, 2, tick);
    EntityPropertyValue v;
    v.intValue = 0;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_lifeState", v);
    v.intValue = 2;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_iTeamNum", v);
    v.intValue = condEx2;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_nPlayerCondEx2", v);
    v.type = SendPropType::Vector;
    v.x = x; v.y = y; v.z = z;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_vecOrigin", v);
    v.type = SendPropType::Float;
    v.x = z;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_vecOrigin[2]", v);
    v.x = 0.0f;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_angEyeAngles[0]", v);
    v.x = yaw;
    negCap.observeEntityProperty(negSummary, tick, 1, 0, "m_angEyeAngles[1]", v);
    negCap.endPacket(negSummary, tick, true);
  };
  pushNeg(149, 0.0f, 0.0f, 0.0f, 179.0f, 0);
  pushNeg(150, 900.0f, 0.0f, 0.0f, -179.0f, 0);   // round switch + 2deg yaw wrap
  pushNeg(199, 900.0f, 0.0f, 0.0f, 0.0f, 0);
  pushNeg(200, 1800.0f, 0.0f, 0.0f, 180.0f, 0);   // teleporter
  pushNeg(299, 1800.0f, 0.0f, 0.0f, 0.0f, 0);
  pushNeg(300, 100.0f, 0.0f, 0.0f, 90.0f, 0);     // respawn
  pushNeg(400, 100.0f, 0.0f, 0.0f, 0.0f, 1u << 17);
  pushNeg(401, 250.0f, 0.0f, 100.0f, 0.0f, 1u << 17);  // blast-jump < 256u/tick
  const auto negRep = detectMotionAnomalies(negCap.packetRows(), negCap.motionCensus(), {}, &negSummary);
  if (!negRep.anomalies.empty() || negRep.teleports != 0 || negRep.sharpTurns != 0) t9Pass = false;

  // 2) T9.2 Synthetic positive fixtures (Silent Aim, Aim Lock, Triggerbot, Bhop, OOB Pitch)
  DemoNetworkSummary posSummary;
  posSummary.serverClassNames = {"CTFPlayer"};
  posSummary.userInfos.resize(2);
  posSummary.userInfos[0].entryIndex = 0;
  posSummary.userInfos[0].entityIndex = 1;
  posSummary.userInfos[0].userId = 201;
  posSummary.userInfos[0].name = "cheater";
  posSummary.userInfos[1].entryIndex = 1;
  posSummary.userInfos[1].entityIndex = 2;
  posSummary.userInfos[1].userId = 202;
  posSummary.userInfos[1].name = "target";
  posSummary.userInfoSamples = {{0, 0, 201, "cheater"}, {0, 1, 202, "target"}};

  DemoMotionCensus posCensus;
  const auto addSample = [&](int tick, int ent, float x, float y, float z,
      float pitch, float yaw, int team, std::uint32_t flags) {
    DemoMotionTickSample s;
    s.tick = tick;
    s.entity = ent;
    s.x = x; s.y = y; s.z = z;
    s.pitch = pitch; s.yaw = yaw;
    s.team = team;
    s.flags = flags;
    posCensus.playerSamples.push_back(s);
  };
  // Negative control: 8-bit quantized +/-90.0 deg pitch must NOT trigger OutOfBoundsPitch
  posCensus.outOfBoundsPitch.push_back({90.0f, 1, 450});
  posCensus.outOfBoundsPitch.push_back({-90.0f, 1, 451});
  // Negative control: uncorroborated 1-tick 85 deg flick (no fire/hit) must NOT trigger SilentAim
  addSample(460, 1, 0.0f, 0.0f, 0.0f, 0.0f, 85.0f, 2, 1u);
  addSample(461, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
  addSample(462, 1, 0.0f, 0.0f, 0.0f, 0.0f, 85.0f, 2, 1u);
  for (int t = 460; t <= 462; ++t) addSample(t, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
  // Silent aim at tick 502 (snap 118 deg to enemy at (500,0,0), snap back at 503) + hit
  addSample(500, 1, 0.0f, 0.0f, 0.0f, 0.0f, 118.0f, 2, 1u);
  addSample(501, 1, 0.0f, 0.0f, 0.0f, 0.0f, 118.0f, 2, 1u);
  addSample(502, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
  addSample(503, 1, 0.0f, 0.0f, 0.0f, 0.0f, 118.0f, 2, 1u);
  for (int t = 500; t <= 503; ++t) addSample(t, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
  posSummary.gameEvents.push_back({502, 1, "player_hurt", {{"attacker", "201"}, {"userid", "202"}, {"crit", "1"}}});

  // AimLock: ticks 600..616 (17 ticks) tracking enemy moving laterally at (500, y)
  for (int t = 600; t <= 616; ++t) {
    const float ey = static_cast<float>((t - 600) * 10);
    const float aimYaw = static_cast<float>(std::atan2(ey, 500.0) * 180.0 / 3.14159265358979323846);
    addSample(t, 1, 0.0f, 0.0f, 0.0f, 0.0f, aimYaw, 2, 1u);
    addSample(t, 2, 500.0f, ey, 0.0f, 0.0f, 180.0f, 3, 1u);
  }
  posSummary.gameEvents.push_back({610, 2, "player_hurt", {{"attacker", "201"}, {"userid", "202"}}});

  // Triggerbot: 4 corroborated instances (ticks 702, 722, 742, 762) at 500 HU with player_hurt
  for (int base : {700, 720, 740, 760}) {
    addSample(base, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
    addSample(base, 2, 500.0f, 60.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
    addSample(base + 1, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
    addSample(base + 1, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
    addSample(base + 2, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
    addSample(base + 2, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
    posCensus.fireBullets.push_back({base + 2, 1, 0.0f, 0.0f, 64.0f, 0.0f, 0.0f});
    posSummary.gameEvents.push_back({base + 2, 10, "player_hurt", {{"attacker", "201"}, {"userid", "202"}}});
  }

  // WallPreAim: ticks 900..1000 (101 ticks > 1.5s) aiming at enemy behind solid wall [200..264], then peek at 1001
  for (int t = 900; t <= 1000; ++t) {
    addSample(t, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
    addSample(t, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
  }
  addSample(1001, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
  addSample(1001, 2, 180.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3, 1u);
  posSummary.gameEvents.push_back({1002, 3, "player_hurt", {{"attacker", "201"}, {"userid", "202"}}});

  // Bhop: 8 consecutive perfect hops (FL_ONGROUND 0->1->0 within 1 tick)
  int bt = 800;
  for (int hop = 0; hop < 8; ++hop) {
    addSample(bt, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 0u);
    addSample(bt + 1, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 1u);
    addSample(bt + 2, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2, 0u);
    bt += 3;
  }

  CollisionWorld wallWorld;
  wallWorld.planes.push_back({{1.0f, 0.0f, 0.0f}, 100.0f});
  wallWorld.boxes.push_back({{200.0f, -128.0f, -128.0f}, {264.0f, 128.0f, 128.0f}, kContentsSolid});
  wallWorld.brushes.push_back({0, 0, kContentsSolid, 0});
  wallWorld.leafBrushes.push_back(0);
  wallWorld.leafs.push_back({0, 0, 1});
  wallWorld.nodes.push_back({0, {-1, -1}});
  MotionDetectReport posRep = detectMotionAnomalies({}, posCensus, {}, &posSummary, &wallWorld);
  filterMotionReview(posRep);
  const auto hasKind = [&](MotionAnomalyKind k, AnomalySeverity minSev) {
    return std::any_of(posRep.anomalies.begin(), posRep.anomalies.end(), [&](const MotionAnomaly& a) {
      return a.kind == k && a.severity >= minSev && a.confidence > 0 && !a.contextTag.empty();
    });
  };
  const bool sawSilent = hasKind(MotionAnomalyKind::SilentAim, AnomalySeverity::High);
  const bool sawAimLock = hasKind(MotionAnomalyKind::AimLock, AnomalySeverity::High);
  const bool sawTrigger = hasKind(MotionAnomalyKind::Triggerbot, AnomalySeverity::Medium);
  const bool sawBhop = hasKind(MotionAnomalyKind::BhopWarp, AnomalySeverity::Medium);
  const bool sawWall = hasKind(MotionAnomalyKind::WallPreAim, AnomalySeverity::Low);
  const bool sawOobPitchFp = hasKind(MotionAnomalyKind::OutOfBoundsPitch, AnomalySeverity::Low);
  const bool sawUncorrobSilentFp = std::any_of(posRep.anomalies.begin(), posRep.anomalies.end(), [](const MotionAnomaly& a) {
    return a.kind == MotionAnomalyKind::SilentAim && a.startTick < 490;
  });
  if (!sawSilent || !sawAimLock || !sawTrigger || !sawBhop || !sawWall || sawOobPitchFp || sawUncorrobSilentFp) t9Pass = false;

  // 3) T9.4 Review Mode seek lead, verdicts, Markdown/JSON export, and 3D overlay
  const bool seekOk = analysisReviewSeekTick(1000) == 868 && analysisReviewSeekTick(50) == 0;
  AnomalyReviewSession revSess;
  revSess.demoName = "synthetic_test.dem";
  UiMotionAnomaly uiAnom;
  uiAnom.kind = 5;
  uiAnom.startTick = 502;
  uiAnom.endTick = 503;
  uiAnom.entity = 1;
  uiAnom.metric = 118.0;
  uiAnom.severity = 2;
  uiAnom.confidence = 95;
  uiAnom.contextTag = "[1t snap | d118deg | HS]";
  revSess.items.push_back({uiAnom, "cheater", "[U:1:201]", ReviewVerdict::Unreviewed, ""});
  revSess.setVerdict(0, ReviewVerdict::Confirm, "verified 1t snap");
  const std::string md = revSess.exportMarkdown();
  const std::string js = revSess.exportJson();
  const ReviewOverlayState ov = buildReviewOverlayState(uiAnom, 502, {10.0f, 180.0f, 10.0f});
  const bool revOk = seekOk && md.find("silent-aim") != std::string::npos
      && js.find("\"verdict\": \"confirm\"") != std::string::npos
      && ov.active && ov.hasSilentSnapIndicator && ov.waveform.size() == 31;
  if (!revOk) t9Pass = false;

  // 4) DET-2 Negative-control regression suite (no false positives on legit play)
  {
    DemoMotionCensus fpCensus;
    const auto addFp = [&](int tick, int ent, float x, float y, float z, float pitch, float yaw, int team) {
      DemoMotionTickSample s;
      s.tick = tick; s.entity = ent; s.x = x; s.y = y; s.z = z;
      s.pitch = pitch; s.yaw = yaw; s.team = team; s.flags = 1u;
      fpCensus.playerSamples.push_back(s);
    };
    // (a) 8 non-consecutive 180-deg turns separated by 10 ticks -> must NOT fire Spinbot
    for (int t = 100; t <= 200; ++t) {
      const float yaw = ((t % 10) == 0) ? 180.0f : 0.0f;
      addFp(t, 1, 0.0f, 0.0f, 0.0f, 0.0f, yaw, 2);
    }
    // (b) 3 active flick-shots (player moves crosshair 20deg onto enemy and fires) -> must NOT fire Triggerbot
    for (int base : {300, 330, 360}) {
      addFp(base, 1, 0.0f, 0.0f, 0.0f, 0.0f, 20.0f, 2);
      addFp(base, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3);
      addFp(base + 1, 1, 0.0f, 0.0f, 0.0f, 0.0f, 10.0f, 2);
      addFp(base + 1, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3);
      addFp(base + 2, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2);
      addFp(base + 2, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3);
      fpCensus.fireBullets.push_back({base + 2, 1, 0.0f, 0.0f, 64.0f, 0.0f, 0.0f});
    }
    // (c) Uncorroborated 18-deg mouse jitter with no shot fired -> must NOT fire SilentAim
    addFp(500, 1, 0.0f, 0.0f, 0.0f, 0.0f, 18.0f, 2);
    addFp(501, 1, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2);
    addFp(502, 1, 0.0f, 0.0f, 0.0f, 0.0f, 18.0f, 2);
    for (int t = 500; t <= 502; ++t) addFp(t, 2, 500.0f, 0.0f, 0.0f, 0.0f, 180.0f, 3);

    DemoNetworkSummary fpSum;
    fpSum.serverClassNames = {"CTFPlayer"};
    fpSum.userInfos = posSummary.userInfos;
    fpSum.userInfoSamples = posSummary.userInfoSamples;
    // Splash/afterburn damage with no bullet fire must NOT fire Triggerbot
    for (int t : {400, 420, 440}) {
      fpSum.gameEvents.push_back({t, 1, "player_hurt", {{"attacker", "201"}, {"userid", "202"}}});
    }
    MotionDetectReport fpRep = detectMotionAnomalies({}, fpCensus, {}, &fpSum);
    filterMotionReview(fpRep);
    if (!fpRep.anomalies.empty()) t9Pass = false;
  }
  std::cout << "T9-SYNTHETIC-SUITE=" << (t9Pass ? "PASS" : "FAIL")
            << " yawWrap=" << yawWrap
            << " negAnom=" << negRep.anomalies.size()
            << " silentAim=" << (sawSilent ? 1 : 0)
            << " aimLock=" << (sawAimLock ? 1 : 0)
            << " triggerbot=" << (sawTrigger ? 1 : 0)
            << " bhop=" << (sawBhop ? 1 : 0)
            << " wall=" << (sawWall ? 1 : 0)
            << " review=" << (revOk ? 1 : 0) << '\n';
  return (pass && t9Pass) ? 0 : 1;
}

int runPlayerAuditReviewCorpus(int argc, wchar_t** argv) {
  using namespace tf2::native;
  std::size_t demos = 0;
  std::size_t totalHigh = 0;
  bool allOk = true;
  for (int i = 2; i < argc; ++i) {
    const std::filesystem::path demoPath(argv[i]);
    std::ifstream file(demoPath, std::ios::binary | std::ios::ate);
    if (!file) {
      std::cout << "player-audit-review: demo=" << demoPath.filename().string()
                << " error=open_failed\n";
      allOk = false;
      continue;
    }
    const auto sz = file.tellg();
    if (sz <= 0) {
      std::cout << "player-audit-review: demo=" << demoPath.filename().string()
                << " error=empty_file\n";
      allOk = false;
      continue;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(bytes.data()), sz);
    DemoHeader header;
    DemoIndex index;
    if (!parseDemoHeader(bytes, header) || !indexDemoCommands(bytes, header, index)) {
      std::cout << "player-audit-review: demo=" << demoPath.filename().string()
                << " error=" << (index.error.empty() ? "parse_failed" : index.error) << '\n';
      allOk = false;
      continue;
    }
    DemoNetworkSummary summary;
    summary.networkProtocol = header.networkProtocol;
    DemoTickAuditCapture capture;
    capture.enableMotionCensus(true);
    summary.tickAuditCapture = &capture;
    if (!scanKnownDemoMessages(demoPath, index, summary)) {
      std::cout << "player-audit-review: demo=" << demoPath.filename().string()
                << " scanError=scan_failed\n";
      allOk = false;
      continue;
    }
    const DemoTickAuditReport audit = auditDemoTicks(header, index, &capture);
    MotionDetectReport report = detectMotionAnomalies(
        capture.packetRows(), capture.motionCensus(), {}, &summary);
    addPlayerAuditFindings(report, audit, capture.motionCensus(), summary);
    filterMotionReview(report);
    std::size_t high = 0, med = 0, low = 0;
    for (const auto& a : report.anomalies) {
      if (a.severity == AnomalySeverity::High) ++high;
      else if (a.severity == AnomalySeverity::Medium) ++med;
      else ++low;
      std::cout << "  review-anom: kind=" << static_cast<int>(a.kind)
                << " sev=" << static_cast<int>(a.severity)
                << " conf=" << a.confidence
                << " tick=" << a.startTick << ".." << a.endTick
                << " ent=" << a.entity << " metric=" << a.metric
                << " tag=" << a.contextTag << std::endl;
    }
    totalHigh += high;
    ++demos;
    std::cout << "player-audit-review: demo=" << demoPath.filename().string()
              << " high=" << high << " medium=" << med << " low=" << low
              << " teleports=" << report.teleports << " sharpTurns=" << report.sharpTurns
              << " wlRespawn=" << report.whitelistedRespawns
              << " wlTp=" << report.whitelistedTeleports
              << " wlRound=" << report.whitelistedRoundSwitches
              << " wlPvs=" << report.whitelistedPvsOrGaps
              << " wlBlast=" << report.whitelistedBlastJumps
              << " wlView=" << report.whitelistedViewSwitches << '\n';
  }
  const bool pass = allOk && demos > 0 && totalHigh == 0;
  std::cout << "PLAYER-AUDIT-REVIEW-CORPUS=" << (pass ? "PASS" : "FAIL")
            << " demos=" << demos << " high=" << totalHigh << '\n';
  return pass ? 0 : 1;
}

int runParserBoundsSelfTest() {
  tf2::native::DemoHeader header;
  header.valid = true;
  header.demoProtocol = 4;

  const auto malformedBytes = protocol4Fixture(false);
  tf2::native::DemoIndex malformed;
  const bool malformedOk = tf2::native::indexDemoCommands(malformedBytes, header, malformed);
  const bool rejectedMissingSlot = !malformedOk
      && malformed.error == "truncated player slot" && malformed.entries.empty();

  const auto validBytes = protocol4Fixture(true);
  tf2::native::DemoIndex valid;
  const bool validOk = tf2::native::indexDemoCommands(validBytes, header, valid);
  const bool acceptedControl = validOk && valid.valid && valid.entries.size() == 2;
  const bool rejectedNanTime = !parseHeaderWithPlaybackTime(
      std::numeric_limits<float>::quiet_NaN());
  const bool rejectedInfiniteTime = !parseHeaderWithPlaybackTime(
      std::numeric_limits<float>::infinity());
  const bool acceptedFiniteTime = parseHeaderWithPlaybackTime(30.0f);

  // F0-a case 1 (QA1B-01): 8192 tables in one 20 KB command-6 body. The red
  // reading is "the parser accepted all of them" -- the count grows with the
  // input and never stops; nothing here needs the 3.4 GB the defect could reach.
  constexpr std::size_t kSchemaFloodTables = 8192;
  SyntheticDemo schemaFloodDemo;
  schemaFloodDemo.addDataTableBody(0, emptyDataTableBody(kSchemaFloodTables));
  schemaFloodDemo.addPacket(0, nopPacket());
  schemaFloodDemo.addStop(0);
  SyntheticScan schemaFlood;
  const bool schemaFloodBuilt = scanSyntheticDemo(schemaFloodDemo.bytes(), schemaFlood);
  // Read the reason before the next scan resets it. The count is pinned to the
  // cap itself: "fewer than I sent" would pass for any cap at all between the
  // control and the flood, which is exactly what this test must not allow.
  const std::wstring schemaFloodReason = lastBudgetReason();
  const bool rejectedSchemaFlood = schemaFloodBuilt
      && schemaFlood.summary.malformedPackets > 0
      && schemaFlood.summary.dataTableDefinitionCount == kExpectedSchemaCap
      && schemaFloodReason == L"datatable-schema-cap";

  // Positive control: exactly cap tables must still be accepted -- a cap that is
  // off by one, or arbitrarily small, fails here instead of passing quietly.
  constexpr std::size_t kSchemaControlTables = kExpectedSchemaCap;
  SyntheticDemo schemaControlDemo;
  schemaControlDemo.addDataTableBody(0, emptyDataTableBody(kSchemaControlTables));
  schemaControlDemo.addPacket(0, nopPacket());
  schemaControlDemo.addStop(0);
  SyntheticScan schemaControl;
  const bool schemaControlBuilt = scanSyntheticDemo(schemaControlDemo.bytes(), schemaControl);
  const bool acceptedSchemaControl = schemaControlBuilt && schemaControl.indexOk
      && schemaControl.summary.malformedPackets == 0
      && schemaControl.summary.dataTableDefinitionCount == kSchemaControlTables
      && lastBudgetReason().empty();

  // F0-a case 2 (QA1B-02): depth-12 diamond, four props per leaf -> 16384 props
  // emitted for one root table, from a body under 400 bytes. A budget has to
  // bite below that 2^12 emission; the red reading is the emitted count itself,
  // so the test does not pin whichever constant the fix chooses.
  constexpr std::size_t kDiamondDepth = 12;
  constexpr std::size_t kDiamondLeafProps = 4;
  SyntheticDemo diamondDemo;
  diamondDemo.addDataTableBody(0, diamondDataTableBody(kDiamondDepth, kDiamondLeafProps));
  diamondDemo.addPacket(0, nopPacket());
  diamondDemo.addStop(0);
  SyntheticScan diamond;
  const bool diamondBuilt = scanSyntheticDemo(diamondDemo.bytes(), diamond);
  // Root first is what makes the zero below an invariant rather than a coincidence:
  // the root is table 0, so its refusal happens before any other table's props are
  // counted. The whole packet is abandoned (naming a reason and leaving the table
  // half-filled would be a wrong answer, not a smaller one).
  const std::wstring diamondReason = lastBudgetReason();
  const bool rejectedDiamondBudget = diamondBuilt
      && diamond.summary.malformedPackets > 0
      && diamond.summary.dataTableFlattenedPropCount == 0
      && diamondReason == L"datatable-flatten-budget";

  // Positive control at depth 3: 32 props, which no reasonable budget rejects.
  SyntheticDemo diamondControlDemo;
  diamondControlDemo.addDataTableBody(0, diamondDataTableBody(3, kDiamondLeafProps));
  diamondControlDemo.addPacket(0, nopPacket());
  diamondControlDemo.addStop(0);
  SyntheticScan diamondControl;
  const bool diamondControlBuilt = scanSyntheticDemo(diamondControlDemo.bytes(), diamondControl);
  const bool acceptedDiamondControl = diamondControlBuilt && diamondControl.indexOk
      && diamondControl.summary.malformedPackets == 0
      && diamondControl.summary.dataTableFlattenedPropCount > 0
      && lastBudgetReason().empty();

  // F0-a: the per-table budget pinned from both sides. The diamond can only reach
  // it as a power of two times the leaf size, so it cannot show that the boundary
  // is where it claims to be. Eight children of 512 props put the root at exactly
  // 4096 (accepted, all of them kept) and eight of 513 at 4104 (refused, nothing
  // counted).
  SyntheticDemo flattenEdgeDemo;
  flattenEdgeDemo.addDataTableBody(0, fanDataTableBody(8, kExpectedFlattenCap / 8));
  flattenEdgeDemo.addPacket(0, nopPacket());
  flattenEdgeDemo.addStop(0);
  SyntheticScan flattenEdge;
  const bool flattenEdgeBuilt = scanSyntheticDemo(flattenEdgeDemo.bytes(), flattenEdge);
  const std::wstring flattenEdgeReason = lastBudgetReason();
  const bool acceptedFlattenEdge = flattenEdgeBuilt && flattenEdge.indexOk
      && flattenEdge.summary.malformedPackets == 0
      && flattenEdge.summary.sendTableSchemas.size() == 9u
      && flattenEdge.summary.sendTableSchemas[0].flattenedProps.size() == kExpectedFlattenCap
      && flattenEdgeReason.empty();

  SyntheticDemo flattenOverDemo;
  flattenOverDemo.addDataTableBody(0, fanDataTableBody(8, kExpectedFlattenCap / 8 + 1));
  flattenOverDemo.addPacket(0, nopPacket());
  flattenOverDemo.addStop(0);
  SyntheticScan flattenOver;
  const bool flattenOverBuilt = scanSyntheticDemo(flattenOverDemo.bytes(), flattenOver);
  const std::wstring flattenOverReason = lastBudgetReason();
  const bool rejectedFlattenOver = flattenOverBuilt
      && flattenOver.summary.malformedPackets > 0
      && flattenOver.summary.dataTableFlattenedPropCount == 0
      && flattenOverReason == L"datatable-flatten-budget";

  // F0-a case 3 (QA1B-03): the second data entry tick names playback row
  // 2097160. The defect is that this number sizes three vectors, so the red
  // reading is the row count, not the 12.9 GB an int32-max tick would ask for.
  constexpr std::int32_t kPlaybackProbeTick = (1 << 21) + 8;
  SyntheticDemo rowFloodDemo;
  rowFloodDemo.addPacket(0, nopPacket());
  rowFloodDemo.addPacket(kPlaybackProbeTick, nopPacket());
  rowFloodDemo.addStop(kPlaybackProbeTick);
  SyntheticScan rowFlood;
  const bool rowFloodBuilt = scanSyntheticDemo(rowFloodDemo.bytes(), rowFlood);
  // One row: the good entry at tick 0. Two rows would mean the bad entry was
  // sized before being refused, which is the allocation the cap exists to stop.
  const std::wstring rowFloodReason = lastBudgetReason();
  const bool rejectedPlaybackRows = rowFloodBuilt
      && rowFlood.summary.malformedPackets > 0
      && rowFlood.summary.packetServerTicks.size() == 1u
      && rowFloodReason == L"playback-row-cap";

  // Positive control: a 100-tick span must still index row 100 exactly.
  SyntheticDemo rowControlDemo;
  rowControlDemo.addPacket(0, nopPacket());
  rowControlDemo.addPacket(100, nopPacket());
  rowControlDemo.addStop(100);
  SyntheticScan rowControl;
  const bool rowControlBuilt = scanSyntheticDemo(rowControlDemo.bytes(), rowControl);
  const bool acceptedPlaybackControl = rowControlBuilt && rowControl.indexOk
      && rowControl.summary.malformedPackets == 0
      && rowControl.summary.packetServerTicks.size() == 101u
      && lastBudgetReason().empty();

  // The last legal row and the first illegal one. With the cap read as a row
  // COUNT, index cap - 1 needs exactly cap rows and must be kept, while index cap
  // needs cap + 1 and must be refused -- a ">" test accepts the second case and
  // lets one row past the budget.
  SyntheticDemo rowEdgeDemo;
  rowEdgeDemo.addPacket(0, nopPacket());
  rowEdgeDemo.addPacket(static_cast<std::int32_t>(kExpectedMaxRows - 2), nopPacket());
  rowEdgeDemo.addStop(static_cast<std::int32_t>(kExpectedMaxRows - 2));
  SyntheticScan rowEdge;
  const bool rowEdgeBuilt = scanSyntheticDemo(rowEdgeDemo.bytes(), rowEdge);
  const std::wstring rowEdgeReason = lastBudgetReason();
  const bool acceptedPlaybackEdge = rowEdgeBuilt && rowEdge.indexOk
      && rowEdge.summary.malformedPackets == 0
      && rowEdge.summary.packetServerTicks.size() == static_cast<std::size_t>(kExpectedMaxRows - 1)
      && rowEdgeReason.empty();

  SyntheticDemo rowAtCapDemo;
  rowAtCapDemo.addPacket(0, nopPacket());
  rowAtCapDemo.addPacket(static_cast<std::int32_t>(kExpectedMaxRows), nopPacket());
  rowAtCapDemo.addStop(static_cast<std::int32_t>(kExpectedMaxRows));
  SyntheticScan rowAtCap;
  const bool rowAtCapBuilt = scanSyntheticDemo(rowAtCapDemo.bytes(), rowAtCap);
  const std::wstring rowAtCapReason = lastBudgetReason();
  const bool rejectedPlaybackAtCap = rowAtCapBuilt
      && rowAtCap.summary.malformedPackets > 0
      && rowAtCap.summary.packetServerTicks.size() == 1u
      && rowAtCapReason == L"playback-row-cap";

  std::wcout << L"parser_bounds_selftest missing_slot_rejected=" << (rejectedMissingSlot ? 1 : 0)
             << L" valid_control=" << (acceptedControl ? 1 : 0)
             << L" nan_time_rejected=" << (rejectedNanTime ? 1 : 0)
             << L" infinite_time_rejected=" << (rejectedInfiniteTime ? 1 : 0)
             << L" finite_time_control=" << (acceptedFiniteTime ? 1 : 0)
             << L" malformed_error=" << std::wstring(malformed.error.begin(), malformed.error.end())
             << L" valid_entries=" << valid.entries.size()
             << L" datatable_schema_flood_rejected=" << (rejectedSchemaFlood ? 1 : 0)
             << L" datatable_schema_flood_tables=" << schemaFlood.summary.dataTableDefinitionCount
             << L" datatable_schema_control=" << (acceptedSchemaControl ? 1 : 0)
             << L" datatable_flatten_budget_rejected=" << (rejectedDiamondBudget ? 1 : 0)
             << L" datatable_flatten_props=" << diamond.summary.dataTableFlattenedPropCount
             << L" datatable_flatten_control=" << (acceptedDiamondControl ? 1 : 0)
             << L" playback_row_cap_rejected=" << (rejectedPlaybackRows ? 1 : 0)
             << L" playback_rows=" << rowFlood.summary.packetServerTicks.size()
             << L" playback_row_control=" << (acceptedPlaybackControl ? 1 : 0)
             << L" datatable_flatten_edge=" << (acceptedFlattenEdge ? 1 : 0)
             << L" datatable_flatten_over_rejected=" << (rejectedFlattenOver ? 1 : 0)
             << L" playback_row_edge=" << (acceptedPlaybackEdge ? 1 : 0)
             << L" playback_row_at_cap_rejected=" << (rejectedPlaybackAtCap ? 1 : 0)
             << L" datatable_schema_flood_reason=" << schemaFloodReason
             << L" datatable_flatten_reason=" << diamondReason
             << L" datatable_flatten_over_reason=" << flattenOverReason
             << L" playback_row_reason=" << rowFloodReason
             << L" playback_row_at_cap_reason=" << rowAtCapReason << L'\n';
  return rejectedMissingSlot && acceptedControl && rejectedNanTime
      && rejectedInfiniteTime && acceptedFiniteTime && rejectedSchemaFlood
      && acceptedSchemaControl && rejectedDiamondBudget && acceptedDiamondControl
      && acceptedFlattenEdge && rejectedFlattenOver && rejectedPlaybackRows
      && acceptedPlaybackControl && acceptedPlaybackEdge && rejectedPlaybackAtCap ? 0 : 1;
}

// task-39 gate: the reading rules a wearable row needs, expressed the way the
// entity model already expresses them. rankPropertyCandidates is the selection
// rule's own suffix matcher and ordering, so the slot a row prints is the slot
// the rule would pick -- a second matcher here could drift from it and the drift
// would be invisible exactly when the rule is the thing under test. Properties are
// stored table-qualified ("DT_BaseEntity.m_nModelIndex"), so nothing may be looked
// up by exact key.
const tf2::native::EntityPropertyValue* rankedValue(const tf2::native::EntityState& state,
                                                    const char* suffix, std::string* name) {
  const std::vector<tf2::native::PropertyCandidate> ranked =
      tf2::native::rankPropertyCandidates(state, suffix);
  if (ranked.empty()) return nullptr;
  const auto found = state.properties.find(ranked.front().name);
  if (found == state.properties.end()) return nullptr;
  if (name != nullptr) *name = found->first;
  return &found->second;
}

// The Float/Int coercion readIntSlot applies: a prop can arrive as either type and
// only the type decides which field holds the reading.
bool rankedInt(const tf2::native::EntityState& state, const char* suffix, std::int64_t& out) {
  const tf2::native::EntityPropertyValue* value = rankedValue(state, suffix, nullptr);
  if (value == nullptr) return false;
  out = value->type == tf2::native::SendPropType::Float
      ? static_cast<std::int64_t>(value->x) : value->intValue;
  return true;
}

// Vector / VectorXY only. VectorXY drops z on the wire, so z is read from the
// "<base>[2]" sibling the way readVectorProperty does, and the caller is told when
// that sibling is absent rather than handed a zero dressed up as a reading.
bool rankedVector(const tf2::native::EntityState& state, const char* suffix, float out[3],
                  bool* complete) {
  if (complete != nullptr) *complete = true;
  const std::vector<tf2::native::PropertyCandidate> ranked =
      tf2::native::rankPropertyCandidates(state, suffix);
  for (const tf2::native::PropertyCandidate& candidate : ranked) {
    const auto found = state.properties.find(candidate.name);
    if (found == state.properties.end()) continue;
    const tf2::native::EntityPropertyValue& value = found->second;
    if (value.type != tf2::native::SendPropType::Vector
        && value.type != tf2::native::SendPropType::VectorXY) continue;
    const bool carriesZ = value.type == tf2::native::SendPropType::Vector;
    out[0] = value.x;
    out[1] = value.y;
    out[2] = carriesZ ? value.z : 0.0f;
    if (!carriesZ) {
      const std::string scalar = std::string(suffix) + "[2]";
      std::int64_t fallback = 0;
      if (!rankedInt(state, scalar.c_str(), fallback)) {
        if (complete != nullptr) *complete = false;
      } else {
        out[2] = static_cast<float>(fallback);
      }
    }
    return true;
  }
  return false;
}

// classId -> class name. serverClassSchemas carries an explicit id; the positional
// serverClassNames array only lines up when the wire order happens to match, so it
// is not a safe index.
const std::string* serverClassName(const tf2::native::DemoNetworkSummary& summary,
                                   std::int32_t classId) {
  if (classId < 0) return nullptr;
  const std::uint32_t wanted = static_cast<std::uint32_t>(classId);
  for (const tf2::native::ServerClassSchema& schema : summary.serverClassSchemas) {
    if (static_cast<std::uint32_t>(schema.id) == wanted && !schema.name.empty()) return &schema.name;
  }
  return nullptr;
}

// modelprecache lookup, the same bounds test demo_header_strtab.cpp uses: entry 0
// is the empty slot and the table is indexed by a 16-bit precache index.
const std::string* precachePath(const tf2::native::DemoNetworkSummary& summary,
                                std::int64_t index) {
  if (index < 1 || index > 0xffff) return nullptr;
  const auto found = summary.modelPrecache.find(static_cast<std::uint16_t>(index));
  if (found == summary.modelPrecache.end() || found->second.empty()) return nullptr;
  return &found->second;
}

// Source CBaseHandle: 11-bit entity index, 10-bit serial. Empty handles are the
// ones entity_model.cpp:872-928 already refuses as parents, plus 0 (worldspawn is
// not an owner).
constexpr std::uint32_t kWearableHandleIndexMask = 0x7FFu;
constexpr std::uint32_t kWearableInvalidHandle = 0xFFFFFFFFu;
constexpr std::uint32_t kWearableInvalidHandleFull = 0x1FFFFFu;
bool wearableHandleIndex(std::int64_t raw, std::uint32_t& index) {
  const std::uint32_t value = static_cast<std::uint32_t>(raw);
  if (value == 0 || value == kWearableInvalidHandle || value == kWearableInvalidHandleFull) {
    return false;
  }
  index = value & kWearableHandleIndexMask;
  return true;
}

// Case-insensitive substring test: the class-name allow list task-40 derives from
// this dump must not depend on how this engine happens to spell the case.
bool containsNoCase(const std::string& haystack, const char* needle) {
  const std::size_t length = std::strlen(needle);
  if (length == 0 || haystack.size() < length) return false;
  for (std::size_t start = 0; start + length <= haystack.size(); ++start) {
    std::size_t offset = 0;
    while (offset < length
           && std::tolower(static_cast<unsigned char>(haystack[start + offset]))
               == std::tolower(static_cast<unsigned char>(needle[offset]))) {
      ++offset;
    }
    if (offset == length) return true;
  }
  return false;
}

// task-39: the --snapshot spelling of a query status. --snapshot keeps its own
// inline copy so that switch's bytes cannot move; this copy is for --wearable-scan.
const wchar_t* snapshotStatusText(tf2::native::EntitySnapshotQueryStatus value) {
  switch (value) {
    case tf2::native::EntitySnapshotQueryStatus::Available: return L"available";
    case tf2::native::EntitySnapshotQueryStatus::Checkpoint: return L"checkpoint";
    case tf2::native::EntitySnapshotQueryStatus::NoHistory: return L"no-history";
    case tf2::native::EntitySnapshotQueryStatus::TickBeforeHistory: return L"before-history";
    case tf2::native::EntitySnapshotQueryStatus::Gap: return L"gap";
    case tf2::native::EntitySnapshotQueryStatus::DeltaBaseMissing: return L"delta-base-missing";
  }
  return L"unknown";
}

int runAccuracyStatsSelfTest() {
  int passed = 0;
  int failed = 0;
  const auto check = [&](bool cond, const char* name) {
    if (cond) {
      ++passed;
      std::cout << "accuracy_selftest check=" << name << " status=PASS\n";
    } else {
      ++failed;
      std::cout << "accuracy_selftest check=" << name << " status=FAIL\n";
    }
  };

  // T10.1: Whitelist vs non-aim excluded weapons
  check(tf2::native::classifyWeaponAim("CTFScatterGun", 16, -1).aimTracked, "scattergun_tracked");
  check(tf2::native::classifyWeaponAim("CTFSniperRifle", 17, -1).tracksHeadshots, "sniper_tracks_hs");
  check(tf2::native::classifyWeaponAim("CTFCrossbow", 73, -1).countsAllyHeals, "crossbow_ally_heals");
  check(!tf2::native::classifyWeaponAim("CTFFlameThrower", 25, -1).aimTracked, "flamethrower_excluded");
  check(!tf2::native::classifyWeaponAim("CWeaponMedigun", 50, -1).aimTracked, "medigun_excluded");
  check(!tf2::native::classifyWeaponAim("CTFPipebombLauncher", 24, -1).aimTracked, "sticky_excluded");
  check(!tf2::native::classifyWeaponAim("CTFMinigun", 18, -1).aimTracked, "minigun_excluded");
  check(!tf2::native::classifyWeaponAim("CTFBat", 1, -1).aimTracked, "melee_excluded");
  check(!tf2::native::classifyWeaponAim("obj_sentrygun", 54, -1).aimTracked, "sentry_excluded");
  check(!tf2::native::classifyWeaponAim("tf_weapon_builder", 49, -1).aimTracked, "sapper_excluded");
  check(!tf2::native::classifyWeaponAim("jar", 60, -1).aimTracked, "jarate_excluded");

  // T10.2: round_active gating (0 shots during Setup and Humiliation), multi-pellet cap, self-damage, deduplication
  tf2::native::DemoNetworkSummary demo;
  demo.serverInfoHltv = true;
  demo.userInfos.push_back({0, 1, 101, "ScoutPlayer", "", "", 0, "", false, false, false});
  demo.userInfos.push_back({1, 2, 102, "SoldierPlayer", "", "", 0, "", false, false, false});
  demo.userInfos.push_back({2, 3, 103, "MedicPlayer", "", "", 0, "", false, false, false});
  demo.gameEvents = {
    {10, 0, "teamplay_round_start", {}},
    {12, 0, "player_spawn", {{"userid", "101"}, {"class", "1"}, {"team", "2"}}},
    {12, 0, "player_spawn", {{"userid", "102"}, {"class", "3"}, {"team", "3"}}},
    {12, 0, "player_spawn", {{"userid", "103"}, {"class", "5"}, {"team", "3"}}},
    // Setup time hurt (must not count as hit)
    {20, 0, "player_hurt", {{"userid", "102"}, {"attacker", "101"}, {"damageamount", "30"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
    {50, 0, "teamplay_round_active", {}},
    // Active round: multi-pellet Scattergun hit + self-damage
    {100, 0, "player_hurt", {{"userid", "102"}, {"attacker", "101"}, {"damageamount", "15"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
    {100, 0, "player_hurt", {{"userid", "102"}, {"attacker", "101"}, {"damageamount", "15"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
    {101, 0, "player_hurt", {{"userid", "103"}, {"attacker", "101"}, {"damageamount", "15"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
    {105, 0, "player_hurt", {{"userid", "101"}, {"attacker", "101"}, {"damageamount", "20"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
    // Active round: Rocket splash hitting 2 enemies from 1 projectile
    {130, 0, "player_hurt", {{"userid", "101"}, {"attacker", "102"}, {"damageamount", "90"}, {"weapon", "tf_projectile_rocket"}, {"weaponid", "22"}}},
    {130, 0, "player_hurt", {{"userid", "103"}, {"attacker", "102"}, {"damageamount", "60"}, {"weapon", "tf_projectile_rocket"}, {"weaponid", "22"}}},
    // Active round: Crossbow ally heal
    {160, 0, "player_healed", {{"healer", "103"}, {"patient", "102"}, {"amount", "75"}}},
    // Non-aim weapon damage
    {170, 0, "player_hurt", {{"userid", "101"}, {"attacker", "103"}, {"damageamount", "20"}, {"weapon", "bonesaw"}, {"weaponid", "11"}}},
    {200, 0, "teamplay_round_win", {{"team", "2"}}},
    // Humiliation shot/hit (must be excluded)
    {220, 0, "player_hurt", {{"userid", "102"}, {"attacker", "101"}, {"damageamount", "60"}, {"weapon", "scattergun"}, {"weaponid", "16"}}},
  };
  demo.weaponFireEvents = {
    {20, 0, 1, 0, 16, -1, "CTFScatterGun", 0},   // Setup: excluded
    {100, 0, 1, 0, 16, -1, "CTFScatterGun", 0},  // Active: coalesces with clip1 below
    {100, 0, 1, 0, 16, -1, "CTFScatterGun", 1},
    {120, 130, 2, 50, 22, -1, "CTFProjectile_Rocket", 3},  // Active: 1 rocket
    {120, 0, 2, 0, -1, -1, "CTFRocketLauncher", 0},        // Coalesces with rocket spawn
    {155, 160, 3, 51, 73, -1, "CTFProjectile_HealingBolt", 3}, // Active: crossbow
    {170, 0, 3, 0, 11, -1, "CTFBonesaw", 0},     // Non-aim: excluded
    {220, 0, 1, 0, 16, -1, "CTFScatterGun", 0},  // Humiliation: excluded
  };
  const auto stats = tf2::native::buildDemoMatchStats(demo);
  bool foundScout = false;
  bool foundSoldier = false;
  bool foundMedic = false;
  for (const auto& p : stats.players) {
    if (p.userId == 101) {
      foundScout = true;
      check(p.shots == 1 && p.hits == 1, "scout_setup_humiliation_excluded_and_pellet_cap");
    } else if (p.userId == 102) {
      foundSoldier = true;
      check(p.shots == 1 && p.hits == 1, "soldier_splash_cap_and_signal_dedup");
    } else if (p.userId == 103) {
      foundMedic = true;
      check(p.shots == 1 && p.hits == 1, "medic_crossbow_heal_hit_and_melee_excluded");
    }
    for (const auto& cls : p.classes) {
      for (const auto& w : cls.weapons) {
        if (w.aimTracked && w.shots > 0) {
          check(w.hits <= w.shots, "acc_bounds_0_to_100");
        }
        if (w.name == "bonesaw" || w.name == "CTFBonesaw") {
          check(!w.aimTracked, "non_aim_weapon_marked_false");
        }
      }
    }
  }
  check(foundScout && foundSoldier && foundMedic, "all_players_present");

  // High-accuracy anomaly + POV annotation check
  tf2::native::DemoNetworkSummary povDemo;
  povDemo.serverInfoHltv = false;
  povDemo.lastViewEntity = 1;
  povDemo.userInfos.push_back({0, 1, 201, "PovSniper", "", "", 0, "", false, false, false});
  povDemo.userInfos.push_back({1, 2, 202, "OtherScout", "", "", 0, "", false, false, false});
  for (int i = 0; i < 15; ++i) {
    const std::int32_t t = 100 + i * 20;
    povDemo.weaponFireEvents.push_back({t, 0, 1, 0, 17, -1, "CTFSniperRifle", 0});
    if (i < 12) {
      povDemo.gameEvents.push_back({t, 0, "player_hurt", {{"userid", "202"}, {"attacker", "201"}, {"damageamount", "150"}, {"weapon", "sniperrifle"}, {"weaponid", "17"}}});
    }
  }
  const auto povStats = tf2::native::buildDemoMatchStats(povDemo);
  bool sniperAnomaly = false;
  bool otherPovTag = false;
  for (const auto& p : povStats.players) {
    if (p.userId == 201) sniperAnomaly = p.hasHighAccuracyAnomaly && !p.povInViewOnly;
    if (p.userId == 202) otherPovTag = p.povInViewOnly;
  }
  check(sniperAnomaly, "sniper_high_acc_anomaly_flagged");
  check(otherPovTag, "pov_non_recorder_marked_in_view_only");

  std::wcerr << L"accuracy_selftest checks=" << passed << L" failed=" << failed << L"\n";
  return failed == 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    std::wcerr << L"usage: demo_open_probe [--scan] [--snapshot <tick>] [--hud-census <tick,...>] [--motion-census] [--motion-detect] [--wearable-scan <tick>] [--cosmetics-table <tick>] [--parent-rows <tick,...>] [--tf-root <dir>] [--camera-tick <tick>] [--events <n>] [--temps <n>] [--tick-audit] [--userinfo] [--userinfo-at <tick,tick,...>] [--userinfo-dump <n>] <demo.dem>\n"
                  L"       demo_open_probe --userinfo-fixture <file>\n"
                  L"       demo_open_probe --wearable-fixture-suite\n"
                  L"       demo_open_probe --wearable-pose-selftest\n";
    return 2;
  }
  // A synthetic message stream, decoded through the same entry point the demo
  // scan uses. The gate builds these bytes (a good svc_CreateStringTable for
  // "userinfo" and deliberately damaged copies of it), so the decoder is tested
  // against layouts no local demo isolates -- truncated messages among them,
  // which is the case that used to be indistinguishable from "no players".
  if (std::wstring(argv[1]) == L"--userinfo-fixture") {
    if (argc < 3) {
      std::wcerr << L"usage: demo_open_probe --userinfo-fixture <file>\n";
      return 2;
    }
    std::ifstream fixture(argv[2], std::ios::binary);
    if (!fixture) {
      std::wcerr << L"cannot open fixture: " << argv[2] << L"\n";
      return 2;
    }
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(fixture)),
                                          std::istreambuf_iterator<char>());
    tf2::native::DemoNetworkSummary summary;
    // Above 23 the payload length is a varint rather than a 20-bit field; the
    // gate writes its fixtures that way, and so does every modern demo.
    summary.networkProtocol = 24;
    tf2::native::DemoMessageStreamResult result;
    const bool streamOk = tf2::native::decodeDemoMessageStream(
      bytes, bytes.size() * 8u, 0, -1, summary, result, 0);
    std::size_t named = 0;
    std::size_t duplicateUserIds = 0;
    std::set<std::uint32_t> userIds;
    for (const auto& entry : summary.userInfos) {
      if (!entry.name.empty()) ++named;
      if (entry.userId != 0u && !userIds.insert(entry.userId).second) ++duplicateUserIds;
    }
    std::wcout << L"userinfo_fixture_bytes=" << bytes.size()
               << L" userinfo_fixture_stream_ok=" << (streamOk ? 1 : 0)
               << L" userinfo_fixture_decoded_any=" << (result.decodedAny ? 1 : 0)
               << L" userinfo_fixture_packet_valid=" << (result.packetValid ? 1 : 0)
               << L" userinfo_fixture_hit_unknown=" << (result.hitUnknownType ? 1 : 0)
               << L" userinfo_table_id=" << summary.userInfoTableId
               << L" userinfo_create=" << summary.userInfoCreateCount
               << L" userinfo_entries=" << summary.userInfoEntryCount
               << L" userinfo_slots=" << summary.userInfos.size()
               << L" userinfo_samples=" << summary.userInfoSamples.size()
               << L" userinfo_named=" << named
               << L" userinfo_failures=" << summary.userInfoDecodeFailures
               << L" userinfo_unparsed=" << summary.userInfoUnparsedCount
               << L" userinfo_missing_userdata=" << summary.userInfoMissingUserDataCount
               << L" userinfo_empty_names=" << summary.userInfoEmptyNameCount
               << L" userinfo_text_slot_mismatches=" << summary.userInfoTextSlotMismatchCount
               << L" userinfo_duplicate_userids=" << duplicateUserIds
               << L" userinfo_max_userdata_bits=" << summary.userInfoMaxUserDataBits
               << L" userinfo_layout_mask=" << summary.userInfoLayoutMask
               << L'\n';
    for (const auto& entry : summary.userInfos) {
      std::string row;
      row += std::to_string(entry.entryIndex);
      row += '\t';
      row += std::to_string(entry.entityIndex);
      row += '\t';
      row += std::to_string(entry.userId);
      row += '\t';
      row += entry.name;
      row += '\t';
      row += std::to_string(entry.layoutId);
      row += '\t';
      row += entry.tableText;
      row += '\n';
      std::wcout.flush();
      std::cout.write(row.data(), static_cast<std::streamsize>(row.size()));
    }
    std::cout.flush();
    return 0;
  }
  if (std::wstring(argv[1]) == L"--parser-bounds-selftest") {
    return runParserBoundsSelfTest();
  }
  if (std::wstring(argv[1]) == L"--motion-continuity-selftest") {
    return runMotionContinuitySelfTest();
  }
  if (std::wstring(argv[1]) == L"--player-audit-review-selftest") {
    return runPlayerAuditReviewSelfTest();
  }
  if (std::wstring(argv[1]) == L"--player-audit-review" && argc >= 3) {
    return runPlayerAuditReviewCorpus(argc, argv);
  }
  if (argc == 2 && std::wstring(argv[1]) == L"--accuracy-stats") {
    return runAccuracyStatsSelfTest();
  }
  // task-41: the five attribution fixtures the card requires, run against the
  // real table builder, plus the bone-merge self-test. Both print one line per
  // check and answer with the number of failures, so a gate can use the exit
  // status without parsing.
  if (std::wstring(argv[1]) == L"--wearable-fixture-suite"
      || std::wstring(argv[1]) == L"--wearable-pose-selftest") {
    std::vector<std::string> report;
    std::size_t failed = 0;
    std::size_t ran = 0;
    if (std::wstring(argv[1]) == L"--wearable-fixture-suite") {
      failed += tf2::native::runWearableFixtureSuite(report);
    } else {
      failed += tf2::native::runWearablePoseSelftest(report);
    }
    ran = report.size();
    for (const std::string& line : report) {
      std::cout << line << '\n';
    }
    std::cout.flush();
    std::wcerr << L"wearable_selftest checks=" << ran << L" failed=" << failed << L'\n';
    return failed == 0 ? 0 : 1;
  }
  // P0 (2026-12-05): the grenade launcher's procedural drum. Same shape as the
  // wearable self-test above -- one line per check, the count on stderr, the exit
  // status carrying the verdict -- because the curve and the bone insertion have
  // to be assertable without a device and without a recording.
  if (std::wstring(argv[1]) == L"--grenade-barrel-selftest") {
    std::vector<std::string> report;
    const std::size_t failed = tf2::native::runGrenadeBarrelSelftest(report);
    for (const std::string& line : report) {
      std::cout << line << '\n';
    }
    std::cout.flush();
    std::wcerr << L"grenade_barrel_selftest checks=" << report.size()
               << L" failed=" << failed << L'\n';
    return failed == 0 ? 0 : 1;
  }
  bool scan = false;
  // --camera-track: opt in to the N12-C per-tick camera row track. Recording it
  // costs a row per stamped packet (56 B each) and nothing reads it in the
  // product, so like the other dump switches it is off unless asked for.
  bool cameraTrack = false;
  // CA-02a: opt in to the change-only placement track. Like cameraTrack, no product
  // path reads it yet (CA-02b will), so the scan must not pay for it unless asked.
  bool entityTransformTrack = false;
  // The documented downsample knob: record movement at most once per N ticks. 1 is
  // every change. Only meaningful with --entity-transform-track.
  std::int32_t entityTransformStride = 1;
  // CA-02b acceptance: build EntityInterpIndex and check, over EVERY bracket in the
  // demo, that dormant brackets hold and live-parent brackets hold, and that at least
  // one continuous blend exists. Nothing stops at the first example (group-c F6).
  bool entityInterpCheck = false;
  // CA-02b red control: leave CA-01's dormancy collection OFF for the whole scan. No
  // dormant row then means no dormant bracket, and the check below is required to be
  // red on that empty set. What this proves is exactly that much -- an empty set cannot
  // pass the check -- and NOT that the interpolation judgement turns red when wrong.
  bool entityInterpRedLateEnable = false;
  // task-35: opt-in anomaly tick audit (file-layer clock/sequence integrity and
  // player-layer doubletap). Diagnostic only; it prints its own tick-audit rows.
  bool tickAudit = false;
  std::int32_t snapshotTick = -1;
  std::int32_t cameraTick = -1;
  int firstPath = 1;
  if (std::wstring(argv[1]) == L"--scan") { scan = true; firstPath = 2; }
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--snapshot") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<std::int32_t>::max()) {
      std::wcerr << L"invalid snapshot tick\n";
      return 2;
    }
    snapshotTick = static_cast<std::int32_t>(parsed);
    firstPath += 2;
  }
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--camera-track") {
    cameraTrack = true;
    firstPath += 1;
  }
  while (scan && firstPath < argc) {
    const std::wstring arg(argv[firstPath]);
    if (arg == L"--entity-transform-track") {
      entityTransformTrack = true;
      firstPath += 1;
    } else if (arg == L"--entity-interp-check") {
      entityInterpCheck = true;
      entityTransformTrack = true;
      firstPath += 1;
    } else if (arg == L"--entity-interp-red-late") {
      entityInterpRedLateEnable = true;
      entityInterpCheck = true;
      entityTransformTrack = true;
      firstPath += 1;
    } else if (arg == L"--entity-transform-stride" && firstPath + 1 < argc) {
      wchar_t* end = nullptr;
      const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
      if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 1 || parsed > 64) {
        std::wcerr << L"invalid entity transform stride\n";
        return 2;
      }
      entityTransformStride = static_cast<std::int32_t>(parsed);
      firstPath += 2;
    } else {
      break;
    }
  }
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--tick-audit") {
    tickAudit = true;
    firstPath += 1;
  }
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--camera-tick") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<std::int32_t>::max()) {
      std::wcerr << L"invalid camera tick\n";
      return 2;
    }
    cameraTick = static_cast<std::int32_t>(parsed);
    firstPath += 2;
  }
  // N12-C step 2 evidence: --camera-row dumps the camera track's own row at one or
  // more EXACT server ticks (comma separated). That row is what the product's eye
  // now reads, so it is the independent value the product trace is compared
  // against, printed at four/six decimals instead of the trace's 0.1 u quantum.
  std::vector<std::int32_t> cameraRowTicks;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--camera-row") {
    const std::wstring list(argv[firstPath + 1]);
    std::size_t start = 0;
    while (start <= list.size()) {
      const std::size_t comma = list.find(L',', start);
      const std::wstring item = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      if (!item.empty()) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(item.c_str(), &end, 10);
        if (end == item.c_str() || *end != L'\0' || parsed < 0
            || parsed > std::numeric_limits<std::int32_t>::max()) {
          std::wcerr << L"invalid camera row tick\n";
          return 2;
        }
        cameraRowTicks.push_back(static_cast<std::int32_t>(parsed));
      }
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    firstPath += 2;
  }

  // --props <entityIndex> reads the final entity table, or the retained table
  // at or before --snapshot when both options are supplied.
  int propsEntity = -1;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--props") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > 65535) {
      std::wcerr << L"invalid props entity index\n";
      return 2;
    }
    propsEntity = static_cast<int>(parsed);
    firstPath += 2;
  }

  // task-39 gate: --wearable-scan <tick> answers one question with evidence -- can
  // a cosmetic (hat/badge/backpack) be rebuilt from the recording at all? The tick
  // is a SERVER tick, resolved through the same snapshot query the product's
  // entity table comes from, so a field that is missing here is missing in the
  // product too. Like --snapshot and --props it is gated on --scan, so the
  // baseline outputs of the other switches cannot move.
  std::int32_t wearableTick = -1;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--wearable-scan") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0
        || parsed > std::numeric_limits<std::int32_t>::max()) {
      std::wcerr << L"invalid wearable tick\n";
      return 2;
    }
    wearableTick = static_cast<std::int32_t>(parsed);
    firstPath += 2;
  }

  // task-40: the attribution table. Separate from --wearable-scan on purpose --
  // that dump is pinned by the task-39 gate card and must not move by a byte, so
  // the new reading gets its own switch, off by default.
  std::int32_t cosmeticsTick = -1;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--cosmetics-table") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0
        || parsed > std::numeric_limits<std::int32_t>::max()) {
      std::wcerr << L"invalid cosmetics tick\n";
      return 2;
    }
    cosmeticsTick = static_cast<std::int32_t>(parsed);
    firstPath += 2;
  }

  // DB-1 (2026-11-29): --parent-rows <tick[,tick,...]> dumps the parent-chain
  // reading the product actually uses (tf2::native::resolveEntityWorldMatrix), so a
  // reference dump can be compared against the code that draws instead of against a
  // second derivation of the same formula. Off by default: without the switch no new
  // row can move a pinned gate card.
  std::vector<std::int32_t> parentRowTicks;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--parent-rows") {
    const std::wstring list(argv[firstPath + 1]);
    std::size_t start = 0;
    while (start <= list.size()) {
      const std::size_t comma = list.find(L',', start);
      const std::wstring item = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      if (!item.empty()) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(item.c_str(), &end, 10);
        if (end == item.c_str() || *end != L'\0' || parsed < 0
            || parsed > std::numeric_limits<std::int32_t>::max()) {
          std::wcerr << L"invalid parent-rows tick\n";
          return 2;
        }
        parentRowTicks.push_back(static_cast<std::int32_t>(parsed));
      }
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    firstPath += 2;
  }

  // Where items_game.txt lives. Without it the table still runs, reports
  // no-schema, and every instance that only the schema could answer is counted
  // as having no path -- it never falls back to guessing one.
  std::filesystem::path tfRoot;
  if (firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--tf-root") {
    tfRoot = std::filesystem::path(argv[firstPath + 1]);
    firstPath += 2;
  }

  std::vector<std::int32_t> serverTickAts;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--server-tick-at") {
    const std::wstring list(argv[firstPath + 1]);
    std::size_t start = 0;
    while (start <= list.size()) {
      const std::size_t comma = list.find(L',', start);
      const std::wstring item = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      if (!item.empty()) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(item.c_str(), &end, 10);
        if (end == item.c_str() || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<std::int32_t>::max()) {
          std::wcerr << L"invalid server tick index\n";
          return 2;
        }
        serverTickAts.push_back(static_cast<std::int32_t>(parsed));
      }
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    firstPath += 2;
  }

  // --events <n>: dump decoded svc_GameEvent rows in wire order, n rows (0 = all).
  // Only meaningful with --scan, like the other dump switches.
  int eventLimit = -1;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--events") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<int>::max()) {
      std::wcerr << L"invalid events limit\n";
      return 2;
    }
    eventLimit = static_cast<int>(parsed);
    firstPath += 2;
  }
  // N21(c)/task-29 evidence: --temps <n> dumps the temp-entity events the
  // decoder retained (16384 cap) together with the shooter and weapon id it
  // decoded from m_iPlayer / m_iWeaponID. The question it answers is whether
  // the recorder's own entity is a shooter on the wire at all: a POV-only
  // sound synthesiser is only honest if its trigger is a recorded event, and
  // "CTEFireBullets carries the recorder" has to be a reading, not an
  // assumption. 0 = all rows; the dump itself is printed after the summary.
  int tempLimit = -1;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--temps") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<int>::max()) {
      std::wcerr << L"invalid temps limit\n";
      return 2;
    }
    tempLimit = static_cast<int>(parsed);
    firstPath += 2;
  }
  // N20 step 0 (2026-11-22): --temp-census prints the retention account
  // (`temp-retention decoded= kept= dropped_cap= cap=`) and one
  // `temp-class <count> <name>` row per decoded server class, most frequent
  // first. It answers "which effect classes does the wire carry, and how many
  // did the 16384-row cap throw away" before anything is drawn. Printed only
  // when asked, so every other scan line stays byte-identical.
  bool tempCensus = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--temp-census") {
    tempCensus = true;
    ++firstPath;
  }
  // 2026-11-22 (WORKPLAN P3): --viewmodel-census prints, for every ViewModel-class
  // entity, how often m_nSequence / m_nAnimationParity / m_nModelIndex were
  // written and changed over the WHOLE recording, the values with their first
  // tick, and the first 64 sequence transitions. It answers "is a fire or reload
  // clip ever on the wire" before anyone builds on it. Must follow --temp-census
  // (and precede --userinfo): this scan reads its switches in a fixed order.
  bool viewModelCensus = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--viewmodel-census") {
    viewModelCensus = true;
    ++firstPath;
  }
  // P4 (2026-11-22): --fx-census prints what the medigun / flamethrower / player
  // condition properties did over the whole recording, every Ubercharge edge, and
  // which condition bits rose on the medic and the patient within half a second
  // of each charge -- the check gameplay_effects.h asks for before a default reads
  // the bits. Must follow --viewmodel-census and precede --userinfo.
  bool fxCensus = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--fx-census") {
    fxCensus = true;
    ++firstPath;
  }
  // 2026-12-05 (MASTER-TASKLIST-2026-12-05.md P0 "grenade barrel"): --tube-census
  // prints every m_iCurrentTube / m_iGoalTube write on a grenade launcher, with
  // the pair as it stood after each write. Those two ints are the whole input to
  // UpdateBarrelMovement's 0.2666 s Hermite blend, so the ticks printed here are
  // the only ticks on which the barrel can start or finish rotating. Must follow
  // --fx-census and precede --userinfo: this scan reads its switches in a fixed
  // order.
  bool tubeCensus = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--tube-census") {
    tubeCensus = true;
    ++firstPath;
  }
  // H0 (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md section 7): --hud-census
  // <serverTick[,serverTick...]> dumps, from the snapshot at each tick, every
  // property of the entities a broadcast HUD reads -- player resource (health,
  // class, respawn), objective resource (control points), train watcher (payload),
  // teams (score, name), round timer, game rules. The fullscreen HUD is written
  // against the names this prints, not against guessed ones. Must follow
  // --fx-census and precede --userinfo.
  std::vector<std::int32_t> hudCensusTicks;
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--hud-census") {
    const std::wstring list = argv[firstPath + 1];
    std::size_t start = 0;
    while (start <= list.size()) {
      const std::size_t comma = list.find(L',', start);
      const std::wstring part = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      wchar_t* end = nullptr;
      const long parsed = std::wcstol(part.c_str(), &end, 10);
      if (part.empty() || end == part.c_str() || *end != L'\0' || parsed < 0
          || parsed > std::numeric_limits<std::int32_t>::max()) {
        std::wcerr << L"invalid hud census tick\n";
        return 2;
      }
      hudCensusTicks.push_back(static_cast<std::int32_t>(parsed));
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    firstPath += 2;
  }
  // A1 (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md section 9): --motion-census
  // prints the distributions the three anomaly thresholds are chosen against: the
  // server-tick gap between data packets (stall), the per-tick distance a player
  // moved (teleport) and the per-tick angle the eyes turned (snap), with the
  // largest steps and what happened near them. Must follow --hud-census and
  // precede --userinfo.
  bool motionCensus = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--motion-census") {
    motionCensus = true;
    ++firstPath;
  }
  // A2 (2026-11-23, section 9.4): --motion-detect turns the census into the three
  // result-list classes. It implies the census capture (the detector reads exactly
  // those rows) and prints after the census lines, so one run answers both "what is
  // the distribution" and "what would the analysis list". Must follow
  // --motion-census like the other modes.
  bool motionDetect = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--motion-detect") {
    motionDetect = true;
    ++firstPath;
  }
  // I6 (2026-11-23, section 9.2): --match-timeline prints the per-round timeline the
  // review workspace draws -- one row per round with its kill/anomaly counts, the
  // server-to-playback offset every mark needs, and (only when asked) the kills.
  // It builds on the motion report when one was asked for; on its own it still
  // reports rounds and kills, with zero anomaly counts. Must follow --motion-detect
  // like the other modes.
  bool matchTimeline = false;
  bool matchTimelineKills = false;
  bool accuracyStats = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--accuracy-stats") {
    accuracyStats = true;
    ++firstPath;
  }
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--match-timeline") {
    matchTimeline = true;
    ++firstPath;
    if (firstPath < argc && std::wstring(argv[firstPath]) == L"--kills") {
      matchTimelineKills = true;
      ++firstPath;
    }
  }
  // I6 step 2: --timeline-hud composes the strip the workspace draws (section 9.2:
  // per-round bands, the winner's stripe, RED kills above the midline and BLU below)
  // and prints its geometry. It implies --match-timeline, because the strip is that
  // report drawn. --playhead <playbackTick> places the playhead; --client <WxH> and
  // --avoid <x,y,w,h> let a gate exercise the placement branches without a window.
  bool timelineHud = false;
  std::int32_t timelineHudPlayhead = -1;
  int timelineHudWidth = 1280;
  int timelineHudHeight = 720;
  tf2::native::TimelineHudAvoidRect timelineHudAvoid;
  // A3b: --focus <index> unfolds the per-tick row around one exception (index into the
  // composed list: the detector's blocks in order, then its hints) and --hit x,y asks what
  // tick a client point lands on, so the click path is checked as arithmetic rather than
  // by clicking a window.
  int timelineHudFocus = -1;
  std::vector<std::pair<float, float>> timelineHudHits;
  // A4: --timeline-view <entity> asks for the follow-only layers of one player, which is
  // how a gate photographs a presence bar and a turn curve without a spectator to follow.
  int timelineHudViewEntity = -1;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--timeline-hud") {
    timelineHud = true;
    matchTimeline = true;
    ++firstPath;
    while (firstPath < argc) {
      const std::wstring option(argv[firstPath]);
      if (option == L"--playhead" && firstPath + 1 < argc) {
        timelineHudPlayhead = static_cast<std::int32_t>(std::wcstol(argv[firstPath + 1], nullptr, 10));
        firstPath += 2;
      } else if (option == L"--client" && firstPath + 1 < argc) {
        int w = 0;
        int h = 0;
        if (std::swscanf(argv[firstPath + 1], L"%dx%d", &w, &h) == 2) {
          timelineHudWidth = w;
          timelineHudHeight = h;
        }
        firstPath += 2;
      } else if (option == L"--timeline-view" && firstPath + 1 < argc) {
        const long parsed = std::wcstol(argv[firstPath + 1], nullptr, 10);
        timelineHudViewEntity = parsed < 0 ? -1 : static_cast<int>(parsed);
        firstPath += 2;
      } else if (option == L"--focus" && firstPath + 1 < argc) {
        const long parsed = std::wcstol(argv[firstPath + 1], nullptr, 10);
        timelineHudFocus = parsed < 0 ? -1 : static_cast<int>(parsed);
        firstPath += 2;
      } else if (option == L"--hit" && firstPath + 1 < argc) {
        // Repeatable: one run can ask several points, so a gate does not pay for a full
        // scan per question.
        float hitX = 0.0f;
        float hitY = 0.0f;
        if (std::swscanf(argv[firstPath + 1], L"%f,%f", &hitX, &hitY) == 2) {
          timelineHudHits.emplace_back(hitX, hitY);
        }
        firstPath += 2;
      } else if (option == L"--avoid" && firstPath + 1 < argc) {
        float ax = 0.0f;
        float ay = 0.0f;
        float aw = 0.0f;
        float ah = 0.0f;
        if (std::swscanf(argv[firstPath + 1], L"%f,%f,%f,%f", &ax, &ay, &aw, &ah) == 4) {
          timelineHudAvoid = tf2::native::TimelineHudAvoidRect{ax, ay, aw, ah, true};
        }
        firstPath += 2;
      } else {
        break;
      }
    }
  }
  // A5 (section 9.2, 逐条复查): --review-check drives the per-item review's state machine
  // headlessly and prints its transitions. The clock is simulated, so the timings the design
  // wrote down (0.25x to the start, 3-2-1, one second of hold, two seconds at 1x) become
  // assertions about the machine rather than about a wall clock that a gate cannot hold still.
  bool reviewCheck = false;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--review-check") {
    reviewCheck = true;
    matchTimeline = true;
    ++firstPath;
  }
  // --userinfo: print the decoded "userinfo" string table. --userinfo-dump <n>:
  // also hex-dump the first n slots' raw player_info_t bytes, so the layout can be
  // read out of the demo instead of assumed. --userinfo-at a,b,a: resolve every
  // slot's name at those ticks, in the order given -- repeating a tick in one
  // process is the cheap form of "seek back and forth and get the same answer".
  bool userInfo = false;
  int userInfoDumpLimit = -1;
  std::vector<std::int32_t> userInfoAtTicks;
  if (scan && firstPath < argc && std::wstring(argv[firstPath]) == L"--userinfo") {
    userInfo = true;
    ++firstPath;
  }
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--userinfo-dump") {
    wchar_t* end = nullptr;
    const long parsed = std::wcstol(argv[firstPath + 1], &end, 10);
    if (end == argv[firstPath + 1] || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<int>::max()) {
      std::wcerr << L"invalid userinfo dump limit\n";
      return 2;
    }
    userInfoDumpLimit = static_cast<int>(parsed);
    firstPath += 2;
  }
  if (scan && firstPath + 1 < argc && std::wstring(argv[firstPath]) == L"--userinfo-at") {
    const std::wstring list(argv[firstPath + 1]);
    std::size_t start = 0;
    while (start <= list.size()) {
      const std::size_t comma = list.find(L',', start);
      const std::wstring item = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
      if (!item.empty()) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(item.c_str(), &end, 10);
        if (end == item.c_str() || *end != L'\0' || parsed < 0 || parsed > std::numeric_limits<std::int32_t>::max()) {
          std::wcerr << L"invalid userinfo tick\n";
          return 2;
        }
        userInfoAtTicks.push_back(static_cast<std::int32_t>(parsed));
      }
      if (comma == std::wstring::npos) break;
      start = comma + 1;
    }
    firstPath += 2;
  }
  if (firstPath >= argc) {
    std::wcerr << L"usage: demo_open_probe [--scan] [--snapshot <tick>] [--hud-census <tick,...>] [--motion-census] [--motion-detect] [--wearable-scan <tick>] [--cosmetics-table <tick>] [--parent-rows <tick,...>] [--tf-root <dir>] [--camera-tick <tick>] [--events <n>] [--temps <n>] [--tick-audit] [--userinfo] [--userinfo-dump <n>] [--userinfo-at a,b,a] [--entity-transform-track] [--entity-transform-stride <n>] <demo.dem>\n";
    return 2;
  }
  // N04/D46: a caller that checks the exit status must be able to tell a parsed
  // file from one that could not be opened; this probe used to answer 0 for all
  // four cases. 2 = could not open, 1 = opened but did not parse, 0 = parsed.
  int failureCode = 0;
  for (int i = firstPath; i < argc; ++i) {
    const std::filesystem::path path(argv[i]);
    // Raw UTF-8 row dump, written with the narrow stream after the wide summary
    // line: wcout would convert these bytes through the active C locale and
    // mangle the UTF-8 player names that golden rows contain.
    std::string eventDump;
    std::string userInfoDumpText;
    // N12-C step 3 evidence: sorted property-name dump (see --props).
    std::string propsDumpText;
    // N21(c)/task-29 evidence: temp-entity rows (see --temps).
    std::string tempDumpText;
    // task-35 evidence: tick-audit rows, empty unless --tick-audit was given.
    std::string tickAuditText;
    // task-39 evidence: wearable rows, empty unless --wearable-scan was given.
    std::string wearableDumpText;
    // DB-1 evidence: parent-chain rows, empty unless --parent-rows was given.
    std::string parentDumpText;
    // task-40 evidence: the attribution table, empty unless --cosmetics-table was
    // given. Kept out of wearableDumpText so the gate-card bytes stay put.
    std::string cosmeticsTableText;
    std::size_t eventRows = 0;
    std::size_t eventDupes = 0;
    std::size_t tempRows = 0;
    tf2::native::DemoHeader header;
    const bool headerOk = tf2::native::parseDemoHeaderFile(path, header);
    tf2::native::DemoIndex index;
    const bool indexOk = headerOk && tf2::native::indexDemoFile(path, header, index);
    if (!headerOk || !indexOk) {
      if (failureCode == 0) failureCode = headerOk ? 1 : 2;
    }
    // Keep probe output ASCII-compatible; the input path itself may contain
    // characters unsupported by the active console code page.
    std::wcout << L"path=<wide-path>"
               << L" header=" << (headerOk ? 1 : 0)
               << L" header_error=" << std::wstring(header.error.begin(), header.error.end())
               << L" index=" << (indexOk ? 1 : 0)
               << L" index_error=" << std::wstring(index.error.begin(), index.error.end())
               << L" recording=" << std::wstring(tf2::native::demoRecordingTypeName(header.recordingType),
                                                  tf2::native::demoRecordingTypeName(header.recordingType) +
                                                  std::strlen(tf2::native::demoRecordingTypeName(header.recordingType)))
               << L" map=" << std::wstring(header.mapName.begin(), header.mapName.end())
               << L" malformed_offset=" << index.malformedOffset
               << L" commands=" << index.commandCount
               << L" packets=" << index.packetCount
               << L" ticks=" << header.ticks
               << L" frames=" << header.frames;
    if (scan && indexOk) {
      tf2::native::DemoTickAuditCapture tickAuditCapture;
      // task-40: the per-slot lifetime capture the attribution table reads. Armed
      // only when the table was asked for, so every other run records nothing.
      tf2::native::WearableSlotCapture wearableSlotCapture;
      tf2::native::DemoNetworkSummary summary;
      summary.networkProtocol = header.networkProtocol;
      summary.cameraTrackLimits.enabled = cameraTrack;
      if (entityTransformTrack) {
        summary.entityTransformLimits.enabled = true;
        summary.entityTransformLimits.minTickStride = entityTransformStride;
        // CA-02a rows carry CA-01's dormancy bit, and CA-01's residency hooks only
        // run while it is armed. Arming here, BEFORE the scan starts, is what makes
        // the first packet's Leave events and bitmap writes part of the evidence;
        // arming inside the append would miss them. demo_header.cpp carries the flag
        // across the scan's `summary = {}` (CA-02a patch 03).
        // --entity-interp-red-late skips this arm deliberately: dormancy stays off, so
        // the scan records no dormant row, so the check has an empty dormant set and
        // must be red. That is the whole claim of the control.
        if (!entityInterpRedLateEnable) {
          setEntityDormantEnabled(summary, true);
        } else {
          // CA-02b red control: keep dormancy off for the whole scan. The
          // transform tracker's safety net would otherwise re-arm it per packet
          // (entity_transform_track.cpp:177), and the control would stay green.
          summary.entityDormantSuppressed = true;
        }
      }
      // task-35: the capture is opt-in, so without the switch no packet row, sim
      // sample or anim event is recorded and every existing line stays identical.
      if (tickAudit || viewModelCensus || fxCensus || tubeCensus || motionCensus || motionDetect
          || matchTimeline) {
        summary.tickAuditCapture = &tickAuditCapture;
      }
      if (viewModelCensus) {
        tickAuditCapture.enableViewModelCensus(true);
        summary.captureViewModelSequences = snapshotTick >= 0;
      }
      if (fxCensus) tickAuditCapture.enableFxCensus(true);
      if (tubeCensus) tickAuditCapture.enableTubeCensus(true);
      // The timeline counts the anomalies the detector found, so asking for the timeline
      // implies the detector's input: without the census the rate rows are empty and
      // every count would read zero while looking authoritative.
      if (motionCensus || motionDetect || matchTimeline) tickAuditCapture.enableMotionCensus(true);
      if (cosmeticsTick >= 0) summary.wearableSlotCapture = &wearableSlotCapture;
      const bool scanOk = tf2::native::scanKnownDemoMessages(path, index, summary);
      if (tickAudit) {
        const tf2::native::DemoTickAuditReport tickAuditReport =
            tf2::native::auditDemoTicks(header, index, &tickAuditCapture);
        for (const std::string& line : tf2::native::formatDemoTickAuditLines(tickAuditReport)) {
          tickAuditText += line;
          tickAuditText += '\n';
        }
      }
      if (motionCensus) {
        // A1: every row starts "motion-", pure ASCII, through the narrow stream like
        // the audit rows. Nothing here decides; the thresholds come from reading it.
        const auto& mcCensus = tickAuditCapture.motionCensus();
        std::string& mcOut = tickAuditText;
        const auto mcNum = [](double mcValue) {
          char mcBuf[64];
          std::snprintf(mcBuf, sizeof(mcBuf), "%.2f", mcValue);
          return std::string(mcBuf);
        };
        const auto mcHist = [](const std::vector<double>& mcValues, const std::vector<std::int32_t>& mcBounds) {
          std::vector<std::size_t> mcCounts(mcBounds.size() + 1, 0);
          for (const double mcV : mcValues) {
            std::size_t mcAt = 0;
            while (mcAt < mcBounds.size() && mcV > static_cast<double>(mcBounds[mcAt])) ++mcAt;
            ++mcCounts[mcAt];
          }
          std::string mcText;
          for (std::size_t mcAt = 0; mcAt < mcCounts.size(); ++mcAt) {
            if (!mcText.empty()) mcText += ' ';
            mcText += (mcAt < mcBounds.size() ? "le" + std::to_string(mcBounds[mcAt])
                                              : "gt" + std::to_string(mcBounds.back()))
              + "=" + std::to_string(mcCounts[mcAt]);
          }
          return mcText;
        };
        const auto mcPct = [](std::vector<double> mcValues, double mcQ) {
          if (mcValues.empty()) return 0.0;
          const auto mcK = static_cast<std::size_t>(mcQ * static_cast<double>(mcValues.size() - 1));
          std::nth_element(mcValues.begin(), mcValues.begin() + static_cast<std::ptrdiff_t>(mcK), mcValues.end());
          return mcValues[mcK];
        };
        // 1. stall: server ticks between consecutive data packets.
        std::vector<double> mcGaps;
        std::vector<std::pair<std::int32_t, std::int32_t>> mcGapTop;  // (gap, serverTick)
        std::size_t mcSameTick = 0;
        std::size_t mcBackwards = 0;
        std::size_t mcData = 0;
        std::int32_t mcPrev = -1;
        for (const auto& mcRow : tickAuditCapture.packetRows()) {
          if (mcRow.command != 2) continue;
          ++mcData;
          if (mcPrev >= 0) {
            const std::int32_t mcGap = mcRow.serverTick - mcPrev;
            if (mcGap == 0) {
              ++mcSameTick;
            } else if (mcGap < 0) {
              ++mcBackwards;
            } else {
              mcGaps.push_back(static_cast<double>(mcGap));
              mcGapTop.emplace_back(mcGap, mcRow.serverTick);
            }
          }
          mcPrev = mcRow.serverTick;
        }
        std::size_t mcGt3 = 0, mcGt6 = 0, mcGt16 = 0;
        for (const double mcG : mcGaps) {
          if (mcG > 3.0) ++mcGt3;
          if (mcG > 6.0) ++mcGt6;
          if (mcG > 16.0) ++mcGt16;
        }
        mcOut += "motion-census guardTicks=" + std::to_string(mcCensus.guardTicks)
          + " rateMaxDt=" + std::to_string(mcCensus.rateMaxDt)
          + " dataPackets=" + std::to_string(mcData) + '\n';
        mcOut += "motion-stall gaps=" + std::to_string(mcGaps.size())
          + " sameTick=" + std::to_string(mcSameTick)
          + " backwards=" + std::to_string(mcBackwards)
          + " median=" + mcNum(mcPct(mcGaps, 0.5))
          + " p99=" + mcNum(mcPct(mcGaps, 0.99))
          + " max=" + mcNum(mcPct(mcGaps, 1.0))
          + " gt3=" + std::to_string(mcGt3) + " gt6=" + std::to_string(mcGt6) + " gt16=" + std::to_string(mcGt16)
          + " " + mcHist(mcGaps, {1, 2, 3, 4, 8, 16, 32, 66}) + '\n';
        std::sort(mcGapTop.begin(), mcGapTop.end(), [](const auto& mcA, const auto& mcB) {
          return mcA.first != mcB.first ? mcA.first > mcB.first : mcA.second < mcB.second;
        });
        for (std::size_t mcAt = 0; mcAt < mcGapTop.size() && mcAt < 16u; ++mcAt) {
          mcOut += "motion-stall-top from=" + std::to_string(mcGapTop[mcAt].second - mcGapTop[mcAt].first)
            + " to=" + std::to_string(mcGapTop[mcAt].second)
            + " gap=" + std::to_string(mcGapTop[mcAt].first) + '\n';
        }
        // 2/3. move and turn.
        const auto mcSection = [&](const char* mcName, std::size_t mcSamples, std::size_t mcExcluded,
            std::size_t mcLong, const std::map<std::int32_t, std::size_t>& mcDt,
            const std::vector<tf2::native::DemoMotionRate>& mcRates,
            const std::vector<tf2::native::DemoMotionSample>& mcTop,
            const std::vector<std::int32_t>& mcBounds, const std::vector<double>& mcLimits) {
          std::vector<double> mcValues;
          mcValues.reserve(mcRates.size());
          for (const auto& mcR : mcRates) mcValues.push_back(static_cast<double>(mcR.perTick));
          std::string mcDtText;
          for (const auto& mcBin : mcDt) {
            mcDtText += mcBin.first == std::numeric_limits<std::int32_t>::max()
              ? " dt-gt32=" : " dt-le" + std::to_string(mcBin.first) + "=";
            mcDtText += std::to_string(mcBin.second);
          }
          mcOut += std::string("motion-") + mcName + " steps=" + std::to_string(mcSamples)
            + " counted=" + std::to_string(mcRates.size())
            + " excluded=" + std::to_string(mcExcluded)
            + " longDt=" + std::to_string(mcLong) + mcDtText + '\n';
          mcOut += std::string("motion-") + mcName + "-rate p50=" + mcNum(mcPct(mcValues, 0.5))
            + " p90=" + mcNum(mcPct(mcValues, 0.9))
            + " p99=" + mcNum(mcPct(mcValues, 0.99))
            + " p999=" + mcNum(mcPct(mcValues, 0.999))
            + " max=" + mcNum(mcPct(mcValues, 1.0))
            + " " + mcHist(mcValues, mcBounds) + '\n';
          std::string mcOver;
          for (const double mcLimit : mcLimits) {
            std::size_t mcCount = 0;
            std::set<std::int32_t> mcWho;
            for (const auto& mcR : mcRates) {
              if (static_cast<double>(mcR.perTick) > mcLimit) {
                ++mcCount;
                mcWho.insert(mcR.entity);
              }
            }
            mcOver += " gt" + mcNum(mcLimit) + "=" + std::to_string(mcCount) + "/" + std::to_string(mcWho.size());
          }
          mcOut += std::string("motion-") + mcName + "-candidates steps/players" + mcOver + '\n';
          std::vector<tf2::native::DemoMotionSample> mcSorted = mcTop;
          std::sort(mcSorted.begin(), mcSorted.end(), [](const auto& mcA, const auto& mcB) {
            return mcA.perTick > mcB.perTick;
          });
          for (std::size_t mcAt = 0; mcAt < mcSorted.size() && mcAt < 16u; ++mcAt) {
            const auto& mcS = mcSorted[mcAt];
            mcOut += std::string("motion-") + mcName + "-top tick=" + std::to_string(mcS.tick)
              + " entity=" + std::to_string(mcS.entity)
              + " dt=" + std::to_string(mcS.dt)
              + " amount=" + mcNum(mcS.amount)
              + " perTick=" + mcNum(mcS.perTick)
              + " sinceLife=" + std::to_string(mcS.sinceLife)
              + " sinceTeleport=" + std::to_string(mcS.sinceTeleport)
              + " sinceTeam=" + std::to_string(mcS.sinceTeam)
              + " excluded=" + (mcS.excluded ? "1" : "0") + '\n';
          }
        };
        mcSection("move", mcCensus.moveSamples, mcCensus.moveExcluded, mcCensus.moveLongDt, mcCensus.moveDt,
          mcCensus.moveRates, mcCensus.topMoves, {1, 2, 5, 10, 20, 40, 80, 160, 320}, {20.0, 40.0, 80.0, 160.0});
        mcSection("turn", mcCensus.turnSamples, mcCensus.turnExcluded, mcCensus.turnLongDt, mcCensus.turnDt,
          mcCensus.turnRates, mcCensus.topTurns, {1, 5, 15, 30, 60, 90, 135}, {30.0, 60.0, 90.0, 135.0});
      }
      // A2: the census above is the input, so this costs one pass over rows that are
      // already resident. It never re-scans the demo, which is what keeps the startup
      // analysis able to show the list immediately after the census finishes.
      // I6 keeps the report outside the if so the timeline below can attribute the
      // anomalies to rounds from the same measurement instead of a second pass.
      tf2::native::MotionDetectReport mdReport;
      // --timeline-hud draws the A3 exception track, which is this same report: one
      // measurement feeds the counts, the per-round attribution and the blocks.
      if (motionDetect || matchTimeline || timelineHud || reviewCheck) {
        mdReport = tf2::native::detectMotionAnomalies(
            tickAuditCapture.packetRows(), tickAuditCapture.motionCensus());
      }
      if (motionDetect) {
        for (const std::string& mdLine : tf2::native::formatMotionDetectLines(mdReport)) {
          tickAuditText += mdLine;
          tickAuditText += '\n';
        }
      }
      // I6: the per-round timeline. It is printed without kills by default so a
      // thousand kills do not become a thousand lines; the rounds and the header
      // already carry the per-round kill counts. Declared outside the matchTimeline
      // branch because --timeline-hud draws this same report rather than a second one.
      tf2::native::MatchTimelineReport mtReport;
      if (matchTimeline || reviewCheck) {
        mtReport = tf2::native::buildMatchTimeline(summary, &mdReport);
        for (const std::string& mtLine : tf2::native::formatMatchTimelineLines(mtReport, matchTimelineKills)) {
          tickAuditText += mtLine;
          tickAuditText += '\n';
        }
      }
      if (accuracyStats) {
        const auto stats = tf2::native::buildDemoMatchStats(summary);
        std::size_t aimWeapons = 0;
        std::size_t nonAimWeapons = 0;
        bool boundsOk = true;
        for (const auto& p : stats.players) {
          for (std::size_t cls = 0; cls < p.classes.size(); ++cls) {
            for (const auto& w : p.classes[cls].weapons) {
              if (w.aimTracked) {
                ++aimWeapons;
                if (w.hits > w.shots) boundsOk = false;
              } else {
                ++nonAimWeapons;
                const auto rule = tf2::native::classifyWeaponAim(w.name, w.weaponId, -1);
                if (rule.aimTracked) boundsOk = false;
              }
              if (w.aimTracked && w.shots > 0) {
                const double pct = 100.0 * static_cast<double>(w.hits) / static_cast<double>(w.shots);
                std::ostringstream line;
                line << "accuracy-weapon player=" << p.userId << " class=" << cls
                     << " weapon=" << w.name << " shots=" << w.shots << " hits=" << w.hits
                     << " acc=" << static_cast<int>(std::llround(pct))
                     << " povOnly=" << (p.povInViewOnly ? 1 : 0)
                     << " anomaly=" << (w.highAccuracyAnomaly ? 1 : 0);
                tickAuditText += line.str();
                tickAuditText += '\n';
              }
            }
          }
        }
        std::ostringstream verdict;
        verdict << "accuracy_stats status=" << (boundsOk ? "PASS" : "FAIL")
                << " stv=" << (stats.isStvDemo ? 1 : 0)
                << " players=" << stats.players.size()
                << " aim_weapons=" << aimWeapons
                << " non_aim_weapons=" << nonAimWeapons;
        tickAuditText += verdict.str();
        tickAuditText += '\n';
        if (!boundsOk) return 1;
      }
      if (timelineHud) {
        std::vector<tf2::native::TimelineHudAnomaly> timelineAnomalies;
        timelineAnomalies.reserve(mdReport.anomalies.size() + mdReport.hints.size());
        for (const tf2::native::MotionAnomaly& anomaly : mdReport.anomalies) {
          timelineAnomalies.push_back(tf2::native::TimelineHudAnomaly{
              static_cast<int>(anomaly.kind), anomaly.startTick, anomaly.endTick});
        }
        for (const tf2::native::MotionAnomaly& hint : mdReport.hints) {
          timelineAnomalies.push_back(tf2::native::TimelineHudAnomaly{
              static_cast<int>(hint.kind), hint.startTick, hint.endTick});
        }
        tf2::native::TimelineHudFocus focus;
        if (timelineHudFocus >= 0
            && timelineHudFocus < static_cast<int>(timelineAnomalies.size())) {
          const tf2::native::TimelineHudAnomaly& selected =
              timelineAnomalies[static_cast<std::size_t>(timelineHudFocus)];
          focus.valid = true;
          focus.kind = selected.kind;
          focus.startTick = selected.startTick;
          focus.endTick = selected.endTick;
        }
        // A4: the follow-only layers, built from the census this same run already filled
        // -- the numbers are the detector's own, so a red curve bar and an amber hint can
        // never disagree.
        tf2::native::TimelineHudView view;
        if (timelineHudViewEntity >= 0 && mtReport.valid) {
          view = tf2::native::timelineHudViewFromHistory(
              tf2::native::buildMotionViewHistory(tickAuditCapture.motionCensus(),
                  timelineHudViewEntity, mtReport.firstServerTick, mtReport.lastServerTick));
          std::ostringstream viewLine;
          viewLine << "timeline-view entity=" << timelineHudViewEntity
                   << " valid=" << (view.valid ? 1 : 0)
                   << " presence=" << view.presence.size() << " turns=" << view.turns.size()
                   << " turnsOver=" << view.turnsOver << " aliveTicks=" << view.aliveTicks
                   << " deadTicks=" << view.deadTicks << " noDataTicks=" << view.noDataTicks
                   << " maxDeg=" << std::lround(view.maxDegrees);
          tickAuditText += viewLine.str();
          tickAuditText += '\n';
        }
        const tf2::native::TimelineHudStrip strip = tf2::native::composeTimelineStrip(
            mtReport, timelineHudWidth, timelineHudHeight, timelineHudPlayhead, timelineHudAvoid,
            0.0f, timelineAnomalies, focus, view);
        for (const std::string& stripLine : tf2::native::formatTimelineHudLines(strip)) {
          tickAuditText += stripLine;
          tickAuditText += '\n';
        }
        for (const std::pair<float, float>& hit : timelineHudHits) {
          std::int32_t hitTick = 0;
          const bool inside = tf2::native::timelineStripTickAt(strip, hit.first, hit.second,
                                                               hitTick);
          std::ostringstream hitLine;
          hitLine << "timeline-hit inside=" << (inside ? 1 : 0) << " x=" << std::lround(hit.first)
                  << " y=" << std::lround(hit.second)
                  << " tick=" << (inside ? hitTick : -1);
          tickAuditText += hitLine.str();
          tickAuditText += '\n';
        }
      }
      if (reviewCheck) {
        // A5 (section 9.2, 逐条复查): the review is a pure state machine, so what it does can be
        // read out of a run with no window. Two things are checked here: the banner's geometry
        // (five buttons inside the bar, each answering its own centre, a point off the bar
        // answering none), and the timing -- driven at 60 Hz with 66.666... ticks a second, the
        // same arithmetic a playing frame does, so a wrong constant cannot hide behind a wall
        // clock nobody controls.
        std::vector<tf2::native::TimelineHudAnomaly> items;
        items.reserve(mdReport.anomalies.size() + mdReport.hints.size());
        for (const tf2::native::MotionAnomaly& anomaly : mdReport.anomalies) {
          items.push_back(tf2::native::TimelineHudAnomaly{static_cast<int>(anomaly.kind),
              anomaly.startTick, anomaly.endTick, anomaly.entity, anomaly.metric});
        }
        for (const tf2::native::MotionAnomaly& hint : mdReport.hints) {
          items.push_back(tf2::native::TimelineHudAnomaly{static_cast<int>(hint.kind),
              hint.startTick, hint.endTick, hint.entity, hint.metric});
        }
        tf2::native::TimelineReviewMachine review;
        review.setAnomalies(items, mtReport.firstServerTick, mtReport.lastServerTick);
        {
          std::ostringstream head;
          head << "review-check items=" << items.size() << " valid=" << (mtReport.valid ? 1 : 0)
               << " axis=" << mtReport.firstServerTick << "," << mtReport.lastServerTick;
          tickAuditText += head.str();
          tickAuditText += '\n';
        }
        const int reviewClientW = 1280;
        review.openAt(0, 1000);
        {
          const tf2::native::TimelineReviewOverlay overlay = tf2::native::composeReviewOverlay(
              review.view(), reviewClientW);
          std::ostringstream line;
          line << "review-overlay active=" << (overlay.active ? 1 : 0) << " x="
               << std::lround(overlay.x) << " y=" << std::lround(overlay.y) << " w="
               << std::lround(overlay.w) << " h=" << std::lround(overlay.h) << " buttons="
               << overlay.buttons.size() << " primitives=" << overlay.primitives.size();
          tickAuditText += line.str();
          tickAuditText += '\n';
          for (std::size_t buttonIndex = 0; buttonIndex < overlay.buttons.size(); ++buttonIndex) {
            const tf2::native::TimelineHudShape& button = overlay.buttons[buttonIndex];
            const int hit = tf2::native::reviewButtonAt(overlay,
                button.x + button.w * 0.5f, button.y + button.h * 0.5f);
            std::ostringstream buttonLine;
            buttonLine << "review-button index=" << buttonIndex << " x=" << std::lround(button.x)
                       << " y=" << std::lround(button.y) << " w=" << std::lround(button.w)
                       << " h=" << std::lround(button.h) << " hit=" << hit;
            tickAuditText += buttonLine.str();
            tickAuditText += '\n';
          }
          // A point above the bar must answer "no button": otherwise a press meant for the
          // strip underneath would be swallowed by the review.
          const int above = tf2::native::reviewButtonAt(overlay, overlay.x + overlay.w * 0.5f,
              overlay.y - 4.0f);
          const int past = tf2::native::reviewButtonAt(overlay,
              overlay.x + overlay.w + 4.0f, overlay.y + overlay.h * 0.5f);
          std::ostringstream missLine;
          missLine << "review-miss above=" << above << " past=" << past
                   << " limit=" << tf2::native::kTimelineReviewButtonCount;
          tickAuditText += missLine.str();
          tickAuditText += '\n';
        }
        review.start(1000);
        const double dt = 1.0 / 60.0;
        const double ticksPerSecond = 4000.0 / 60.0;
        std::int32_t reviewTick = 1000;
        double reviewSpeed = 1.0;
        bool reviewPaused = false;
        double carry = 0.0;
        std::int64_t secondsMs = 0;
        std::int64_t phaseStartMs = 0;
        std::string lastKey;
        // One pump(): advance the machine the way a frame does, apply what it asked for, and
        // print the reading whenever it changes. The budget is a guard against a machine that
        // never parks -- a hang in a probe is a broken gate, not a failing assertion.
        const auto pump = [&](int maxSteps, bool stopAtWait, int stopIndex) {
          for (int step = 0; step < maxSteps; ++step) {
            review.update(dt, reviewTick);
            for (const tf2::native::TimelineReviewCommand& command : review.takeCommands()) {
              switch (command.kind) {
                case tf2::native::TimelineReviewCommand::Kind::Seek:
                  reviewTick = command.tick;
                  carry = 0.0;
                  break;
                case tf2::native::TimelineReviewCommand::Kind::Speed:
                  reviewSpeed = command.speed;
                  break;
                case tf2::native::TimelineReviewCommand::Kind::Pause:
                  reviewPaused = command.paused;
                  break;
              }
            }
            secondsMs += 17;  // 1/60 s, as an integer, so the printed times cannot drift
            if (!reviewPaused) {
              carry += ticksPerSecond * reviewSpeed * dt;
              const std::int32_t whole = static_cast<std::int32_t>(carry);
              carry -= static_cast<double>(whole);
              reviewTick += whole;
            }
            const tf2::native::TimelineReviewView view = review.view();
            std::ostringstream key;
            key << view.index << ':' << static_cast<int>(view.phase) << ':' << view.countdown
                << ':' << (view.autoNext ? 1 : 0);
            if (view.active && key.str() != lastKey) {
              std::ostringstream line;
              line << "review-step step=" << step << " atMs=" << secondsMs
                   << " durationMs=" << (secondsMs - phaseStartMs) << " index=" << view.index
                   << " phase=" << tf2::native::timelineReviewPhaseName(view.phase)
                   << " countdown=" << view.countdown << " start=" << view.startTick
                   << " end=" << view.endTick << " tick=" << reviewTick
                   << " speed=" << reviewSpeed << " paused=" << (reviewPaused ? 1 : 0)
                   << " auto=" << (view.autoNext ? 1 : 0);
              tickAuditText += line.str();
              tickAuditText += '\n';
              lastKey = key.str();
              phaseStartMs = secondsMs;
            }
            // Both stop conditions are checked AFTER the reading is printed, so the phase the
            // caller asked about is always in the output.
            if (view.active && stopAtWait
                && view.phase == tf2::native::TimelineReviewPhase::Wait) {
              return;
            }
            if (stopIndex >= 0 && view.active && view.index != stopIndex) return;
          }
        };
        pump(1800, true, -1);
        {
          const tf2::native::TimelineReviewView view = review.view();
          std::ostringstream parked;
          parked << "review-wait index=" << view.index << " phase="
                 << tf2::native::timelineReviewPhaseName(view.phase) << " tick=" << reviewTick
                 << " speed=" << reviewSpeed << " paused=" << (reviewPaused ? 1 : 0);
          tickAuditText += parked.str();
          tickAuditText += '\n';
        }
        // The buttons, on the machine rather than on the overlay: next, then replay, then auto.
        const int beforeStep = review.view().index;
        review.step(1);
        pump(2, false, -1);
        {
          const tf2::native::TimelineReviewView view = review.view();
          std::ostringstream line;
          line << "review-nav action=next from=" << beforeStep << " index=" << view.index
               << " phase=" << tf2::native::timelineReviewPhaseName(view.phase);
          tickAuditText += line.str();
          tickAuditText += '\n';
        }
        const int beforeReplay = review.view().index;
        review.replay();
        pump(2, false, -1);
        {
          const tf2::native::TimelineReviewView view = review.view();
          std::ostringstream line;
          line << "review-nav action=replay from=" << beforeReplay << " index=" << view.index
               << " phase=" << tf2::native::timelineReviewPhaseName(view.phase);
          tickAuditText += line.str();
          tickAuditText += '\n';
        }
        review.toggleAuto();
        {
          const tf2::native::TimelineReviewView view = review.view();
          std::ostringstream line;
          line << "review-nav action=auto index=" << view.index << " auto=" << (view.autoNext ? 1 : 0);
          tickAuditText += line.str();
          tickAuditText += '\n';
        }
        {
          const int autoFrom = review.view().index;
          pump(1800, false, autoFrom);
          std::ostringstream line;
          line << "review-auto from=" << autoFrom << " to=" << review.view().index << " ticks="
               << reviewTick;
          tickAuditText += line.str();
          tickAuditText += '\n';
        }
        // Escape: the machine does not own the transport, it asks for the restore. The seek it
        // queues is the same request a scrub makes, so the tick that comes back is the one the
        // review started from, not the one it ended on.
        review.stop();
        for (const tf2::native::TimelineReviewCommand& command : review.takeCommands()) {
          if (command.kind == tf2::native::TimelineReviewCommand::Kind::Seek) {
            reviewTick = command.tick;
          } else if (command.kind == tf2::native::TimelineReviewCommand::Kind::Pause) {
            reviewPaused = command.paused;
          }
        }
        {
          const tf2::native::TimelineReviewView view = review.view();
          std::ostringstream line;
          line << "review-restore saved=" << view.savedTick << " tick=" << reviewTick
               << " ok=" << (reviewTick == view.savedTick ? 1 : 0)
               << " active=" << (view.active ? 1 : 0) << " phase="
               << tf2::native::timelineReviewPhaseName(view.phase);
          tickAuditText += line.str();
          tickAuditText += '\n';
        }
      }
      if (cosmeticsTick >= 0) {
        // The schema is an OPTIONAL input: it is a game asset, not part of this
        // repository. Absent it, the table still runs and every instance that only
        // the schema could answer is counted as pathless -- never guessed.
        tf2::native::WearableTableRequest request;
        request.tick = cosmeticsTick;
        std::unique_ptr<tf2::native::ItemSchema> itemSchema;
        tf2::native::AssetRoot assets;
        if (!tfRoot.empty()) {
          assets = tf2::native::AssetRoot::fromPath(tfRoot);
        } else {
          // Same helper the product uses to walk a Steam root, minus the registry
          // enumeration: a probe given no path should not read the registry.
          assets = tf2::native::AssetRoot::findInstalled(
              tf2::native::AssetRoot::steamLibraryCandidates(
                  {std::filesystem::path(L"C:\\Program Files (x86)\\Steam"),
                   std::filesystem::path(L"C:\\Program Files\\Steam"),
                   std::filesystem::path(L"D:\\SteamLibrary")}));
        }
        request.assetRootValid = assets.valid();
        if (assets.valid()) {
          request.assetRootDescribe = assets.describe();
          std::string schemaError;
          itemSchema = tf2::native::ItemSchema::load(
              assets.tfDirectory / L"scripts/items/items_game.txt", schemaError);
          if (static_cast<bool>(itemSchema)) {
            request.schema = itemSchema.get();
          } else {
            request.schemaError = schemaError.empty() ? std::string("items_game.txt absent")
                                                       : schemaError;
          }
        } else {
          request.schemaError = tfRoot.empty() ? std::string("no asset root found; pass --tf-root")
                                               : std::string("no asset root at --tf-root");
        }
        const tf2::native::WearableInstanceTable table =
            tf2::native::buildWearableInstanceTable(summary, request);
        const std::wstring tableLines = tf2::native::formatWearableTableLines(table);
        // formatWearableTableLines widens each byte one-for-one (it is a dump body, not
        // text that goes through a locale), so narrowing back here is exact. The
        // implicit iterator-range assign would be a C4244 narrowing warning at /W4.
        cosmeticsTableText.clear();
        cosmeticsTableText.reserve(tableLines.size());
        for (const wchar_t ch : tableLines) {
          cosmeticsTableText.push_back(static_cast<char>(ch));
        }
      }

      std::string firstTempClassName;
      for (const auto& serverClass : summary.serverClassSchemas) {
        if (serverClass.id == static_cast<std::uint16_t>(summary.firstTempEntityFailureClass)) {
          firstTempClassName = serverClass.name;
          break;
        }
      }
      std::string firstEntityClassName;
      std::size_t firstEntityPropCount = 0;
      for (const auto& serverClass : summary.serverClassSchemas) {
        if (serverClass.id != static_cast<std::uint16_t>(summary.firstEntityPropFailureClass)) continue;
        firstEntityClassName = serverClass.name;
        for (const auto& table : summary.sendTableSchemas) {
          if (table.name == serverClass.dataTable) firstEntityPropCount = table.flattenedProps.size();
        }
        break;
      }
      const auto wide = [](const std::string& value) {
        return std::wstring(value.begin(), value.end());
      };
      if (eventLimit >= 0) {
        // Dedupe key is (tick, packetOrdinal, messageBit), NOT tick: bagel has
        // 2,915 ticks with more than one event and tick 334 alone carries 209,
        // so a tick-only key silently loses almost every same-tick event.
        std::set<std::tuple<std::int32_t, std::uint32_t, std::uint32_t>> seen;
        for (const auto& event : summary.gameEvents) {
          const auto key = std::make_tuple(event.tick, event.packetOrdinal, event.messageBit);
          if (!seen.insert(key).second) { ++eventDupes; continue; }
          if (eventLimit > 0 && eventRows >= static_cast<std::size_t>(eventLimit)) break;
          eventDump += std::to_string(event.tick);
          eventDump += '\t';
          eventDump += std::to_string(event.eventId);
          eventDump += '\t';
          eventDump += event.name;
          eventDump += '\t';
          for (std::size_t field = 0; field < event.fields.size(); ++field) {
            if (field != 0) eventDump += ';';
            eventDump += event.fields[field].first;
            eventDump += '=';
            eventDump += event.fields[field].second;
          }
          eventDump += '\n';
          ++eventRows;
        }
      }
      std::wcout << L" scan=" << (scanOk ? 1 : 0)
                << L" source_tv=" << (summary.sourceTv ? 1 : 0)
                << L" server_name=" << std::wstring(summary.serverName.begin(), summary.serverName.end())
                << L" server_map=" << std::wstring(summary.serverMap.begin(), summary.serverMap.end())
                << L" setview_count=" << summary.setViewCount
                << L" last_view_entity=" << summary.lastViewEntity
                << L" signon_states=" << summary.signonStateCount
                << L" last_signon=" << summary.lastSignonState
                << L" classes=" << summary.serverClassCount
                << L" class_info=" << summary.classInfoCount
                << L" datatable_packets=" << summary.dataTablePacketCount
                << L" datatable_defs=" << summary.dataTableDefinitionCount
                << L" datatable_classes=" << summary.dataTableServerClassCount
                << L" packets_scanned=" << summary.packetsScanned
                << L" malformed_packets=" << summary.malformedPackets
                << L" temp_events=" << summary.tempEventCount
                << L" temp_failures=" << summary.tempEventDecodeFailures
                << L" particles=" << summary.tempParticleEffectCount
                << L" explosions=" << summary.tempExplosionCount
                << L" firebullets=" << summary.tempFireBulletsCount
                << L" projectiles=" << summary.projectileTimeline.size()
                << L" sounds=" << summary.soundEventCount
                << L" sound_failures=" << summary.decodedSoundEventFailures
                << L" sound_matches=" << summary.decodedSoundResourceMatches
                << L" sound_misses=" << summary.decodedSoundResourceMisses
                // P3b/N21: the decoded list can only hold events from messages whose raw payload
                // was captured (64 KiB / 4096-message cap, native/src/demo_header_sound.cpp).
                // counted / dropped / decoded make that cap visible, and the dropped total is
                // split by reason (task B): a designed drop is never decoded, so sound_failures
                // now counts only messages whose payload was captured.
                << L" sound_messages=" << summary.soundMessageCount
                << L" sound_dropped=" << summary.rawSoundMessagesDropped
                << L" sound_dropped_payload_too_large=" << summary.rawSoundMessagesDroppedPayloadTooLarge
                << L" sound_dropped_message_cap=" << summary.rawSoundMessagesDroppedMessageCap
                << L" sound_decoded=" << summary.decodedSoundEvents.size()
                << L" sound_decoded_cap_drops=" << summary.decodedSoundEventCapDrops
                << L" entities=" << summary.packetEntityUpdates
                << L" entity_failures=" << summary.packetEntityDecodeFailures
                << L" entity_header_failures=" << summary.entityUpdateHeaderFailures
                << L" entity_unknown_state_failures=" << summary.entityUnknownStateFailures
                << L" entity_missing_table_failures=" << summary.entityPropMissingTableFailures
                << L" entity_prop_index_failures=" << summary.entityPropIndexFailures
                << L" entity_prop_value_failures=" << summary.entityPropValueFailures
                << L" entity_history_gap=" << (summary.entityHistoryHasGap ? 1 : 0)
                << L" entity_history_delta_misses=" << summary.entityHistoryDeltaBaseMisses
                << L" entity_history_packets=" << summary.entityHistoryPackets.size()
                << L" entity_history_events=" << summary.entityHistoryEvents.size()
                << L" entity_history_checkpoints=" << summary.entityHistoryCheckpoints.size()
                << L" entity_history_first_tick=" << (summary.entityHistoryCheckpoints.empty() ? -1 : summary.entityHistoryCheckpoints.front().tick)
                << L" entity_history_last_tick=" << (summary.entityHistoryCheckpoints.empty() ? -1 : summary.entityHistoryCheckpoints.back().tick)
                << L" entity_delta_count=" << summary.packetEntityDeltaCount
                << L" entity_delta_base_unavailable=" << summary.packetEntityDeltaBaseUnavailableCount
                << L" first_delta_tick=" << summary.firstPacketEntitiesDeltaTick
                << L" first_delta_from=" << summary.firstPacketEntitiesDeltaFrom
                << L" first_unavailable_tick=" << summary.firstPacketEntitiesUnavailableTick
                << L" first_unavailable_from=" << summary.firstPacketEntitiesUnavailableFrom
                << L" first_unknown_tick=" << summary.firstEntityUnknownStateTick
                << L" first_unknown_entity=" << summary.firstEntityUnknownStateEntity
                << L" first_unknown_update=" << summary.firstEntityUnknownStateUpdate
                << L" first_unknown_max=" << summary.firstEntityUnknownStateMaxEntries
                << L" first_unknown_entries=" << summary.firstEntityUnknownStateUpdatedEntries
                << L" first_unknown_payload=" << summary.firstEntityUnknownStatePayloadBits
                << L" first_unknown_diff=" << summary.firstEntityUnknownStateDiff
                << L" first_entities_tick=" << summary.firstPacketEntitiesTick
                << L" first_entities_max=" << summary.firstPacketEntitiesMaxEntries
                << L" first_entities_entries=" << summary.firstPacketEntitiesUpdatedEntries
                << L" first_entities_payload=" << summary.firstPacketEntitiesPayloadBits
                << L" first_entities_delta=" << summary.firstPacketEntitiesDelta
                << L" first_enter_tick=" << summary.firstPacketEntitiesEnterTick
                << L" first_preserve_tick=" << summary.firstPacketEntitiesPreserveTick
                << L" first_entity_update_bit=" << summary.firstPacketEntitiesFirstUpdateBit
                << L" first_entity_update_diff=" << summary.firstPacketEntitiesFirstDiff
                << L" first_entities_message_bit=" << summary.firstPacketEntitiesMessageBit
                << L" first_entity_failure_stage=" << wide(summary.firstEntityPropFailureStage)
                << L" first_entity_failure_tick=" << summary.firstEntityPropFailureTick
                << L" first_entity_failure_name=" << wide(summary.firstEntityPropFailureName)
                << L" first_entity_failure_class=" << summary.firstEntityPropFailureClass
                << L" first_entity_failure_index=" << summary.firstEntityPropFailureIndex
                << L" first_entity_failure_entity=" << summary.firstEntityPropFailureEntity
                << L" first_entity_failure_type=" << summary.firstEntityPropFailureType
                << L" first_entity_failure_flags=" << summary.firstEntityPropFailureFlags
                << L" first_entity_failure_bits=" << summary.firstEntityPropFailureBits
                << L" first_entity_failure_class_name=" << wide(firstEntityClassName)
                << L" first_entity_failure_prop_count=" << firstEntityPropCount
                << L" first_temp_failure_stage=" << wide(summary.firstTempEntityFailureStage)
                << L" first_temp_failure_name=" << wide(summary.firstTempEntityFailureName)
                << L" first_temp_failure_class=" << summary.firstTempEntityFailureClass
                << L" first_temp_failure_class_name=" << wide(firstTempClassName)
                << L" first_temp_failure_type=" << summary.firstTempEntityFailureType
                << L" first_temp_failure_flags=" << summary.firstTempEntityFailureFlags
                << L" first_temp_failure_bits=" << summary.firstTempEntityFailureBits
                << L" first_temp_failure_tick=" << summary.firstTempEntityFailureTick
                << L" unknown_packets=" << summary.unknownMessagePackets
                << L" eventlists=" << summary.gameEventListCount
                << L" events=" << summary.gameEventCount
                << L" eventdefs=" << summary.gameEventDefinitionsParsed
                << L" eventdecoded=" << summary.gameEventDecoded
                << L" eventfail=" << summary.gameEventDecodeFailures
                << L" eventunknown=" << summary.gameEventUnknownId
                << L" event_rows=" << eventRows
                << L" event_dupes=" << eventDupes;
      std::wcout << L" fixangle_valid=" << (summary.lastFixAngleValid ? 1 : 0)
                 << L" fixangle_relative=" << (summary.lastFixAngleRelative ? 1 : 0)
                 << L" fixangle=" << summary.lastFixAngle[0] << L"," << summary.lastFixAngle[1]
                 << L"," << summary.lastFixAngle[2]
                 << L" camera_track=" << summary.viewSamples.size()
                 << L" camera_track_dropped=" << summary.viewSamplesDropped
                 << L" view_signon_samples=" << summary.signonViewSamples
                 << L" view_out_of_order=" << summary.viewSamplesOutOfOrder
                 << L" view_out_of_order_after_repair=" << summary.viewSamplesOutOfOrderAfterRepair
                 << L" view_duplicates=" << summary.viewSamplesDuplicates
                 << L" view_strictly_increasing=" << (summary.viewSamplesOrdered ? 1 : 0)
                 << L" first_signon_entry_tick=" << summary.firstSignonEntryTick
                 << L" first_data_entry_tick=" << summary.firstDataEntryTick
                 << L" last_data_entry_tick=" << summary.lastDataEntryTick
                 << L" first_data_net_tick=" << summary.firstDataNetTick
                 << L" net_minus_entry=" << (summary.firstDataNetTick - summary.firstDataEntryTick)
                 << L" view_ordered=" << (summary.viewSamplesOrdered ? 1 : 0)
                 << L" packet_server_ticks=" << summary.packetServerTicks.size()
                 << L" data_packets=" << summary.dataPacketCount
                 << L" server_tick_held=" << summary.serverTickHeldCount
                 << L" server_tick_known_count=" << summary.serverTickKnownCount
                 << L" server_tick_gaps=" << summary.serverTickGaps
                 << L" server_tick_stalls=" << summary.serverTickStalls
                 << L" fixangle_samples=" << summary.fixAngleSamples.size()
                 << L" packets_with_own_net_tick=" << summary.packetsWithOwnNetTick
                 << L" first_data_packet_own_net_tick=" << summary.firstDataPacketOwnNetTick;
      // CA-02a sizing: the row count, the byte count the retention actually holds
      // (vector capacity, not size), and the counters that explain where the rows
      // went. A stride run prints the same rows-per-tick ratio at a larger stride.
      if (entityTransformTrack) {
        const tf2::native::EntityTransformTrackStats transformStats =
            tf2::native::summarizeEntityTransformTrack(summary);
        std::wcout << L" entity_transform_rows=" << transformStats.rows
                   << L" entity_transform_lifetimes=" << transformStats.lifetimes
                   << L" entity_transform_entities=" << transformStats.entities
                   << L" entity_transform_moving_lifetimes=" << transformStats.movingLifetimes
                   << L" entity_transform_player_lifetimes=" << transformStats.playerLifetimes
                   << L" entity_transform_model_lifetimes=" << transformStats.modelLifetimes
                   << L" entity_transform_dormant_rows=" << transformStats.dormantRows
                   << L" entity_transform_first_tick=" << transformStats.firstTick
                   << L" entity_transform_last_tick=" << transformStats.lastTick
                   << L" entity_transform_bytes=" << transformStats.retainedBytes
                   << L" entity_transform_packets=" << transformStats.packetsScanned
                   << L" entity_transform_slots_walked=" << transformStats.slotsWalked
                   << L" entity_transform_rows_unchanged=" << transformStats.rowsUnchanged
                   << L" entity_transform_rows_stride_skipped=" << transformStats.rowsStrideSkipped
                   << L" entity_transform_lifetimes_not_drawable=" << transformStats.lifetimesNotDrawable
                   << L" entity_transform_dropped=" << transformStats.droppedRows
                   << L" entity_transform_stopped=" << (transformStats.captureStopped ? 1 : 0)
                   << L" entity_transform_stride=" << entityTransformStride
                   << L" entity_transform_dormant_departures=" << summary.entityDormantDepartures
                   << L" entity_transform_dormant_returns=" << summary.entityDormantReturns
                   << L" entity_transform_slots_skipped=" << summary.entityTransformSlotsSkipped;
        if (!summary.entityTransformAppendMillis.empty()) {
          double appendTotal = 0.0;
          double appendWorst = 0.0;
          for (const double appendMs : summary.entityTransformAppendMillis) {
            appendTotal += appendMs;
            if (appendMs > appendWorst) appendWorst = appendMs;
          }
          std::wcout << L" entity_transform_append_ms_avg="
                     << (appendTotal / static_cast<double>(summary.entityTransformAppendMillis.size()))
                     << L" entity_transform_append_ms_max=" << appendWorst;
        }
        if (entityInterpCheck) {
          const tf2::native::EntityInterpIndex interpIndex =
              tf2::native::buildEntityInterpIndex(summary.entityTransformSamples);
          tf2::native::EntityInterpLimits interpLimits;
          interpLimits.enabled = true;
          interpLimits.tickIntervalSeconds =
              tf2::native::demoTickRate(header) > 0.0 ? (1.0 / tf2::native::demoTickRate(header)) : (1.0 / 66.0);
          bool foundLerpCase = false;
          bool foundDormantExample = false;
          bool foundParentExample = false;
          bool firstPacketDormantObs = false;
          std::uint64_t dormantBrackets = 0;
          std::uint64_t dormantViolations = 0;
          std::uint64_t parentBrackets = 0;
          std::uint64_t parentViolations = 0;
          // Slot-side counters (S18.1). The series walk below is the generation path and
          // cannot see the product's question, which is asked per SLOT with no generation
          // (main_entity_snapshot.cpp passes index.slotSeries). A slot reused across
          // lifetimes used to answer "ambiguous" and therefore never blend; the fix
          // resolves the lifetime by scene tick, so these counters exist to prove the
          // product question is now answered and that a genuine overlap still refuses.
          std::uint64_t slotBrackets = 0;
          std::uint64_t slotResolvedLifetimes = 0;
          std::uint64_t slotNoLifetime = 0;
          std::uint64_t slotAmbiguous = 0;
          std::uint64_t slotRecycledResolved = 0;
          // Every slot that carries more than one lifetime. BEFORE the fix each of these
          // answered "ambiguous" unconditionally (entity_interp_view.cpp refused on
          // seriesIds.size() != 1 without consulting the tick), so this counter IS the
          // pre-fix ambiguous count and makes the before/after contrast exact rather than
          // inferred: before == slotMultiLifetime, after == slotAmbiguous (+ no-lifetime).
          std::uint64_t slotMultiLifetime = 0;
          std::int32_t firstEntityTick = summary.firstPacketEntitiesTick;
          // Every bracket in the demo is counted. An early exit on "one of each seen"
          // would hide the later bracket that blends across dormancy or across a live
          // parent, which is the failure this check exists to catch (group-c F6).
          for (const auto& series : interpIndex.series) {
            if (series.rowCount < 2u) continue;
            for (std::uint32_t offset = 0; offset + 1u < series.rowCount; ++offset) {
              const auto& left = summary.entityTransformSamples[interpIndex.order[series.firstRow + offset]];
              const auto& right = summary.entityTransformSamples[interpIndex.order[series.firstRow + offset + 1u]];
              if (right.tick <= left.tick) continue;
              const double midTick = static_cast<double>(left.tick) + 0.5 * static_cast<double>(right.tick - left.tick);
              const auto res = tf2::native::interpolatedTransform(
                  summary.entityTransformSamples, interpIndex, series.entityIndex, series.generation, midTick, interpLimits);
              const bool isDormantBracket =
                  ((left.flags & tf2::native::kEntityTransformDormant) != 0)
                  || ((right.flags & tf2::native::kEntityTransformDormant) != 0);
              const bool hasLiveParent =
                  ((left.flags & tf2::native::kEntityTransformHasMoveParent) != 0)
                  || left.moveParent >= 0
                  || ((right.flags & tf2::native::kEntityTransformHasMoveParent) != 0)
                  || right.moveParent >= 0;
              const bool held = std::strcmp(res.source, "hold") == 0;
              if (isDormantBracket) {
                ++dormantBrackets;
                if (!(held && std::strcmp(res.reason, "dormant") == 0)) ++dormantViolations;
                if (!foundDormantExample) {
                  foundDormantExample = true;
                  std::wcout << L" entity_interp_dormant_ent=" << series.entityIndex
                             << L" entity_interp_dormant_left=" << left.tick
                             << L" entity_interp_dormant_right=" << right.tick
                             << L" entity_interp_dormant_src=" << res.source
                             << L" entity_interp_dormant_reason=" << res.reason;
                }
                if (firstEntityTick >= 0 && left.tick <= firstEntityTick + 2
                    && held && std::strcmp(res.reason, "dormant") == 0 && !firstPacketDormantObs) {
                  firstPacketDormantObs = true;
                  std::wcout << L" entity_interp_first_pkt_ent=" << series.entityIndex
                             << L" entity_interp_first_pkt_left=" << left.tick
                             << L" entity_interp_first_pkt_right=" << right.tick;
                }
              } else if (hasLiveParent) {
                // A live move parent on either end means the row's own origin is not
                // what a renderer uses (demo_header.h:543-544), so this bracket must
                // hold. A demo without such an entity reports 0 brackets instead of
                // failing: demanding one would fake a red on a legitimate demo.
                ++parentBrackets;
                if (!(held && std::strcmp(res.reason, "parent") == 0)) ++parentViolations;
                if (!foundParentExample) {
                  foundParentExample = true;
                  std::wcout << L" entity_interp_parent_ent=" << series.entityIndex
                             << L" entity_interp_parent_left=" << left.tick
                             << L" entity_interp_parent_right=" << right.tick
                             << L" entity_interp_parent_src=" << res.source;
                }
              }
              if (!foundLerpCase && std::strcmp(res.source, "lerp") == 0 && std::strcmp(res.reason, "ok") == 0) {
                foundLerpCase = true;
                std::wcout << L" entity_interp_lerp_ent=" << series.entityIndex
                           << L" entity_interp_lerp_left=" << left.tick
                           << L" entity_interp_lerp_right=" << right.tick
                           << L" entity_interp_lerp_src=" << res.source;
              }
            }
          }
          // Slot-side arm: ask exactly the question the product asks, per slot and
          // without a generation, at the midpoint of each retained row pair. A slot that
          // carries one lifetime must answer through that lifetime; a slot that carries
          // several lifetimes must resolve by tick when the tick falls inside exactly one
          // of them, and must still refuse with "ambiguous" only when two lifetimes
          // overlap the tick. "no-lifetime" (tick before every retained row) is a legal
          // refusal and is counted, not treated as a violation.
          for (std::size_t slot = 0; slot < interpIndex.slotSeries.size(); ++slot) {
            const auto& slotLifetimes = interpIndex.slotSeries[slot];
            if (slotLifetimes.empty()) continue;
            std::uint32_t rowsInSlot = 0u;
            for (const std::uint32_t seriesId : slotLifetimes) {
              if (seriesId >= interpIndex.series.size()) continue;
              rowsInSlot += interpIndex.series[seriesId].rowCount;
            }
            if (rowsInSlot < 2u) continue;
            const auto& firstSeries = interpIndex.series[slotLifetimes.front()];
            const std::int32_t slotFirstTick = firstSeries.firstTick;
            const std::int32_t slotLastTick = [&]() {
              std::int32_t last = firstSeries.lastTick;
              for (const std::uint32_t seriesId : slotLifetimes) {
                if (seriesId >= interpIndex.series.size()) continue;
                last = std::max(last, interpIndex.series[seriesId].lastTick);
              }
              return last;
            }();
            if (slotLastTick <= slotFirstTick) continue;
            const double slotMidTick =
                static_cast<double>(slotFirstTick) + 0.5 * static_cast<double>(slotLastTick - slotFirstTick);
            const auto slotBracket = tf2::native::entityInterpBracketAtSeries(
                summary.entityTransformSamples, interpIndex, static_cast<std::uint16_t>(slot),
                slotLifetimes, slotMidTick, interpLimits);
            ++slotBrackets;
            if (slotLifetimes.size() > 1u) ++slotMultiLifetime;
            if (std::strcmp(slotBracket.reason, "no-lifetime") == 0) {
              ++slotNoLifetime;
            } else if (std::strcmp(slotBracket.reason, "ambiguous") == 0) {
              ++slotAmbiguous;
            } else if (slotBracket.valid) {
              ++slotResolvedLifetimes;
              if (slotLifetimes.size() > 1u) ++slotRecycledResolved;
            }
          }
          // The verdict is the per-bracket violation count and nothing else: no dormant
          // bracket may blend, no live-parent bracket may blend, and at least one real
          // blend must exist. 'dormantBrackets > 0' is there SOLELY to guarantee the
          // coverage of this case: with no dormant bracket the check is vacuous, and
          // --entity-interp-red-late (dormancy collection off) would flip from red to
          // UNEXPECTED PASS. It is a coverage precondition, never a correctness
          // judgement, and it is not a threshold that may be relaxed later.
          const bool interpCheckPass =
              foundLerpCase && dormantBrackets > 0u
              && dormantViolations == 0u && parentViolations == 0u;
          std::wcout << L" entity_interp_series=" << interpIndex.series.size()
                     << L" entity_interp_dormant_brackets=" << dormantBrackets
                     << L" entity_interp_dormant_violations=" << dormantViolations
                     << L" entity_interp_parent_brackets=" << parentBrackets
                     << L" entity_interp_parent_violations=" << parentViolations
                     << L" entity_interp_lerp_found=" << (foundLerpCase ? 1 : 0)
                     // Same value as lerp_found under the name group-c asked for, so a
                     // FAIL can be attributed without guessing: lerp_case=0 means no
                     // blend was ever exercised (coverage hole), lerp_case=1 with a
                     // violation count above zero means a hold rule actually broke.
                     << L" entity_interp_lerp_case=" << (foundLerpCase ? 1 : 0)
                     << L" entity_interp_first_pkt_obs=" << (firstPacketDormantObs ? 1 : 0)
                     << L" entity_interp_slot_brackets=" << slotBrackets
                     << L" entity_interp_slot_resolved=" << slotResolvedLifetimes
                     << L" entity_interp_slot_multi_lifetime=" << slotMultiLifetime
                     << L" entity_interp_slot_recycled_resolved=" << slotRecycledResolved
                     << L" entity_interp_slot_no_lifetime=" << slotNoLifetime
                     << L" entity_interp_slot_ambiguous=" << slotAmbiguous
                     << L" entity_interp_check=" << (interpCheckPass ? L"PASS" : L"FAIL");
          if (!interpCheckPass) failureCode = 1;
        }
      }
      if (cameraTrack) {
        std::size_t cameraFirstInversion = 0;
        const bool cameraOrdered =
            tf2::native::cameraTickOrderingHolds(summary, &cameraFirstInversion);
        const long long cameraFirstRowTick = summary.cameraTickSamples.empty()
            ? -1 : static_cast<long long>(summary.cameraTickSamples.front().tick);
        const long long cameraLastRowTick = summary.cameraTickSamples.empty()
            ? -1 : static_cast<long long>(summary.cameraTickSamples.back().tick);
        // N12-C: the track is expected to start where the first PacketEntities
        // carries a view target. Count what sits below that line and echo the
        // first ticks, so a head gap is measured rather than argued about.
        std::size_t cameraRowsBeforeEntities = 0;
        for (const tf2::native::CameraTickSample& cameraRow : summary.cameraTickSamples) {
          if (static_cast<long long>(cameraRow.tick) < static_cast<long long>(summary.firstPacketEntitiesTick)) {
            ++cameraRowsBeforeEntities;
          }
        }
        std::wstring cameraFirst5;
        for (std::size_t cameraSampleIndex = 0;
             cameraSampleIndex < summary.cameraTickSamples.size() && cameraSampleIndex < 5u;
             ++cameraSampleIndex) {
          if (cameraSampleIndex != 0) cameraFirst5 += L",";
          cameraFirst5 += std::to_wstring(summary.cameraTickSamples[cameraSampleIndex].tick);
        }
        std::wcout << L" camera_rows=" << summary.cameraRows
                   << L" camera_rows_dropped=" << summary.cameraRowsDropped
                   << L" camera_row_tick_mismatch=" << summary.cameraRowTickMismatch
                   << L" camera_identity_mismatch=" << summary.cameraIdentityMismatch
                   << L" camera_identity_rebuilt=" << summary.cameraIdentityRebuilt
                   << L" camera_rows_no_tick=" << summary.cameraRowsNoTick
                   << L" camera_rows_incomplete_packet=" << summary.cameraRowsIncompletePacket
                   << L" camera_rows_no_target=" << summary.cameraRowsNoTarget
                   << L" camera_first_no_target_tick=" << summary.cameraFirstNoTargetTick
                   << L" camera_duplicate_tick_rows=" << summary.cameraDuplicateTickRows
                   << L" camera_packets_with_set_view=" << summary.cameraPacketsWithSetView
                   << L" camera_set_view_before_entities=" << summary.cameraPacketsSetViewBeforeEntities
                   << L" camera_set_view_after_entities=" << summary.cameraPacketsSetViewAfterEntities
                   << L" camera_tick_ordering=" << (cameraOrdered ? 1 : 0)
                   << L" camera_first_inversion=" << cameraFirstInversion
                   << L" camera_tick_samples=" << summary.cameraTickSamples.size()
                   << L" camera_first_row_tick=" << cameraFirstRowTick
                   << L" camera_last_row_tick=" << cameraLastRowTick
                   << L" camera_rows_before_first_entities=" << cameraRowsBeforeEntities
                   << L" camera_first5_ticks=" << cameraFirst5
                   << L" camera_bytes=" << (summary.cameraTickSamples.size() * sizeof(tf2::native::CameraTickSample));
      }
      // N21(c)/task-29 evidence: one row per retained temp-entity event.
      // Columns: tick, class, player, weaponId, mode, seed, x, y, z. A missing
      // field prints '-' instead of a zero, so "the wire did not carry it" and
      // "the wire carried 0" stay distinguishable.
      if (tempLimit >= 0) {
        for (const auto& event : summary.tempEntityEvents) {
          if (tempLimit > 0 && tempRows >= static_cast<std::size_t>(tempLimit)) break;
          tempDumpText += std::to_string(event.tick);
          tempDumpText += '\t';
          tempDumpText += event.className;
          tempDumpText += '\t';
          tempDumpText += event.hasPlayer ? std::to_string(event.player) : "-";
          tempDumpText += '\t';
          tempDumpText += event.hasWeaponId ? std::to_string(event.weaponId) : "-";
          tempDumpText += '\t';
          tempDumpText += event.hasMode ? std::to_string(event.mode) : "-";
          tempDumpText += '\t';
          tempDumpText += event.hasSeed ? std::to_string(event.seed) : "-";
          if (event.hasOrigin) {
            char position[96] = {};
            std::snprintf(position, sizeof(position), "\t%.2f\t%.2f\t%.2f",
              static_cast<double>(event.origin[0]), static_cast<double>(event.origin[1]),
              static_cast<double>(event.origin[2]));
            tempDumpText += position;
          } else {
            tempDumpText += "\t-\t-\t-";
          }
          tempDumpText += '\n';
          ++tempRows;
        }
      }
      if (viewModelCensus) {
        const auto& census = tickAuditCapture.viewModelCensus();
        tempDumpText += "vm-census entities=" + std::to_string(census.size()) + '\n';
        if (snapshotTick >= 0) {
          const auto limit = summary.viewModelSequenceLimitTick;
          tempDumpText += "vm-timeline requested=" + std::to_string(snapshotTick)
            + " rows=" + std::to_string(summary.viewModelSequenceRows)
            + " limitTick=" + std::to_string(limit) + '\n';
          if (limit < 0 || snapshotTick < limit) {
            const auto modelPath = [&](std::uint32_t index) {
              if (index == 0 || index > UINT16_MAX) return std::string("-");
              const auto model = summary.modelPrecache.find(static_cast<std::uint16_t>(index));
              return model == summary.modelPrecache.end() ? std::string("-") : model->second;
            };
            for (const auto& series : summary.viewModelSequences) {
              const auto& rows = series.second;
              const auto after = std::upper_bound(rows.begin(), rows.end(), snapshotTick,
                [](std::int32_t tick, const tf2::native::ViewModelSequenceSample& row) {
                  return tick < row.tick;
                });
              if (after == rows.begin()) continue;
              const auto& row = *(after - 1);
              const auto classIndex = static_cast<std::size_t>(row.weaponClass);
              const std::string weaponClass = classIndex < summary.serverClassSchemas.size()
                ? summary.serverClassSchemas[classIndex].name : "-";
              tempDumpText += "vm-at-tick slot=" + std::to_string(series.first)
                + " tick=" + std::to_string(row.tick)
                + " start=" + std::to_string(row.startTick)
                + " index=" + std::to_string(row.viewModelIndex)
                + " hidden=" + (row.hidden ? "1" : "0")
                + " owner=" + std::to_string(row.owner)
                + " weapon=" + std::to_string(row.weapon)
                + " class=" + weaponClass
                + " sequence=" + std::to_string(row.sequence)
                + " model=" + modelPath(row.model)
                + " weaponModel=" + modelPath(row.weaponModel) + '\n';
            }
          }
        }
        for (const auto& item : census) {
          const auto& e = item.second;
          tempDumpText += "vm-entity index=" + std::to_string(e.entityIndex)
            + " class=" + e.className
            + " ticks=" + std::to_string(e.firstTick) + ".." + std::to_string(e.lastTick)
            + " sequenceWrites=" + std::to_string(e.sequenceWrites)
            + " sequenceChanges=" + std::to_string(e.sequenceChanges)
            + " distinctSequences=" + std::to_string(e.sequenceWritesByValue.size())
            + " parityWrites=" + std::to_string(e.parityWrites)
            + " parityChanges=" + std::to_string(e.parityChanges)
            // CA-05: 1 = no tick wrote m_nAnimationParity twice (see the struct comment).
            + " parityMaxPerTick=" + std::to_string(e.parityMaxWritesPerTick)
            + " parityMaxTick=" + std::to_string(e.parityMaxWritesTick)
            + " parityTickMonotonic=" + (e.parityTickMonotonic ? "1" : "0")
            + " modelChanges=" + std::to_string(e.modelChanges)
            + " cycleWrites=" + std::to_string(e.cycleWrites)
            + " playbackRateWrites=" + std::to_string(e.playbackRateWrites) + '\n';
          for (const auto& seq : e.sequenceWritesByValue) {
            const auto first = e.sequenceFirstTick.find(seq.first);
            tempDumpText += "vm-sequence index=" + std::to_string(e.entityIndex)
              + " sequence=" + std::to_string(seq.first)
              + " writes=" + std::to_string(seq.second)
              + " firstTick=" + std::to_string(first == e.sequenceFirstTick.end() ? -1 : first->second)
              + '\n';
          }
          for (const auto& step : e.transitions) {
            tempDumpText += "vm-transition index=" + std::to_string(e.entityIndex)
              + " tick=" + std::to_string(step.tick)
              + " from=" + std::to_string(step.from)
              + " to=" + std::to_string(step.to) + '\n';
          }
        }
      }
      if (fxCensus) {
        const auto& census = tickAuditCapture.fxCensus();
        tempDumpText += "fx-census props=" + std::to_string(census.props.size())
          + " chargeEdges=" + std::to_string(census.chargeEdges.size())
          + " condEdges=" + std::to_string(census.condEdges.size())
          + " condEdgesDropped=" + std::to_string(census.condEdgesDropped) + '\n';
        for (const auto& item : census.props) {
          std::string values;
          for (const auto& v : item.second.values) {
            if (!values.empty()) values += ',';
            values += std::to_string(v.first) + ':' + std::to_string(v.second);
          }
          tempDumpText += "fx-prop key=" + item.first
            + " writes=" + std::to_string(item.second.writes)
            + " changes=" + std::to_string(item.second.changes)
            + " values=" + (values.empty() ? std::string("-") : values)
            + " overflow=" + std::to_string(item.second.valuesOverflow) + '\n';
        }
        std::size_t printed = 0;
        for (const auto& edge : census.chargeEdges) {
          if (printed++ >= 64u) break;
          tempDumpText += "fx-charge tick=" + std::to_string(edge.tick)
            + " medigun=" + std::to_string(edge.medigun)
            + " owner=" + std::to_string(edge.owner)
            + " target=" + std::to_string(edge.target)
            + " item=" + std::to_string(edge.item)
            + " kind=" + tf2::native::medigunChargeKindName(tf2::native::medigunChargeKindForItem(edge.item))
            + " on=" + (edge.on ? "1" : "0") + '\n';
        }
        // Which bits rose on the medic / the patient within [-4, +33] ticks of a
        // charge starting, against how often each bit rises at all. A bit that
        // means "invulnerable" rises next to nearly every stock charge and rarely
        // anywhere else.
        struct Hit { std::size_t owner = 0; std::size_t target = 0; };
        std::map<std::string, std::map<std::pair<int, bool>, Hit>> byKind;
        std::map<std::string, std::size_t> chargesByKind;
        std::map<std::pair<int, bool>, std::size_t> totalRises;
        for (const auto& edge : census.condEdges) {
          constexpr std::uint32_t kZoomed = 1u << 1;  // TF_COND_ZOOMED
          if (edge.word == 0 && ((edge.rose | edge.fell) & kZoomed) != 0u) {
            tempDumpText += "fx-zoom tick=" + std::to_string(edge.tick)
              + " entity=" + std::to_string(edge.entity)
              + " source=" + (edge.conditionList ? "condition_bits" : "m_nPlayerCond")
              + " on=" + ((edge.rose & kZoomed) != 0u ? "1" : "0") + '\n';
          }
          // TF_COND_STEALTHED follows DISGUISED in Source's ETFCond (bit 4).
          constexpr std::uint32_t kStealthed = 1u << tf2::native::kFxCondStealthed;
          if (edge.word == 0 && ((edge.rose | edge.fell) & kStealthed) != 0u) {
            tempDumpText += "fx-cloak tick=" + std::to_string(edge.tick)
              + " entity=" + std::to_string(edge.entity)
              + " source=" + (edge.conditionList ? "condition_bits" : "m_nPlayerCond")
              + " on=" + ((edge.rose & kStealthed) != 0u ? "1" : "0") + '\n';
          }
          for (int b = 0; b < 32; ++b) {
            if ((edge.rose >> b) & 1u) ++totalRises[{edge.word * 32 + b, edge.conditionList}];
          }
        }
        for (const auto& charge : census.chargeEdges) {
          if (!charge.on) continue;
          const std::string kind = tf2::native::medigunChargeKindName(tf2::native::medigunChargeKindForItem(charge.item));
          ++chargesByKind[kind];
          std::map<std::pair<int, bool>, int> seen;  // bit -> 1 owner, 2 target, 3 both
          for (const auto& edge : census.condEdges) {
            if (edge.tick < charge.tick - 4 || edge.tick > charge.tick + 33) continue;
            const bool isOwner = edge.entity == charge.owner;
            const bool isTarget = charge.target >= 0 && edge.entity == charge.target;
            if (!isOwner && !isTarget) continue;
            for (int b = 0; b < 32; ++b) {
              if (((edge.rose >> b) & 1u) == 0u) continue;
              int& mask = seen[{edge.word * 32 + b, edge.conditionList}];
              mask |= (isOwner ? 1 : 0) | (isTarget ? 2 : 0);
            }
          }
          for (const auto& bit : seen) {
            Hit& hit = byKind[kind][bit.first];
            if (bit.second & 1) ++hit.owner;
            if (bit.second & 2) ++hit.target;
          }
        }
        for (const auto& kind : byKind) {
          for (const auto& bit : kind.second) {
            const auto total = totalRises.find(bit.first);
            tempDumpText += "fx-correlation kind=" + kind.first
              + " charges=" + std::to_string(chargesByKind[kind.first])
              + " bit=" + std::to_string(bit.first.first)
              + " list=" + (bit.first.second ? "condition_bits" : "m_nPlayerCond")
              + " ownerHits=" + std::to_string(bit.second.owner)
              + " targetHits=" + std::to_string(bit.second.target)
              + " risesAnywhere=" + std::to_string(total == totalRises.end() ? 0u : total->second) + '\n';
          }
        }
      }
      if (tubeCensus) {
        const auto& census = tickAuditCapture.tubeCensus();
        tempDumpText += "tube-census entities=" + std::to_string(census.entities.size()) + '\n';
        for (const auto& item : census.entities) {
          const auto& e = item.second;
          std::size_t unequal = 0;
          for (const auto& row : e.writes) {
            if (row.haveCurrent && row.haveGoal && row.current != row.goal) ++unequal;
          }
          tempDumpText += "tube-entity index=" + std::to_string(e.entityIndex)
            + " class=" + e.className
            + " currentWrites=" + std::to_string(e.currentWrites)
            + " goalWrites=" + std::to_string(e.goalWrites)
            + " pairChanges=" + std::to_string(e.pairChanges)
            + " unequalRows=" + std::to_string(unequal)
            + " firstTick=" + std::to_string(e.firstTick)
            + " lastTick=" + std::to_string(e.lastTick)
            + " lastCurrent=" + std::to_string(e.haveCurrent ? e.lastCurrent : -1)
            + " lastGoal=" + std::to_string(e.haveGoal ? e.lastGoal : -1)
            + " dropped=" + std::to_string(e.writesDropped) + '\n';
          for (const auto& row : e.writes) {
            tempDumpText += "tube-write index=" + std::to_string(e.entityIndex)
              + " tick=" + std::to_string(row.tick)
              + " current=" + std::to_string(row.haveCurrent ? row.current : -1)
              + " goal=" + std::to_string(row.haveGoal ? row.goal : -1)
              + " equal=" + ((row.haveCurrent && row.haveGoal && row.current == row.goal) ? "1" : "0")
              + '\n';
          }
          // The blend curve, sampled from the measured write ticks instead of
          // invented ones. A transition is a row where the pair turns UNEQUAL:
          // that tick's goal write is the tick Source stamps
          // m_flBarrelRotateBeginTime on and only there
          // (tf_weapon_grenadelauncher.cpp:622-630), and the next EQUAL row is
          // the server closing the 0.2666 s window. Printing the angle the
          // product would use at every tick between the two is what turns a
          // pair of ints into a curve a gate can read.
          for (std::size_t writeIndex = 1; writeIndex < e.writes.size(); ++writeIndex) {
            const auto& row = e.writes[writeIndex];
            if (!row.haveCurrent || !row.haveGoal || row.current == row.goal) continue;
            const auto& previous = e.writes[writeIndex - 1];
            tf2::native::GrenadeBarrelInput curve;
            curve.haveCurrent = true;
            curve.haveGoal = true;
            curve.current = static_cast<std::int32_t>(
              previous.haveCurrent ? previous.current : row.current);
            curve.goal = static_cast<std::int32_t>(row.goal);
            curve.blendBeginTick = row.tick;
            // The demo's own rate: 0.2666 s is 17.77 ticks at 66.6667 tps, which
            // is why the pair re-equalises 18 ticks later rather than 17.
            curve.tickRate = 66.6666641f;
            std::string values;
            std::string settledAt;
            float peak = 0.0f;
            for (std::int32_t step = 0; step <= 24; ++step) {
              curve.tick = row.tick + step;
              const auto angle = tf2::native::evaluateGrenadeBarrelAngle(curve);
              char cell[64];
              std::snprintf(cell, sizeof(cell), "%.3f", static_cast<double>(angle.angleDegrees));
              if (!values.empty()) values += ';';
              values += cell;
              if (angle.angleDegrees - static_cast<float>(curve.current) * 60.0f > peak) {
                peak = angle.partialDegrees;
              }
              if (angle.settled && settledAt.empty()) settledAt = std::to_string(step);
              if (angle.settled) break;
            }
            char numbers[128];
            std::snprintf(numbers, sizeof(numbers), " base=%.3f peak=%.3f settledAt=%s",
              static_cast<double>(static_cast<float>(curve.current) * 60.0f),
              static_cast<double>(peak),
              settledAt.empty() ? "-" : settledAt.c_str());
            tempDumpText += "tube-curve index=" + std::to_string(e.entityIndex)
              + " from=" + std::to_string(curve.current)
              + " to=" + std::to_string(curve.goal)
              + " begin=" + std::to_string(row.tick)
              + numbers
              + " values=" + values + '\n';
          }
        }
      }
      if (tempCensus) {
        std::size_t decoded = 0;
        std::vector<std::pair<std::string, std::size_t>> classes(
          summary.tempClassCensus.begin(), summary.tempClassCensus.end());
        for (const auto& entry : classes) decoded += entry.second;
        // Most frequent first; equal counts by name, so the order is a reading
        // and not hash-table iteration order.
        std::sort(classes.begin(), classes.end(),
          [](const std::pair<std::string, std::size_t>& a, const std::pair<std::string, std::size_t>& b) {
            if (a.second != b.second) return a.second > b.second;
            return a.first < b.first;
          });
        tempDumpText += "temp-retention decoded=" + std::to_string(decoded)
          + " kept=" + std::to_string(summary.tempEntityEvents.size())
          + " dropped_cap=" + std::to_string(summary.tempEntityEventsDroppedCap)
          + " cap=" + std::to_string(tf2::native::DemoNetworkSummary::kTempEntityRetentionCap)
          + " classes=" + std::to_string(classes.size())
          + " balanced=" + ((decoded == summary.tempEntityEvents.size() + summary.tempEntityEventsDroppedCap) ? "1" : "0")
          + '\n';
        for (const auto& entry : classes) {
          tempDumpText += "temp-class " + std::to_string(entry.second) + ' ' + entry.first + '\n';
        }
      }
      // N12-C step 2: the track's own row at each requested exact tick. Printed
      // only when --camera-row was given, so every other scan line stays
      // byte-identical to the step-1 output.
      for (const std::int32_t requestedCameraRow : cameraRowTicks) {
        const tf2::native::CameraTickQueryResult rowResult =
            tf2::native::queryCameraTickSample(summary, requestedCameraRow);
        std::wcout << L" camera_row_req=" << requestedCameraRow
                   << L" camera_row_hit=" << (rowResult.hit ? 1 : 0)
                   << L" camera_row_rows_at_tick=" << rowResult.rowsAtTick
                   << L" camera_row_prev=" << rowResult.previousTick
                   << L" camera_row_next=" << rowResult.nextTick;
        if (rowResult.sample != nullptr) {
          const tf2::native::CameraTickSample& row = *rowResult.sample;
          char numbers[512];
          std::snprintf(numbers, sizeof numbers,
            " camera_row_tick=%d camera_row_entity=%d camera_row_class=%d"
            " camera_row_generation=%u camera_row_flags=%u"
            " camera_row_origin=%.4f,%.4f,%.4f camera_row_view_offset_z=%.6f"
            " camera_row_eye_z=%.6f camera_row_angles=%.4f,%.4f,%.4f"
            " camera_row_life=%d camera_row_obs=%d",
            static_cast<int>(row.tick), static_cast<int>(row.entityIndex),
            static_cast<int>(row.classId), static_cast<unsigned>(row.generation),
            static_cast<unsigned>(row.flags), row.origin[0], row.origin[1], row.origin[2],
            static_cast<double>(row.viewOffsetZ),
            static_cast<double>(row.origin[2] + row.viewOffsetZ),
            row.angles[0], row.angles[1], row.angles[2],
            static_cast<int>(row.lifeState), static_cast<int>(row.observerMode));
          std::wcout << numbers;
        }
      }
      {
        std::wstring first5, last5;
        const std::size_t sampleCount = summary.viewSamples.size();
        const std::size_t tailStart = sampleCount > 5u ? sampleCount - 5u : 0u;
        for (std::size_t viewHeadIndex = 0; viewHeadIndex < sampleCount && viewHeadIndex < 5u; ++viewHeadIndex) {
          if (viewHeadIndex != 0) first5 += L",";
          first5 += std::to_wstring(summary.viewSamples[viewHeadIndex].tick);
        }
        for (std::size_t viewTailIndex = tailStart; viewTailIndex < sampleCount; ++viewTailIndex) {
          if (viewTailIndex != tailStart) last5 += L",";
          last5 += std::to_wstring(summary.viewSamples[viewTailIndex].tick);
        }
        std::wcout << L" view_first5=" << first5 << L" view_last5=" << last5;
      }
      {
        std::wstring firstTicks, lastTicks;
        const std::size_t tickCount = summary.packetServerTicks.size();
        const std::size_t tickTail = tickCount > 5u ? tickCount - 5u : 0u;
        for (std::size_t tickHeadIndex = 0; tickHeadIndex < tickCount && tickHeadIndex < 5u; ++tickHeadIndex) {
          if (tickHeadIndex != 0) firstTicks += L",";
          firstTicks += std::to_wstring(summary.packetServerTicks[tickHeadIndex]);
        }
        for (std::size_t tickTailIndex = tickTail; tickTailIndex < tickCount; ++tickTailIndex) {
          if (tickTailIndex != tickTail) lastTicks += L",";
          lastTicks += std::to_wstring(summary.packetServerTicks[tickTailIndex]);
        }
        std::wcout << L" packet_server_first5=" << firstTicks << L" packet_server_last5=" << lastTicks;
      }
      for (const std::int32_t idx : serverTickAts) {
        std::int32_t value = -1;
        if (idx >= 0 && static_cast<std::size_t>(idx) < summary.packetServerTicks.size()) {
          value = summary.packetServerTicks[static_cast<std::size_t>(idx)];
        }
        std::int32_t own = 0;
        if (idx >= 0 && static_cast<std::size_t>(idx) < summary.packetServerTickOwn.size()) {
          own = summary.packetServerTickOwn[static_cast<std::size_t>(idx)];
        }
        std::wcout << L" server_tick_at_" << idx << L"=" << value
                   << L" server_tick_own_at_" << idx << L"=" << own;
      }
      if (cameraTick >= 0) {
        tf2::native::DemoViewSample camera;
        const bool found = tf2::native::findObserverViewAtOrBeforeTick(summary, cameraTick, camera);
        std::wcout << L" camera_tick=" << cameraTick << L" camera_found=" << (found ? 1 : 0)
                   << L" camera_sample_tick=" << camera.tick
                   << L" camera_angles_valid=" << (camera.hasAngles ? 1 : 0)
                   << L" camera_origin_valid=" << (camera.hasOrigin ? 1 : 0)
                   << L" camera_origin=" << camera.origin[0] << L"," << camera.origin[1] << L"," << camera.origin[2]
                   << L" camera_pitch=" << camera.angles[0] << L" camera_yaw=" << camera.angles[1];
      }
      {
        // How far a checkpoint can sit behind a requested tick. The gate reads
        // this so it can assert the product's staleness equals the history's own
        // density instead of demanding a zero a checkpoint store cannot give.
        std::int32_t historyGapMax = 0;
        for (std::size_t checkpointIndex = 1; checkpointIndex < summary.entityHistoryCheckpoints.size(); ++checkpointIndex) {
          const std::int32_t gap = summary.entityHistoryCheckpoints[checkpointIndex].tick
            - summary.entityHistoryCheckpoints[checkpointIndex - 1].tick;
          if (gap > historyGapMax) historyGapMax = gap;
        }
        // The snapshot query resolves against the THINNED ARCHIVE once the live
        // window has flushed, so the archive's own spacing is the bound a
        // staleness reading has to be compared with; the live vector holds only
        // the two checkpoints the window still carries.
        std::int32_t archiveGapMax = 0;
        for (std::size_t archiveIndex = 1; archiveIndex < summary.entityHistoryArchive.size(); ++archiveIndex) {
          const std::int32_t gap = summary.entityHistoryArchive[archiveIndex].tick
            - summary.entityHistoryArchive[archiveIndex - 1].tick;
          if (gap > archiveGapMax) archiveGapMax = gap;
        }
        std::wcout << L" entity_history_checkpoints=" << summary.entityHistoryCheckpoints.size()
                   << L" entity_history_gap_max=" << historyGapMax
                   << L" entity_history_archive=" << summary.entityHistoryArchive.size()
                   << L" entity_history_archive_gap_max=" << archiveGapMax;
      }
      if (snapshotTick >= 0) {
        std::vector<tf2::native::EntityState> states;
        std::int32_t resolvedTick = snapshotTick;
        const auto status = tf2::native::queryEntitySnapshotAtOrBeforeTick(summary, snapshotTick, states, &resolvedTick);
        const auto statusName = [](tf2::native::EntitySnapshotQueryStatus value) {
          switch (value) {
            case tf2::native::EntitySnapshotQueryStatus::Available: return L"available";
            case tf2::native::EntitySnapshotQueryStatus::Checkpoint: return L"checkpoint";
            case tf2::native::EntitySnapshotQueryStatus::NoHistory: return L"no-history";
            case tf2::native::EntitySnapshotQueryStatus::TickBeforeHistory: return L"before-history";
            case tf2::native::EntitySnapshotQueryStatus::Gap: return L"gap";
            case tf2::native::EntitySnapshotQueryStatus::DeltaBaseMissing: return L"delta-base-missing";
          }
          return L"unknown";
        };
        // N12-C/Q5 cross-end spelling of "no snapshot": the query leaves
        // resolvedTick untouched on Gap / NoHistory / TickBeforeHistory, so the
        // old seed (snapshotTick) printed stale=0 for a tick that resolved to
        // NOTHING. The product publishes g_sceneResolvedServerTick = -1 on exactly
        // these statuses, and demo-clock-check.sh A3 compares the two numbers, so
        // both ends spell it -1: -1 means UNRESOLVED, it does not mean zero
        // staleness. snapshot_resolved_tick is left as it was (raw), because other
        // readers of this line bind to it.
        const bool snapshotResolved = status == tf2::native::EntitySnapshotQueryStatus::Available
            || status == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
        const long long snapshotStale = snapshotResolved
            ? static_cast<long long>(snapshotTick) - resolvedTick : -1LL;
        std::wcout << L" snapshot_tick=" << snapshotTick
                   << L" snapshot_status=" << statusName(status)
                   << L" snapshot_states=" << states.size()
                   << L" snapshot_resolved_tick=" << resolvedTick
                   << L" snapshot_stale=" << snapshotStale;
      }
      if (userInfo || userInfoDumpLimit >= 0 || !userInfoAtTicks.empty()) {
        std::size_t named = 0;
        std::size_t duplicateUserIds = 0;
        std::set<std::uint32_t> userIds;
        for (const auto& entry : summary.userInfos) {
          if (!entry.name.empty()) ++named;
          // userId 0 means "slot has no player yet" and is not a duplicate.
          // Anything else appears on exactly one slot, so a second sighting is a
          // misread slot index or a misread struct -- which is why this is a
          // counter the gate can demand at zero rather than a comment.
          if (entry.userId != 0u && !userIds.insert(entry.userId).second) ++duplicateUserIds;
        }
        std::wcout << L" userinfo_table_id=" << summary.userInfoTableId
                   << L" userinfo_create=" << summary.userInfoCreateCount
                   << L" userinfo_updates=" << summary.userInfoUpdateCount
                   << L" userinfo_entries=" << summary.userInfoEntryCount
                   << L" userinfo_slots=" << summary.userInfos.size()
                   << L" userinfo_samples=" << summary.userInfoSamples.size()
                   << L" userinfo_named=" << named
                   << L" userinfo_failures=" << summary.userInfoDecodeFailures
                   << L" userinfo_unparsed=" << summary.userInfoUnparsedCount
                   << L" userinfo_missing_userdata=" << summary.userInfoMissingUserDataCount
                   << L" userinfo_empty_names=" << summary.userInfoEmptyNameCount
                   << L" userinfo_text_slot_mismatches=" << summary.userInfoTextSlotMismatchCount
                   << L" userinfo_duplicate_userids=" << duplicateUserIds
                   << L" userinfo_table_resets=" << summary.userInfoTableResetCount
                   << L" userinfo_fixed=" << (summary.userInfoFixedUserData ? 1 : 0)
                   << L" userinfo_fixed_bits=" << summary.userInfoFixedUserDataBits
                   << L" userinfo_max_entries=" << summary.userInfoMaxEntries
                   << L" userinfo_max_userdata_bits=" << summary.userInfoMaxUserDataBits
                   << L" userinfo_layout_mask=" << summary.userInfoLayoutMask;
        if (userInfo) {
          for (const auto& entry : summary.userInfos) {
            userInfoDumpText += std::to_string(entry.entryIndex);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.entityIndex);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.userId);
            userInfoDumpText += '\t';
            userInfoDumpText += entry.name;
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.firstTick);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.lastTick);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.updateCount);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.layoutId);
            userInfoDumpText += '\t';
            userInfoDumpText += entry.tableText;
            userInfoDumpText += '\t';
            userInfoDumpText += entry.guid;
            userInfoDumpText += '\n';
          }
        }
        if (userInfoDumpLimit > 0) {
          char hex[4];
          int dumped = 0;
          for (const auto& entry : summary.userInfos) {
            if (dumped >= userInfoDumpLimit) break;
            ++dumped;
            userInfoDumpText += "userinfo_raw\t";
            userInfoDumpText += std::to_string(entry.entryIndex);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.userDataBytes * 8u);
            userInfoDumpText += '\t';
            for (const std::uint8_t byte : entry.userData) {
              std::snprintf(hex, sizeof(hex), "%02x", static_cast<unsigned>(byte));
              userInfoDumpText += hex;
            }
            userInfoDumpText += '\n';
          }
        }
        for (const std::int32_t tick : userInfoAtTicks) {
          const auto resolved = tf2::native::userInfosAtTick(summary, tick);
          for (const auto& entry : resolved) {
            userInfoDumpText += "userinfo_at\t";
            userInfoDumpText += std::to_string(tick);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.entryIndex);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.entityIndex);
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.userId);
            userInfoDumpText += '\t';
            userInfoDumpText += entry.name;
            userInfoDumpText += '\t';
            userInfoDumpText += std::to_string(entry.layoutId);
            userInfoDumpText += '\n';
          }
        }
      }
      if (propsEntity >= 0) {
        std::vector<tf2::native::EntityState> snapshot;
        if (snapshotTick >= 0) {
          std::int32_t resolvedTick = snapshotTick;
          const auto status = tf2::native::queryEntitySnapshotAtOrBeforeTick(
            summary, snapshotTick, snapshot, &resolvedTick);
          propsDumpText += "props-at\trequested\t" + std::to_string(snapshotTick)
            + "\tstatus\t" + std::to_string(static_cast<int>(status))
            + "\tresolved\t" + std::to_string(snapshot.empty() ? -1 : resolvedTick) + "\n";
        }
        const auto& table = snapshotTick >= 0 ? snapshot : summary.entityStates;
        if (static_cast<std::size_t>(propsEntity) < table.size()) {
          const tf2::native::EntityState& state = table[static_cast<std::size_t>(propsEntity)];
          std::set<std::string> names;
          for (const auto& entry : state.properties) names.insert(entry.first);
          propsDumpText += "props\tentity\t" + std::to_string(propsEntity)
            + "\tclass\t" + std::to_string(state.classId)
            + "\tcount\t" + std::to_string(names.size()) + "\n";
          for (const std::string& name : names) {
            const auto found = state.properties.find(name);
            if (found == state.properties.end()) continue;
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer),
              "prop\t%s\ttype\t%d\tx\t%.6f\ty\t%.6f\tz\t%.6f\tint\t%lld\tlastWriteTick\t%d",
              name.c_str(), static_cast<int>(found->second.type),
              static_cast<double>(found->second.x), static_cast<double>(found->second.y),
              static_cast<double>(found->second.z),
              static_cast<long long>(found->second.intValue), found->second.lastWriteTick);
            propsDumpText += buffer;
            propsDumpText += "\n";
          }
        } else {
          propsDumpText += "props\tentity\t" + std::to_string(propsEntity)
            + "\tclass\t-1\tcount\t0\tout_of_range\t1\n";
        }
      }
      if (!hudCensusTicks.empty()) {
        // H0: which classes carry the broadcast HUD's inputs. Matched by schema
        // name (the class id differs between builds), and by substring for the two
        // families whose exact name is the question (control points, payload).
        const auto hudClassWanted = [](const std::string& name) {
          static const char* const kExact[] = {"CTFPlayerResource", "CTFObjectiveResource",
            "CTeamTrainWatcher", "CTFTeam", "CTeamRoundTimer", "CTFGameRulesProxy",
            "CTeamplayRoundBasedRulesProxy", "CTeamControlPointMaster", "CTeamControlPoint",
            "CFuncTrackTrain", "CTFTeamSpawn"};
          for (const char* exact : kExact) if (name == exact) return true;
          return name.find("ControlPoint") != std::string::npos || name.find("Train") != std::string::npos
            || name.find("Objective") != std::string::npos || name.find("Payload") != std::string::npos;
        };
        const auto hudClassName = [&summary](std::int32_t classId) -> std::string {
          if (classId < 0) return std::string();
          const auto index = static_cast<std::size_t>(classId);
          if (index < summary.serverClassNames.size() && !summary.serverClassNames[index].empty()) {
            return summary.serverClassNames[index];
          }
          for (const auto& schema : summary.serverClassSchemas) {
            if (schema.id == index) return schema.name;
          }
          return std::string();
        };
        for (const std::int32_t censusTick : hudCensusTicks) {
          std::vector<tf2::native::EntityState> hudStates;
          std::int32_t hudResolved = censusTick;
          const auto hudStatus = tf2::native::queryEntitySnapshotAtOrBeforeTick(
            summary, censusTick, hudStates, &hudResolved);
          const bool hudOk = hudStatus == tf2::native::EntitySnapshotQueryStatus::Available
            || hudStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
          std::size_t hudEntities = 0;
          std::string hudBody;
          if (hudOk) {
            for (std::size_t hudIndex = 0; hudIndex < hudStates.size(); ++hudIndex) {
              const tf2::native::EntityState& state = hudStates[hudIndex];
              if (state.classId < 0 || state.properties.empty()) continue;
              const std::string className = hudClassName(state.classId);
              if (className.empty() || !hudClassWanted(className)) continue;
              ++hudEntities;
              std::set<std::string> names;
              for (const auto& entry : state.properties) names.insert(entry.first);
              hudBody += "hud-entity\ttick\t" + std::to_string(censusTick) + "\tindex\t" + std::to_string(hudIndex)
                + "\tclass\t" + className + "\tprops\t" + std::to_string(names.size()) + "\n";
              std::size_t printed = 0;
              for (const std::string& name : names) {
                if (++printed > 600u) {
                  hudBody += "hud-prop\ttick\t" + std::to_string(censusTick) + "\tindex\t"
                    + std::to_string(hudIndex) + "\ttruncated\t" + std::to_string(names.size() - 600u) + "\n";
                  break;
                }
                const auto found = state.properties.find(name);
                if (found == state.properties.end()) continue;
                std::string text = found->second.stringValue();
                for (char& character : text) {
                  if (character == '\t' || character == '\n' || character == '\r') character = ' ';
                }
                if (text.size() > 64u) text.resize(64u);
                char buffer[512];
                std::snprintf(buffer, sizeof(buffer),
                  "hud-prop\ttick\t%d\tindex\t%zu\t%s\ttype\t%d\tint\t%lld\tx\t%.4f\ty\t%.4f\tz\t%.4f\tstr\t%s\tlastWriteTick\t%d\n",
                  static_cast<int>(censusTick), hudIndex, name.c_str(), static_cast<int>(found->second.type),
                  static_cast<long long>(found->second.intValue), static_cast<double>(found->second.x),
                  static_cast<double>(found->second.y), static_cast<double>(found->second.z),
                  text.c_str(), found->second.lastWriteTick);
                hudBody += buffer;
              }
            }
          }
          propsDumpText += "hud-census\ttick\t" + std::to_string(censusTick)
            + "\tstatus\t" + (hudOk ? "resolved" : "unresolved")
            + "\tresolvedTick\t" + std::to_string(hudOk ? hudResolved : -1)
            + "\tentities\t" + std::to_string(hudEntities) + "\n";
          propsDumpText += hudBody;
        }
      }
      if (!parentRowTicks.empty()) {
        // DB-1: one row per live entity per requested tick. The world position is
        // resolveEntityWorldMatrix's answer -- the same function the world pass
        // draws with (native/src/main.cpp:14822) -- so a disagreement with the
        // reference is a disagreement about the renderer, not about this probe.
        // An entity the resolver refuses keeps its row with ok=0 and the reason:
        // dropping it would let "refused" pass for "absent".
        const auto parentField = [](std::int64_t value, bool readable) {
          return readable ? std::to_string(value) : std::string("-");
        };
        for (const std::int32_t parentTick : parentRowTicks) {
          std::vector<tf2::native::EntityState> parentStates;
          std::int32_t parentResolvedTick = parentTick;
          const auto parentStatus = tf2::native::queryEntitySnapshotAtOrBeforeTick(
            summary, parentTick, parentStates, &parentResolvedTick);
          const bool parentAvailable =
              parentStatus == tf2::native::EntitySnapshotQueryStatus::Available
              || parentStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
          std::size_t parentRows = 0, parentOk = 0, parentRefused = 0;
          std::size_t parentWithParent = 0, parentWithAttachment = 0;
          if (parentAvailable) {
            for (std::size_t entityIndex = 0; entityIndex < parentStates.size(); ++entityIndex) {
              const tf2::native::EntityState& state = parentStates[entityIndex];
              if (state.classId < 0) continue;
              const std::string* className = serverClassName(summary, state.classId);
              std::int64_t moveParent = 0;
              bool hasMoveParent = rankedInt(state, "m_hMoveParent", moveParent);
              if (!hasMoveParent) hasMoveParent = rankedInt(state, "moveparent", moveParent);
              std::uint32_t parentIndex = 0;
              const bool parentIndexed = hasMoveParent && wearableHandleIndex(moveParent, parentIndex);
              if (parentIndexed) ++parentWithParent;
              std::int64_t attachment = 0;
              const bool hasAttachment = rankedInt(state, "m_iParentAttachment", attachment);
              if (hasAttachment && attachment != 0) ++parentWithAttachment;
              float origin[3] = {0.0f, 0.0f, 0.0f};
              bool originComplete = false;
              const bool hasOrigin = rankedVector(state, "m_vecOrigin", origin, &originComplete);
              float angles[3] = {0.0f, 0.0f, 0.0f};
              bool anglesComplete = false;
              const bool hasAngles = rankedVector(state, "m_angRotation", angles, &anglesComplete);
              char originText[64] = "-";
              if (hasOrigin && originComplete) {
                std::snprintf(originText, sizeof(originText), "%.4f,%.4f,%.4f",
                  static_cast<double>(origin[0]), static_cast<double>(origin[1]),
                  static_cast<double>(origin[2]));
              }
              char anglesText[64] = "-";
              if (hasAngles && anglesComplete) {
                std::snprintf(anglesText, sizeof(anglesText), "%.4f,%.4f,%.4f",
                  static_cast<double>(angles[0]), static_cast<double>(angles[1]),
                  static_cast<double>(angles[2]));
              }
              std::array<float, 12> matrix;
              std::string refusalText;
              const bool resolved =
                  tf2::native::resolveEntityWorldMatrix(parentStates, entityIndex, matrix, refusalText);
              char worldText[96] = "-";
              if (resolved) {
                std::snprintf(worldText, sizeof(worldText), "%.4f,%.4f,%.4f",
                  static_cast<double>(matrix[3]), static_cast<double>(matrix[7]),
                  static_cast<double>(matrix[11]));
                ++parentOk;
              } else {
                ++parentRefused;
                if (refusalText.empty()) refusalText = "unnamed";
              }
              ++parentRows;
              parentDumpText += "parent_row\t";
              parentDumpText += std::to_string(parentTick);
              parentDumpText += '\t';
              parentDumpText += std::to_string(parentResolvedTick);
              parentDumpText += '\t';
              parentDumpText += std::to_string(entityIndex);
              parentDumpText += '\t';
              parentDumpText += className != nullptr ? *className : std::string("<unknown>");
              parentDumpText += '\t';
              parentDumpText += originText;
              parentDumpText += '\t';
              parentDumpText += anglesText;
              parentDumpText += '\t';
              parentDumpText += parentField(moveParent, hasMoveParent);
              parentDumpText += '\t';
              parentDumpText += parentIndexed ? std::to_string(parentIndex) : std::string("-");
              parentDumpText += '\t';
              parentDumpText += parentField(attachment, hasAttachment);
              parentDumpText += '\t';
              parentDumpText += resolved ? "1" : "0";
              parentDumpText += '\t';
              parentDumpText += worldText;
              parentDumpText += '\t';
              parentDumpText += resolved ? "-" : refusalText;
              parentDumpText += '\n';
            }
          }
          parentDumpText += "parent_rows\ttick\t" + std::to_string(parentTick)
            + "\tresolved\t" + std::to_string(parentAvailable ? parentResolvedTick : -1)
            + "\tavailable\t" + (parentAvailable ? "1" : "0")
            + "\trows\t" + std::to_string(parentRows)
            + "\tok\t" + std::to_string(parentOk)
            + "\trefused\t" + std::to_string(parentRefused)
            + "\tparented\t" + std::to_string(parentWithParent)
            + "\tattachment\t" + std::to_string(parentWithAttachment) + "\n";
        }
      }

      if (wearableTick >= 0) {
        // task-39 gate. The three questions the gate asks are all about the SAME
        // tick, so they are answered from a single snapshot: reading once per
        // question would let the answers disagree with each other, and a gate
        // that contradicts itself proves nothing.
        std::vector<tf2::native::EntityState> wearableStates;
        std::int32_t wearableResolvedTick = wearableTick;
        const auto wearableStatus = tf2::native::queryEntitySnapshotAtOrBeforeTick(
          summary, wearableTick, wearableStates, &wearableResolvedTick);
        const bool wearableResolved =
            wearableStatus == tf2::native::EntitySnapshotQueryStatus::Available
            || wearableStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
        const long long wearableStale = wearableResolved
            ? static_cast<long long>(wearableTick) - wearableResolvedTick : -1LL;

        // Histogram over every classId the tick actually carries. Class name comes
        // from serverClassSchemas matched on .id; classId is a data-dependent-width
        // index and serverClassNames only lines up positionally by luck.
        std::map<std::string, std::size_t> histogram;
        std::size_t liveEntities = 0;
        for (const tf2::native::EntityState& state : wearableStates) {
          if (state.classId < 0) continue;
          ++liveEntities;
          const std::string* name = serverClassName(summary, state.classId);
          histogram[name != nullptr ? *name : std::string("<unknown>")] += 1;
        }

        std::size_t wearableEntities = 0;
        std::size_t wearableModelIndex = 0;
        std::size_t wearableModelPath = 0;
        std::size_t wearableItemDef = 0;
        std::size_t wearableOwner = 0;
        std::size_t wearableOwnerLive = 0;
        std::size_t wearableOwnerPlayer = 0;
        std::size_t wearableParent = 0;
        std::size_t wearableAttachment = 0;
        std::size_t wearableOrigin = 0;
        std::size_t wearableAngles = 0;
        // A readable field prints its value; an absent one prints '-'. The same
        // rule the temps dump uses, and for the same reason: a wearable with no
        // owner handle and a wearable whose owner handle is 0 must not look alike
        // to the gate.
        const auto fieldOf = [](std::int64_t value, bool readable) {
          return readable ? std::to_string(value) : std::string("-");
        };
        for (std::size_t entityIndex = 0; entityIndex < wearableStates.size(); ++entityIndex) {
          const tf2::native::EntityState& state = wearableStates[entityIndex];
          if (state.classId < 0) continue;
          const std::string* className = serverClassName(summary, state.classId);
          if (className == nullptr || !containsNoCase(*className, "Wearable")) continue;
          ++wearableEntities;
          // The slot's reuse counter, read the way demo_header_camera.cpp and
          // demo_header_track.cpp read it. It is the only identity available: the
          // wire carries a 10-bit serial on Enter but EntityState does not keep it.
          const std::uint32_t generation =
              entityIndex < summary.projectileTrackSlotGeneration.size()
              ? summary.projectileTrackSlotGeneration[entityIndex] : 0u;

          std::int64_t modelIndex = 0;
          const bool hasModelIndex = rankedInt(state, "m_nModelIndex", modelIndex);
          const std::string* modelPath = hasModelIndex ? precachePath(summary, modelIndex) : nullptr;
          if (hasModelIndex) ++wearableModelIndex;
          if (modelPath != nullptr) ++wearableModelPath;
          std::int64_t worldIndex = 0;
          const bool hasWorldIndex = rankedInt(state, "m_iWorldModelIndex", worldIndex);
          const std::string* worldPath = hasWorldIndex ? precachePath(summary, worldIndex) : nullptr;
          std::int64_t itemDef = 0;
          const bool hasItemDef = rankedInt(state, "m_iItemDefinitionIndex", itemDef);
          if (hasItemDef) ++wearableItemDef;

          std::int64_t ownerRaw = 0;
          const bool hasOwner = rankedInt(state, "m_hOwnerEntity", ownerRaw);
          std::uint32_t ownerIndex = 0;
          const bool ownerIndexed = hasOwner && wearableHandleIndex(ownerRaw, ownerIndex);
          const tf2::native::EntityState* ownerState = nullptr;
          if (ownerIndexed && ownerIndex < wearableStates.size()
              && wearableStates[ownerIndex].classId >= 0) {
            ownerState = &wearableStates[ownerIndex];
          }
          const std::string* ownerClass =
              ownerState != nullptr ? serverClassName(summary, ownerState->classId) : nullptr;
          const bool ownerIsPlayer = ownerClass != nullptr && containsNoCase(*ownerClass, "TFPlayer");
          if (hasOwner) ++wearableOwner;
          if (ownerState != nullptr) ++wearableOwnerLive;
          if (ownerIsPlayer) ++wearableOwnerPlayer;

          // The wire sends this slot as "moveparent", not "m_hMoveParent": the
          // entity_model parent walk reads BOTH names for exactly that reason
          // (native/src/entity_model.cpp:885). Reading only the m_h spelling would
          // have reported every wearable as parentless while the handle was sitting
          // in the state, which is the kind of false negative a gate cannot afford.
          std::int64_t moveParent = 0;
          bool hasMoveParent = rankedInt(state, "m_hMoveParent", moveParent);
          if (!hasMoveParent) hasMoveParent = rankedInt(state, "moveparent", moveParent);
          std::uint32_t parentIndex = 0;
          const bool parentIndexed = hasMoveParent && wearableHandleIndex(moveParent, parentIndex);
          if (parentIndexed) ++wearableParent;
          std::int64_t parentAttachment = 0;
          const bool hasAttachment = rankedInt(state, "m_iParentAttachment", parentAttachment);
          if (hasAttachment) ++wearableAttachment;

          // Vector only. A VectorXY reading has already lost z on the wire and
          // rankedVector reports that as incomplete rather than fabricating a zero,
          // so an origin the engine did not send is printed '-' like any other
          // absent field instead of as 0,0,0 -- which is a real place on the map.
          float origin[3] = {0.0f, 0.0f, 0.0f};
          bool originComplete = false;
          const bool hasOrigin = rankedVector(state, "m_vecOrigin", origin, &originComplete);
          if (hasOrigin && originComplete) ++wearableOrigin;
          float angles[3] = {0.0f, 0.0f, 0.0f};
          bool anglesComplete = false;
          const bool hasAngles = rankedVector(state, "m_angRotation", angles, &anglesComplete);
          if (hasAngles && anglesComplete) ++wearableAngles;
          char originText[64] = "-";
          if (hasOrigin && originComplete) {
            std::snprintf(originText, sizeof(originText), "%.4f,%.4f,%.4f",
              static_cast<double>(origin[0]), static_cast<double>(origin[1]),
              static_cast<double>(origin[2]));
          }
          char anglesText[64] = "-";
          if (hasAngles && anglesComplete) {
            std::snprintf(anglesText, sizeof(anglesText), "%.4f,%.4f,%.4f",
              static_cast<double>(angles[0]), static_cast<double>(angles[1]),
              static_cast<double>(angles[2]));
          }

          // Column order, so the doc and task-40 read the same thing this writes:
          // wearable tick entity generation class modelIndex modelPath worldModelIndex
          // worldModelPath itemDef origin angles ownerHandle ownerIndex ownerClass
          // ownerLive moveParent moveParentIndex parentAttachment
          std::string row;
          const auto addField = [&row](const std::string& value) {
            row += value;
            row += '\t';
          };
          addField("wearable");
          addField(std::to_string(wearableTick));
          addField(std::to_string(entityIndex));
          addField(std::to_string(generation));
          addField(*className);
          addField(fieldOf(modelIndex, hasModelIndex));
          addField(modelPath != nullptr ? *modelPath : std::string("-"));
          addField(fieldOf(worldIndex, hasWorldIndex));
          addField(worldPath != nullptr ? *worldPath : std::string("-"));
          addField(fieldOf(itemDef, hasItemDef));
          addField(originText);
          addField(anglesText);
          addField(fieldOf(ownerRaw, hasOwner));
          addField(ownerIndexed ? std::to_string(ownerIndex) : std::string("-"));
          addField(ownerClass != nullptr ? *ownerClass : std::string("-"));
          addField(ownerState != nullptr ? "1" : "0");
          addField(fieldOf(moveParent, hasMoveParent));
          addField(parentIndexed ? std::to_string(parentIndex) : std::string("-"));
          addField(fieldOf(parentAttachment, hasAttachment));
          if (!row.empty()) row.pop_back();
          wearableDumpText += row;
          wearableDumpText += '\n';
        }

        for (const auto& entry : histogram) {
          wearableDumpText += "wearable_class\t";
          wearableDumpText += std::to_string(wearableTick);
          wearableDumpText += '\t';
          wearableDumpText += entry.first;
          wearableDumpText += '\t';
          wearableDumpText += std::to_string(entry.second);
          wearableDumpText += '\n';
        }

        // An unresolvable tick is not evidence about the recording. Saying FAIL
        // here would read as "the demos carry no wearables" when it means "this
        // tick could not be answered", so the gate rows say NO-DATA and the doc has
        // to re-ask at a tick the history can serve.
        const bool wearablesPresent = wearableEntities > 0;
        const bool modelPathsRecoverable = wearableModelPath > 0;
        const bool ownersResolveToPlayers = wearableOwnerPlayer > 0;
        const auto gateText = [](bool pass) { return pass ? "PASS" : "FAIL"; };
        if (!wearableResolved) {
          wearableDumpText += "wearable_gate\tdata\tNO-DATA\t0\n";
        } else {
          wearableDumpText += "wearable_gate\tentities_present\t";
          wearableDumpText += gateText(wearablesPresent);
          wearableDumpText += '\t';
          wearableDumpText += std::to_string(wearableEntities);
          wearableDumpText += '\n';
          wearableDumpText += "wearable_gate\tmodel_path\t";
          wearableDumpText += gateText(modelPathsRecoverable);
          wearableDumpText += '\t';
          wearableDumpText += std::to_string(wearableModelPath);
          wearableDumpText += '/';
          wearableDumpText += std::to_string(wearableEntities);
          wearableDumpText += '\n';
          wearableDumpText += "wearable_gate\towner_player\t";
          wearableDumpText += gateText(ownersResolveToPlayers);
          wearableDumpText += '\t';
          wearableDumpText += std::to_string(wearableOwnerPlayer);
          wearableDumpText += '/';
          wearableDumpText += std::to_string(wearableEntities);
          wearableDumpText += '\n';
        }

        std::wcout << L" wearable_tick=" << wearableTick
                   << L" wearable_status=" << snapshotStatusText(wearableStatus)
                   << L" wearable_resolved_tick=" << wearableResolvedTick
                   << L" wearable_stale=" << wearableStale
                   << L" wearable_states=" << wearableStates.size()
                   << L" wearable_live=" << liveEntities
                   << L" wearable_classes=" << histogram.size()
                   << L" wearable_entities=" << wearableEntities
                   << L" wearable_model_index=" << wearableModelIndex
                   << L" wearable_model_path=" << wearableModelPath
                   << L" wearable_itemdef=" << wearableItemDef
                   << L" wearable_owner=" << wearableOwner
                   << L" wearable_owner_live=" << wearableOwnerLive
                   << L" wearable_owner_player=" << wearableOwnerPlayer
                   << L" wearable_parent=" << wearableParent
                   << L" wearable_attachment=" << wearableAttachment
                   << L" wearable_origin=" << wearableOrigin
                   << L" wearable_angles=" << wearableAngles;
      }
    }
    std::wcout << L'\n';
    // task-35: audit rows are pure ASCII and go through the narrow stream for
    // the same reason the event dumps do -- wcout would re-encode them.
    if (!tickAuditText.empty()) {
      std::wcout.flush();
      std::cout.write(tickAuditText.data(), static_cast<std::streamsize>(tickAuditText.size()));
      std::cout.flush();
    }
    if (!eventDump.empty() || !userInfoDumpText.empty() || !propsDumpText.empty()
        || !tempDumpText.empty() || !wearableDumpText.empty() || !cosmeticsTableText.empty()
        || !parentDumpText.empty()) {
      std::wcout.flush();
      std::cout.write(eventDump.data(), static_cast<std::streamsize>(eventDump.size()));
      std::cout.write(userInfoDumpText.data(), static_cast<std::streamsize>(userInfoDumpText.size()));
      std::cout.write(propsDumpText.data(), static_cast<std::streamsize>(propsDumpText.size()));
      std::cout.write(tempDumpText.data(), static_cast<std::streamsize>(tempDumpText.size()));
      std::cout.write(wearableDumpText.data(), static_cast<std::streamsize>(wearableDumpText.size()));
      std::cout.write(cosmeticsTableText.data(), static_cast<std::streamsize>(cosmeticsTableText.size()));
      std::cout.write(parentDumpText.data(), static_cast<std::streamsize>(parentDumpText.size()));
      std::cout.flush();
    }
  }
  return failureCode;
}
