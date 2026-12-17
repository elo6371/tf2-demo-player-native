// Synthetic wire fixtures for the demo message decoders.
//
// Why this exists: the nine local demos only exercise the message layouts that
// happen to appear in them, and they cannot isolate a single layout. This probe
// builds bit-exact message streams by hand and drives the real decoder through
// decodeDemoMessageStream(), so every assertion is about the shipped code path,
// not a re-implementation.
//
// Two kinds of assertion are used:
//
//   1. Exact bit consumption. A message is followed by a sentinel net_Tick with
//      a known tick value. If the decoder consumed one bit too few or too many,
//      the sentinel is misaligned and summary.lastNetworkTick stops matching.
//      That is the only observable that catches an off-by-N-bits layout error.
//
//   2. Entity state reconstruction. svc_PacketEntities streams are built for
//      the baseline / delta / Preserve / Leave / Delete cases and the resulting
//      summary is inspected, including a delta that references a base frame the
//      decoder must report as unavailable rather than fake.
//
// Layouts come from the local Rust reference (work/_refs_demostf/src/demo/,
// demostf's tf_demo_parser) with the primitive widths cross-checked against
// Valve's source-sdk-2013 (src/public/bitbuf.cpp, src/engine/netmessages.h).

#include "demo_header.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace {

using tf2::native::DemoMessageStreamResult;
using tf2::native::DemoNetworkSummary;
using tf2::native::EntityPropertyValue;
using tf2::native::SendPropSchema;
using tf2::native::SendPropType;
using tf2::native::SendTableSchema;
using tf2::native::ServerClassSchema;

int g_failures = 0;

void check(bool ok, const std::string& label) {
  std::cout << (ok ? "PASS " : "FAIL ") << label << '\n';
  if (!ok) ++g_failures;
}

// ---------------------------------------------------------------- bit writer

struct BitWriter {
  std::vector<std::uint8_t> bytes;
  std::size_t bit = 0;

  void write(std::uint32_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) {
      if (bit % 8u == 0) bytes.push_back(0);
      bytes.back() |= static_cast<std::uint8_t>(((value >> i) & 1u) << (bit % 8u));
      ++bit;
    }
  }

  void writeSigned(std::int32_t value, std::size_t width) {
    write(static_cast<std::uint32_t>(value), width);
  }

  void writeString(const std::string& value) {
    for (const char c : value) write(static_cast<std::uint8_t>(c), 8);
    write(0, 8);
  }

  // Mirrors MessageBits::readBitVar: a 2-bit width selector then the payload.
  void writeBitVar(std::uint32_t value) {
    if (value < 16u) { write(0, 2); write(value, 4); }
    else if (value < 256u) { write(1, 2); write(value, 8); }
    else if (value < 4096u) { write(2, 2); write(value, 12); }
    else { write(3, 2); write(value, 32); }
  }

  void append(const BitWriter& other) {
    for (std::size_t i = 0; i < other.bit; ++i) {
      write(static_cast<std::uint32_t>((other.bytes[i / 8u] >> (i % 8u)) & 1u), 1);
    }
  }

  // All-zero tail bits decode as net_NOP, so the stream stays valid and the
  // message loop's `remaining() > 6` guard cannot invent a message from padding.
  void padToByte() { while (bit % 8u != 0) write(0, 1); }
};

// ------------------------------------------------------------- summary setup

DemoNetworkSummary makeSummary(int networkProtocol = 24) {
  DemoNetworkSummary summary;
  summary.networkProtocol = networkProtocol;

  SendTableSchema table;
  table.name = "DT_TestEntity";
  SendPropSchema health;
  health.type = SendPropType::Int;
  health.name = "m_iHealth";
  health.ownerTable = "DT_TestEntity";
  health.bitCount = 8;
  health.flags = 1;  // signed
  SendPropSchema team;
  team.type = SendPropType::Int;
  team.name = "m_iTeamNum";
  team.ownerTable = "DT_TestEntity";
  team.bitCount = 8;
  team.flags = 1;
  table.flattenedProps = {health, team};
  table.props = table.flattenedProps;
  summary.sendTableSchemas.push_back(table);

  ServerClassSchema serverClass;
  serverClass.id = 0;
  serverClass.name = "CTestEntity";
  serverClass.dataTable = "DT_TestEntity";
  summary.serverClassSchemas.push_back(serverClass);
  summary.serverClassNames.push_back("CTestEntity");
  // One server class -> one class bit, matching Valve's Q_log2(count) + 1.
  summary.serverClassCount = 1;
  summary.dataTableServerClassCount = 1;
  return summary;
}

// --------------------------------------------------------------- message bits

constexpr std::uint32_t kSentinelTick = 4242u;

void writeSentinelTick(BitWriter& out) {
  out.write(3, 6);              // net_Tick
  out.write(kSentinelTick, 32);
  out.write(0, 16);             // frame time
  out.write(0, 16);             // standard deviation
}

struct RunOutcome {
  DemoMessageStreamResult result;
  bool ok = false;
};

RunOutcome run(DemoNetworkSummary& summary, BitWriter& stream) {
  stream.padToByte();
  RunOutcome outcome;
  outcome.ok = tf2::native::decodeDemoMessageStream(stream.bytes, stream.bit, 0, -1,
                                                    summary, outcome.result);
  return outcome;
}

// A stream whose last message is the sentinel: if every preceding layout was
// consumed exactly, the sentinel's tick is what the summary ends up holding.
bool sentinelReached(const DemoNetworkSummary& summary, const RunOutcome& outcome) {
  return outcome.ok && outcome.result.packetValid && !outcome.result.hitUnknownType &&
         summary.lastNetworkTick == static_cast<std::int32_t>(kSentinelTick);
}

// ------------------------------------------------------- svc_PacketEntities

void writePacketEntitiesHeader(BitWriter& out, std::uint32_t maxEntries, bool isDelta,
                               std::uint32_t deltaFrom, std::uint32_t updatedEntries,
                               std::uint32_t payloadBits, std::uint32_t baselineIndex = 0,
                               bool updateBaseline = false) {
  out.write(maxEntries, 11);
  out.write(isDelta ? 1u : 0u, 1);
  if (isDelta) out.write(deltaFrom, 32);
  out.write(baselineIndex & 1u, 1);  // baseline slot this packet's Enter deltas use
  out.write(updatedEntries, 11);
  out.write(payloadBits, 20);
  out.write(updateBaseline ? 1u : 0u, 1);
}

void writeUpdate(BitWriter& out, std::uint32_t diff, std::uint32_t type) {
  out.writeBitVar(diff);
  out.write(type, 2);
}

void writeProp(BitWriter& out, std::uint32_t diff, std::int32_t value) {
  out.write(1, 1);              // hasProp
  out.writeBitVar(diff);
  out.writeSigned(value, 8);
}

void writePropListEnd(BitWriter& out) { out.write(0, 1); }

// Emits one whole svc_PacketEntities message: body first so the header can
// carry its exact bit length, which readPacketEntities requires.
void writePacketEntities(BitWriter& out, std::uint32_t maxEntries, bool isDelta,
                         std::uint32_t deltaFrom, std::uint32_t updatedEntries,
                         const BitWriter& body, std::uint32_t baselineIndex = 0,
                         bool updateBaseline = false) {
  out.write(26, 6);             // svc_PacketEntities
  writePacketEntitiesHeader(out, maxEntries, isDelta, deltaFrom, updatedEntries,
                            static_cast<std::uint32_t>(body.bit), baselineIndex, updateBaseline);
  out.append(body);
}

// ------------------------------------------------------------------ fixtures

void fixtureMessageLayouts() {
  std::cout << "-- message layout fixtures\n";

  // net_File = 2: transfer_id(32) + null-terminated name + requested(1).
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(2, 6);
    out.write(0x12345678u, 32);
    out.writeString("models/test.mdl");
    out.write(1, 1);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "net_File: sentinel tick reached");
    check(summary.fileMessageCount == 1, "net_File: fileMessageCount == 1");
  }

  // svc_SetPause = 11: one bit. This is the message that used to truncate the
  // packet carrying the demo's next svc_PacketEntities.
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(11, 6);
    out.write(1, 1);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_SetPause: sentinel tick reached");
    check(summary.setPauseCount == 1, "svc_SetPause: setPauseCount == 1");
    check(summary.setPauseState, "svc_SetPause: paused state latched");
  }

  // svc_BSPDecal = 21. Three shapes: all axes absent, one axis present with
  // both integer and fractional parts, and the entity/model index variant.
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(21, 6);
    out.write(0, 1); out.write(0, 1); out.write(0, 1);   // no coordinates
    out.write(7, 9);                                     // texture index
    out.write(0, 1);                                     // no ent/model
    out.write(1, 1);                                     // low priority
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_BSPDecal: no-coordinate form");
    check(summary.bspDecalCount == 1, "svc_BSPDecal: bspDecalCount == 1");
  }
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(21, 6);
    out.write(1, 1); out.write(0, 1); out.write(1, 1);   // x and z present
    // bf_read::ReadBitCoord, both parts present: has_int, has_frac, sign,
    // 14-bit integer, 5-bit fraction.
    out.write(1, 1); out.write(1, 1); out.write(0, 1); out.write(100, 14); out.write(3, 5);
    // has_int only: the fraction field is absent, so no 5 bits follow.
    out.write(1, 1); out.write(0, 1); out.write(0, 1); out.write(1, 14);
    out.write(511, 9);
    out.write(1, 1);                                     // has ent/model
    out.write(2047, 11);
    out.write(8191, 13);
    out.write(0, 1);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_BSPDecal: bit-coord + ent/model form");
    check(summary.bspDecalCount == 1, "svc_BSPDecal: counted once");
  }
  {
    // Fraction-only coordinate: has_int absent, has_frac present, so sign(1)
    // and 5 fraction bits follow and the 14-bit integer field does not.
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(21, 6);
    out.write(0, 1); out.write(1, 1); out.write(0, 1);
    out.write(0, 1); out.write(1, 1); out.write(1, 1); out.write(17, 5);
    out.write(0, 9);
    out.write(0, 1);
    out.write(0, 1);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_BSPDecal: fraction-only coordinate form");
  }
  {
    // Mutation: claim the fraction field for a has_frac=0 coordinate. The extra
    // 5 bits must misalign the sentinel, which proves the fixture is sensitive
    // to the conditional-width rule rather than merely well-formed.
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(21, 6);
    out.write(1, 1); out.write(0, 1); out.write(0, 1);
    out.write(1, 1); out.write(0, 1); out.write(0, 1); out.write(1, 14); out.write(0, 5);
    out.write(0, 9);
    out.write(0, 1);
    out.write(0, 1);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(!sentinelReached(summary, outcome),
          "svc_BSPDecal: surplus fraction bits misalign the stream");
  }

  // svc_Menu = 29: kind(16) + byte length(16) + bytes.
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(29, 6);
    out.write(3, 16);
    out.write(5, 16);
    for (int i = 0; i < 5; ++i) out.write(static_cast<std::uint32_t>(0xa0 + i), 8);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_Menu: sentinel tick reached");
    check(summary.menuCount == 1, "svc_Menu: menuCount == 1");
  }

  // svc_CmdKeyValues = 32: byte length(32) + bytes.
  {
    DemoNetworkSummary summary = makeSummary();
    BitWriter out;
    out.write(32, 6);
    out.write(4, 32);
    for (int i = 0; i < 4; ++i) out.write(0x5au, 8);
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_CmdKeyValues: sentinel tick reached");
    check(summary.cmdKeyValuesCount == 1, "svc_CmdKeyValues: cmdKeyValuesCount == 1");
  }

  // svc_Prefetch = 28. The index width is 14 bits from protocol 23 onward and
  // 13 before it; reading the wrong width shifts every later message.
  {
    DemoNetworkSummary summary = makeSummary(24);
    BitWriter out;
    out.write(28, 6);
    out.write(9000, 14);          // needs all 14 bits
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_Prefetch: protocol 24 uses 14 bits");
  }
  {
    DemoNetworkSummary summary = makeSummary(22);
    BitWriter out;
    out.write(28, 6);
    out.write(9000 & 0x1fffu, 13);  // needs all 13 bits
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(sentinelReached(summary, outcome), "svc_Prefetch: protocol 22 uses 13 bits");
  }
  {
    // Same bytes read as protocol 23 must misalign the sentinel. This is the
    // mutation that proves the width fixture can actually fail.
    DemoNetworkSummary summary = makeSummary(23);
    BitWriter out;
    out.write(28, 6);
    out.write(9000, 13);          // deliberately one bit short
    writeSentinelTick(out);
    const RunOutcome outcome = run(summary, out);
    check(!sentinelReached(summary, outcome), "svc_Prefetch: 13-bit stream misaligns protocol 23");
  }
}

void fixtureEntityUpdates() {
  std::cout << "-- svc_PacketEntities fixtures\n";

  const std::int32_t baseTick = 100;
  const std::int32_t preserveTick = 110;
  const std::int32_t leaveTick = 120;
  const std::int32_t deleteTick = 130;
  const std::int32_t afterDeleteTick = 140;
  const std::int32_t orphanDeltaTick = 150;
  const std::string healthKey = "DT_TestEntity.m_iHealth";
  const std::string teamKey = "DT_TestEntity.m_iTeamNum";

  DemoNetworkSummary summary = makeSummary();

  // Baseline frame: a non-delta packet that Enters entity 0 and writes both
  // properties. Nothing here depends on prior state.
  {
    BitWriter body;
    writeUpdate(body, 0, 2);       // diff 0 -> entity 0, Enter
    body.write(0, 1);              // class id 0 (one class bit)
    body.write(1, 10);             // serial
    writeProp(body, 0, 100);       // m_iHealth = 100
    writeProp(body, 0, 200);       // m_iTeamNum = 200
    writePropListEnd(body);

    BitWriter out;
    writePacketEntities(out, 16, false, 0, 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(baseTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "baseline: sentinel tick reached");
    check(summary.packetEntityEnterCount == 1, "baseline: one Enter");
    check(summary.entityUnknownStateFailures == 0, "baseline: no entity failures");
    check(summary.packetEntitiesCount == 1, "baseline: one packet");
    check(summary.activeEntityCount == 1, "baseline: one active entity");
    check(summary.entityStates.size() > 0 && summary.entityStates[0].classId == 0,
          "baseline: entity 0 bound to class 0");
    check(summary.entityStates.size() > 0 &&
              summary.entityStates[0].properties[healthKey].intValue == 100,
          "baseline: m_iHealth == 100");
    check(summary.entityStates.size() > 0 &&
              summary.entityStates[0].properties[teamKey].intValue == 200,
          "baseline: m_iTeamNum == 200");
    check(summary.entityClassByIndex.size() > 0 && summary.entityClassByIndex[0] == 0,
          "baseline: entity -> class map populated");
  }

  // Delta frame that references the baseline by tick and Preserves entity 0,
  // changing only m_iHealth. The untouched property must survive: that is what
  // proves the base frame is applied rather than replaced.
  {
    BitWriter body;
    writeUpdate(body, 0, 0);       // Preserve entity 0
    writeProp(body, 0, 150);       // m_iHealth = 150
    writePropListEnd(body);
    body.write(0, 1);              // no removed entities

    BitWriter out;
    writePacketEntities(out, 16, true, static_cast<std::uint32_t>(baseTick), 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(preserveTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "delta preserve: sentinel tick reached");
    check(summary.packetEntityPreserveCount == 1, "delta preserve: one Preserve");
    check(summary.entityUnknownStateFailures == 0, "delta preserve: no entity failures");
    check(summary.packetEntityDeltaBaseUnavailableCount == 0,
          "delta preserve: base frame found in history");
    check(summary.entityStates[0].properties[healthKey].intValue == 150,
          "delta preserve: m_iHealth updated to 150");
    check(summary.entityStates[0].properties[teamKey].intValue == 200,
          "delta preserve: untouched m_iTeamNum kept at 200");

    // The history record for a Preserve must be a delta, and replaying it must
    // reproduce the same state. This is the check on EntityHistoryEvent.
    bool foundPreserveEvent = false;
    for (const auto& event : summary.entityHistoryEvents) {
      if (event.removed || event.fullState || event.entityIndex != 0) continue;
      if (event.tick != preserveTick) continue;
      foundPreserveEvent = true;
      check(event.changes.size() == 1, "history: preserve event carries one property delta");
      check(event.changes.size() == 1 && event.changes[0].propIndex == 0,
            "history: delta addresses flattened prop 0");
    }
    check(foundPreserveEvent, "history: preserve event recorded");

    std::vector<tf2::native::EntityState> states;
    const auto status = tf2::native::queryEntitySnapshotAtOrBeforeTick(summary, preserveTick, states);
    check(status == tf2::native::EntitySnapshotQueryStatus::Available,
          "replay: snapshot status Available");
    check(states.size() > 0 && states[0].properties[healthKey].intValue == 150,
          "replay: m_iHealth == 150");
    check(states.size() > 0 && states[0].properties[teamKey].intValue == 200,
          "replay: untouched m_iTeamNum == 200 after delta replay");
  }

  // Leave: the entity leaves the PVS. Class and last state must be retained.
  {
    BitWriter body;
    writeUpdate(body, 0, 1);       // Leave entity 0
    body.write(0, 1);              // no removed entities

    BitWriter out;
    writePacketEntities(out, 16, true, static_cast<std::uint32_t>(preserveTick), 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(leaveTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "delta leave: sentinel tick reached");
    check(summary.packetEntityLeaveCount == 1, "delta leave: one Leave");
    check(summary.entityUnknownStateFailures == 0, "delta leave: no entity failures");
    check(summary.entityClassByIndex[0] == 0, "delta leave: class retained");
    check(summary.entityStates[0].properties[healthKey].intValue == 150,
          "delta leave: last state retained");
  }

  // Delete: the entity is destroyed and its slot must be cleared.
  {
    BitWriter body;
    writeUpdate(body, 0, 3);       // Delete entity 0, no payload
    body.write(0, 1);              // no removed entities

    BitWriter out;
    writePacketEntities(out, 16, true, static_cast<std::uint32_t>(leaveTick), 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(deleteTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "delta delete: sentinel tick reached");
    check(summary.packetEntityDeleteCount == 1, "delta delete: one Delete");
    check(summary.entityUnknownStateFailures == 0, "delta delete: no entity failures");
    check(summary.entityClassByIndex[0] == -1, "delta delete: class cleared");
    check(summary.activeEntityCount == 0, "delta delete: active entity count back to 0");
  }

  // A Preserve on a deleted entity has no base to stand on. The decoder must
  // count it as a failure; substituting the most recent frame would hide it.
  {
    BitWriter body;
    writeUpdate(body, 0, 0);       // Preserve entity 0
    writeProp(body, 0, 999);
    writePropListEnd(body);
    body.write(0, 1);

    BitWriter out;
    writePacketEntities(out, 16, true, static_cast<std::uint32_t>(deleteTick), 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(afterDeleteTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "preserve-after-delete: sentinel tick reached");
    check(summary.entityUnknownStateFailures == 1,
          "preserve-after-delete: counted as an entity failure");
    check(summary.packetEntityDecodeFailures == 1,
          "preserve-after-delete: counted as a decode failure");
    check(summary.firstEntityUnknownStateTick == afterDeleteTick,
          "preserve-after-delete: first failure records the tick");
    check(summary.entityClassByIndex[0] == -1,
          "preserve-after-delete: no fabricated class binding");
  }

  // A delta naming a base frame that is not in the history must be reported as
  // such. It must not be silently rebased onto a nearby frame.
  {
    DemoNetworkSummary orphan = makeSummary();
    BitWriter body;
    writeUpdate(body, 0, 0);       // Preserve entity 0
    writeProp(body, 0, 5);
    writePropListEnd(body);
    body.write(0, 1);

    BitWriter out;
    writePacketEntities(out, 16, true, 999999u, 1, body);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(orphanDeltaTick, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(orphan, stream);
    check(sentinelReached(orphan, outcome), "orphan delta: sentinel tick reached");
    check(orphan.packetEntityDeltaBaseUnavailableCount == 1,
          "orphan delta: missing base frame reported");
    check(orphan.firstPacketEntitiesUnavailableTick == orphanDeltaTick,
          "orphan delta: first missing base records the tick");
    check(orphan.packetEntityDeltaCount == 1, "orphan delta: counted as a delta packet");
  }
}

// ------------------------------------- D-29 per-entity dual-slot baselines
//
// The wire layout is the one this probe already exercises: a 1-bit baseline
// index and a 1-bit updateBaseline flag after the payload length ([S]
// common/netmessages.cpp:1657/:1687, engine/sv_ents_write.cpp:938/:1020-1029).
// What is new here is the client-side meaning: updateBaseline=1 copies the used
// slot into the other one and merges this packet's Enter entities into it
// ([S] engine/cl_ents_parse.cpp:645, :389; [DA] demo/parser/state.rs:288-317).
// The fallback under test is D-29's: when entityHistoryHasGap makes
// the tick history unusable, both the Enter decode and the snapshot query read
// that per-entity slot instead. A build that ignores updateBaseline stores no
// slot, so the Enter loses the properties the class baseline does not carry and
// the query still reports Gap.
void fixtureBaselineSlots() {
  std::cout << "-- D-29 per-entity dual-slot baselines\n";
  const std::string healthKey = "DT_TestEntity.m_iHealth";
  const std::string teamKey = "DT_TestEntity.m_iTeamNum";
  DemoNetworkSummary summary = makeSummary();

  const auto propertyValue = [](const tf2::native::EntityState& state,
                                const std::string& key, std::int64_t* out) {
    const auto it = state.properties.find(key);
    if (it == state.properties.end()) return false;
    *out = it->second.intValue;
    return true;
  };
  std::int64_t value = 0;

  // Tick 100: full packet, Enter entity 0, updateBaseline=1, header baseline 0.
  // Source copies slot 0 into slot 1, then writes entity 0's full state there.
  {
    BitWriter body;
    writeUpdate(body, 0, 2);       // entity 0, Enter
    body.write(0, 1);              // class id 0 (one class bit)
    body.write(1, 10);             // serial 1
    writeProp(body, 0, 100);       // m_iHealth = 100
    writeProp(body, 0, 200);       // m_iTeamNum = 200 (next flattened prop)
    writePropListEnd(body);

    BitWriter out;
    writePacketEntities(out, 16, false, 0, 1, body, 0, true);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(100, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "baseline slots: first Enter packet reached sentinel");
    check(summary.packetEntityDecodeFailures == 0,
          "baseline slots: first Enter packet decoded completely");
    check(summary.entityBaselineUpdatePackets == 1,
          "baseline slots: updateBaseline=1 was counted");
    check(summary.entityBaselineSlotCopies == 1,
          "baseline slots: one slot copy (mutation: ignoring updateBaseline gives 0)");
    check(summary.entityBaselineEnterWrites == 1,
          "baseline slots: the Enter entity was merged into the alternate slot");
    check(summary.entityBaselineSlotTick[1] == 100,
          "baseline slots: alternate slot is stamped with the packet tick");
    const auto& slotOne = summary.entityBaselineSlots[1];
    const bool slotPresent = slotOne.size() > 0 && slotOne[0] != nullptr;
    check(slotPresent, "baseline slots: alternate slot holds entity 0");
    check(slotPresent && slotOne[0]->classId == 0,
          "baseline slots: the slot keeps the entity class");
    check(slotPresent && propertyValue(*slotOne[0], healthKey, &value) && value == 100,
          "baseline slots: the slot holds the full post-Enter state");
    check(slotPresent && propertyValue(*slotOne[0], teamKey, &value) && value == 200,
          "baseline slots: the slot holds every property, not only the changed one");
  }

  // Tick 110: delta Preserve, updateBaseline=1 with header baseline 1. The
  // reverse slot receives a COPY of slot 1 (health stays 100); the preserve
  // update's health=150 belongs to the live entity only, because only Enter
  // entities are merged into the baseline ([S] engine/cl_ents_parse.cpp:380-399).
  {
    BitWriter body;
    writeUpdate(body, 0, 0);       // Preserve entity 0
    writeProp(body, 0, 150);       // m_iHealth = 150
    writePropListEnd(body);
    body.write(0, 1);              // no removed entities

    BitWriter out;
    writePacketEntities(out, 16, true, 100, 1, body, 1, true);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(110, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "baseline slots: preserve packet reached sentinel");
    check(summary.entityBaselineSlotCopies == 2, "baseline slots: second updateBaseline copied the used slot");
    check(summary.entityBaselineSlotTick[0] == 110, "baseline slots: reverse slot is stamped at tick 110");
    check(summary.entityBaselineEnterWrites == 1,
          "baseline slots: a Preserve entity is not merged into the baseline");
    const auto& slotZero = summary.entityBaselineSlots[0];
    const bool slotZeroPresent = slotZero.size() > 0 && slotZero[0] != nullptr;
    check(slotZeroPresent && propertyValue(*slotZero[0], healthKey, &value) && value == 100,
          "baseline slots: the copied slot keeps the previous baseline value, not the live delta");
    check(slotZeroPresent && propertyValue(*slotZero[0], teamKey, &value) && value == 200,
          "baseline slots: slot copy carries the untouched property too");
    check(summary.entityStates.size() > 0 &&
              propertyValue(summary.entityStates[0], healthKey, &value) && value == 150,
          "baseline slots: the live entity did take the preserve delta");
  }

  // Cache correctness without a gap. On a normal re-enter the server encodes the
  // An Enter delta inherits properties from the designated per-entity baseline
  // slot. Both the live state and the alternate slot must keep them.
  {
    DemoNetworkSummary reenter = makeSummary();
    {
      BitWriter body;
      writeUpdate(body, 0, 2);     // entity 0, Enter
      body.write(0, 1);            // class 0
      body.write(1, 10);           // serial 1
      writeProp(body, 0, 100);     // m_iHealth = 100
      writeProp(body, 0, 200);     // m_iTeamNum = 200
      writePropListEnd(body);
      BitWriter out;
      writePacketEntities(out, 16, false, 0, 1, body, 0, true);
      BitWriter stream;
      stream.write(3, 6);
      stream.write(200, 32);
      stream.write(0, 16);
      stream.write(0, 16);
      stream.append(out);
      writeSentinelTick(stream);
      const RunOutcome outcome = run(reenter, stream);
      check(sentinelReached(reenter, outcome), "baseline cache: re-enter baseline packet reached sentinel");
    }
    {
      BitWriter body;
      writeUpdate(body, 0, 2);     // entity 0, Enter (new lifetime)
      body.write(0, 1);            // class 0
      body.write(2, 10);           // serial 2
      writeProp(body, 0, 120);     // m_iHealth = 120
      writePropListEnd(body);
      BitWriter out;
      writePacketEntities(out, 16, true, 200, 1, body, 1, true);
      BitWriter stream;
      stream.write(3, 6);
      stream.write(210, 32);
      stream.write(0, 16);
      stream.write(0, 16);
      stream.append(out);
      writeSentinelTick(stream);
      const RunOutcome outcome = run(reenter, stream);
      check(sentinelReached(reenter, outcome), "baseline cache: no-gap re-enter packet reached sentinel");
      check(reenter.entityBaselineSlotCopies == 2,
            "baseline cache: the re-enter's updateBaseline wrote its slot (mutation: 0)");
      const bool livePresent = reenter.entityStates.size() > 0;
      check(livePresent, "baseline cache: entity 0 live state present");
      check(livePresent && propertyValue(reenter.entityStates[0], healthKey, &value) && value == 120,
            "baseline cache: the live decode took the packet health");
      check(livePresent && propertyValue(reenter.entityStates[0], teamKey, &value) && value == 200,
            "baseline cache: the live delta Enter retained m_iTeamNum from its slot");
      const auto& slotZero = reenter.entityBaselineSlots[0];
      const bool present = slotZero.size() > 0 && slotZero[0] != nullptr;
      check(present && propertyValue(*slotZero[0], healthKey, &value) && value == 120,
            "baseline cache: the slot took the packet health");
      check(present && propertyValue(*slotZero[0], teamKey, &value) && value == 200,
            "baseline cache: the slot kept m_iTeamNum from the protocol reference");
    }
  }

  // Tick 120: a packet that cannot decode (Preserve for an unknown entity)
  // makes the history unusable, which is the D-29 trigger. This is the same
  // failure class the orphan-delta fixture above records, not a hand-set flag.
  {
    BitWriter body;
    writeUpdate(body, 7, 0);       // entity 7 is not bound to any class

    BitWriter out;
    writePacketEntities(out, 16, false, 0, 1, body, 0, false);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(120, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "baseline slots: incomplete packet reached sentinel");
    check(summary.entityUnknownStateFailures == 1,
          "baseline slots: the unbound entity was counted as an unknown state");
    check(summary.entityHistoryHasGap, "baseline slots: the decode failure made history unusable");
    check(summary.entityHistoryGapEvents == 1, "baseline slots: the gap transition was counted");
  }

  // Tick 130: a delta Enter while history is unusable. The per-entity baseline
  // slot is the only reference that can carry m_iTeamNum; the class baseline
  // path has nothing for this class (fixture has no instancebaseline entry).
  {
    BitWriter body;
    writeUpdate(body, 0, 2);       // entity 0, Enter
    body.write(0, 1);              // class id 0
    body.write(2, 10);             // serial 2 (a new lifetime)
    writeProp(body, 0, 175);       // m_iHealth = 175
    writePropListEnd(body);

    BitWriter out;
    writePacketEntities(out, 16, true, 110, 1, body, 0, true);
    BitWriter stream;
    stream.write(3, 6);
    stream.write(130, 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);

    const RunOutcome outcome = run(summary, stream);
    check(sentinelReached(summary, outcome), "baseline slots: gap-window Enter reached sentinel");
    check(summary.entityBaselineEnterAvailable == 1,
          "baseline slots: the Enter found a matching slot (mutation: 0)");
    check(summary.entityBaselineEnterFallbacks == 1,
          "baseline slots: the gap-window Enter decoded from the slot (mutation: 0)");
    check(summary.entityBaselineEnterFallbackMisses == 0,
          "baseline slots: no fallback miss when the slot is present");
    const bool livePresent = summary.entityStates.size() > 0;
    check(livePresent, "baseline slots: entity 0 live state present");
    check(livePresent && propertyValue(summary.entityStates[0], healthKey, &value) && value == 175,
          "baseline slots: the packet's enter delta overwrote the slot value");
    check(livePresent && propertyValue(summary.entityStates[0], teamKey, &value) && value == 200,
          "baseline slots: the untouched property survived from the slot (mutation: missing)");
    check(summary.entityBaselineSlotTick[1] == 130, "baseline slots: the Enter refreshed the alternate slot");
    const auto& refreshed = summary.entityBaselineSlots[1];
    const bool refreshedPresent = refreshed.size() > 0 && refreshed[0] != nullptr;
    check(refreshedPresent && propertyValue(*refreshed[0], healthKey, &value) && value == 175,
          "baseline slots: refreshed slot holds the post-Enter health");
  }

  // While the gap is still set, the snapshot query must answer from the newest
  // baseline slot instead of returning Gap. The old unconditional return was the
  // defect D-29 was approved to fix.
  {
    std::vector<tf2::native::EntityState> states;
    std::int32_t resolved = -1;
    const auto status = tf2::native::queryEntitySnapshotAtOrBeforeTick(
        summary, 135, states, &resolved);
    check(status == tf2::native::EntitySnapshotQueryStatus::Checkpoint,
          "baseline slots: gap query falls back to a baseline checkpoint (mutation: Gap)");
    check(resolved == 130, "baseline slots: the fallback reports the slot's tick as resolvedTick");
    check(states.size() > 0 && propertyValue(states[0], healthKey, &value) && value == 175,
          "baseline slots: the fallback snapshot carries the slot state");
    check(states.size() > 0 && propertyValue(states[0], teamKey, &value) && value == 200,
          "baseline slots: the fallback snapshot carries the full state");

    // A tick before every written slot has nothing to fall back to: the honest
    // answer is still Gap, not an invented snapshot.
    const auto early = tf2::native::queryEntitySnapshotAtOrBeforeTick(
        summary, 90, states, &resolved);
    check(early == tf2::native::EntitySnapshotQueryStatus::Gap,
          "baseline slots: a tick before the first slot still reports Gap");
  }
}

// ------------------------------------------------- CA-09 array properties

// A data table shaped like a viewmodel's: one scalar next to an array whose
// element prop is SendPropFloat(..., 8, 0, 0.0f, 1.0f), which is exactly how
// game/shared/baseviewmodel_shared.cpp:576 declares m_flPoseParameter.
DemoNetworkSummary makeArraySummary() {
  DemoNetworkSummary summary;
  summary.networkProtocol = 24;

  SendTableSchema table;
  table.name = "DT_TestViewModel";
  SendPropSchema health;
  health.type = SendPropType::Int;
  health.name = "m_iHealth";
  health.ownerTable = "DT_TestViewModel";
  health.bitCount = 8;
  health.flags = 1;  // signed
  SendPropSchema pose;
  pose.type = SendPropType::Array;
  pose.name = "m_flPoseParameter";
  pose.ownerTable = "DT_TestViewModel";
  pose.elementCount = 8;
  pose.arrayElementType = SendPropType::Float;
  pose.arrayElementBitCount = 8;
  pose.arrayElementHasFloatRange = true;
  pose.arrayElementLowValue = 0.0f;
  pose.arrayElementHighValue = 1.0f;
  table.flattenedProps = {health, pose};
  table.props = table.flattenedProps;
  summary.sendTableSchemas.push_back(table);

  ServerClassSchema serverClass;
  serverClass.id = 0;
  serverClass.name = "CTestViewModel";
  serverClass.dataTable = "DT_TestViewModel";
  summary.serverClassSchemas.push_back(serverClass);
  summary.serverClassNames.push_back("CTestViewModel");
  summary.serverClassCount = 1;
  summary.dataTableServerClassCount = 1;
  return summary;
}

void fixtureArrayProperty() {
  std::cout << "-- CA-09 array property fixtures\n";

  DemoNetworkSummary summary = makeArraySummary();
  const std::string poseKey = "DT_TestViewModel.m_flPoseParameter";

  // Raw element bits chosen so a raw-integer reading cannot be mistaken for a
  // range-scaled one: 128 must come back as 128/255 = 0.5019608 rather than
  // 128, and 255 as 1.0.
  const std::int32_t raw[8] = {0, 32, 64, 96, 128, 160, 192, 255};

  BitWriter body;
  writeUpdate(body, 0, 2);       // diff 0 -> entity 0, Enter
  body.write(0, 1);              // class id 0 (one class bit)
  body.write(1, 10);             // serial
  writeProp(body, 0, 100);       // m_iHealth = 100
  body.write(1, 1);              // hasProp
  body.writeBitVar(0);           // diff 0 -> next prop: m_flPoseParameter
  body.write(8, 4);              // nElements, Q_log2(8) + 1 = 4 bits
  for (const std::int32_t value : raw) body.write(static_cast<std::uint32_t>(value), 8);
  writePropListEnd(body);

  BitWriter out;
  writePacketEntities(out, 16, false, 0, 1, body);
  BitWriter stream;
  stream.write(3, 6);            // net_Tick
  stream.write(100, 32);
  stream.write(0, 16);
  stream.write(0, 16);
  stream.append(out);
  writeSentinelTick(stream);

  const RunOutcome outcome = run(summary, stream);
  check(sentinelReached(summary, outcome), "array prop: sentinel tick reached");
  check(summary.entityUnknownStateFailures == 0, "array prop: no entity failures");
  if (summary.entityStates.empty()) {
    check(false, "array prop: entity 0 state present");
    return;
  }
  const auto it = summary.entityStates[0].properties.find(poseKey);
  check(it != summary.entityStates[0].properties.end(),
        "array prop: m_flPoseParameter reached the entity state");
  if (it == summary.entityStates[0].properties.end()) return;
  const EntityPropertyValue& pose = it->second;
  check(pose.type == SendPropType::Array, "array prop: value type is Array");
  check(pose.intValue == 8, "array prop: element count == 8");
  check(pose.arrayElements().size() == 8, "array prop: all 8 element values stored");
  for (std::size_t i = 0; i < pose.arrayElements().size() && i < 8u; ++i) {
    const float expected = static_cast<float>(raw[i]) / 255.0f;
    check(std::fabs(pose.arrayElements()[i].x - expected) <= 1e-6f,
          std::string("array prop: element ") + std::to_string(i) + " scaled into 0..1");
  }
}

// ------------------------------------------------- DB-1 Vector range propagation

// m_angRotation is SendPropQAngles: a Vector with low=0, high=360, 13 bits.
// The Vector/VectorXY branches build one Float schema per component, so unless
// they copy the prop's low/high/hasFloatRange onto it the component is decoded
// as the raw 0..8191 integer. 4096 must therefore come back as
// 4096*360/8191 = 180.021975 degrees, not 4096.
DemoNetworkSummary makeVectorSummary() {
  DemoNetworkSummary summary;
  summary.networkProtocol = 24;

  SendTableSchema table;
  table.name = "DT_TestCart";
  SendPropSchema angles;
  angles.type = SendPropType::Vector;
  angles.name = "m_angRotation";
  angles.ownerTable = "DT_TestCart";
  angles.bitCount = 13;
  angles.lowValue = 0.0f;
  angles.highValue = 360.0f;
  angles.hasFloatRange = true;
  // Negative control: same bit width and the same wire bits, but no range. The
  // decoder must hand back the raw integer here -- which is exactly what the
  // m_angRotation assertion below reports if the range stops travelling with
  // the component.
  SendPropSchema plain;
  plain.type = SendPropType::Vector;
  plain.name = "m_vecRawControl";
  plain.ownerTable = "DT_TestCart";
  plain.bitCount = 13;
  SendPropSchema anglesXY;
  anglesXY.type = SendPropType::VectorXY;
  anglesXY.name = "m_angRotationXY";
  anglesXY.ownerTable = "DT_TestCart";
  anglesXY.bitCount = 13;
  anglesXY.lowValue = 0.0f;
  anglesXY.highValue = 360.0f;
  anglesXY.hasFloatRange = true;
  table.flattenedProps = {angles, plain, anglesXY};
  table.props = table.flattenedProps;
  summary.sendTableSchemas.push_back(table);

  ServerClassSchema serverClass;
  serverClass.id = 0;
  serverClass.name = "CTestCart";
  serverClass.dataTable = "DT_TestCart";
  summary.serverClassSchemas.push_back(serverClass);
  summary.serverClassNames.push_back("CTestCart");
  summary.serverClassCount = 1;
  summary.dataTableServerClassCount = 1;
  return summary;
}

void fixtureVectorQAngles() {
  std::cout << "-- DB-1 Vector/VectorXY range fixtures\n";

  DemoNetworkSummary summary = makeVectorSummary();

  BitWriter body;
  writeUpdate(body, 0, 2);       // diff 0 -> entity 0, Enter
  body.write(0, 1);              // class id 0 (one class bit)
  body.write(1, 10);             // serial
  // m_angRotation (Vector, 13 bits/component): 4096 must scale to 180.021975.
  body.write(1, 1);              // hasProp
  body.writeBitVar(0);           // diff 0 -> flattened prop 0
  body.write(4096, 13);
  body.write(0, 13);
  body.write(0, 13);
  // m_vecRawControl (Vector, no range): the same 4096 stays 4096. This is the
  // negative control; a decoder that scaled without a range would fail here.
  body.write(1, 1);
  body.writeBitVar(0);           // diff 0 -> flattened prop 1
  body.write(4096, 13);
  body.write(0, 13);
  body.write(0, 13);
  // m_angRotationXY (VectorXY, 13 bits/component): 2048 -> 90.010988.
  body.write(1, 1);
  body.writeBitVar(0);           // diff 0 -> flattened prop 2
  body.write(2048, 13);
  body.write(0, 13);
  writePropListEnd(body);

  BitWriter out;
  writePacketEntities(out, 16, false, 0, 1, body);
  BitWriter stream;
  stream.write(3, 6);            // net_Tick
  stream.write(100, 32);
  stream.write(0, 16);
  stream.write(0, 16);
  stream.append(out);
  writeSentinelTick(stream);

  const RunOutcome outcome = run(summary, stream);
  check(sentinelReached(summary, outcome), "vector range: sentinel tick reached");
  check(summary.entityUnknownStateFailures == 0, "vector range: no entity failures");
  if (summary.entityStates.empty()) {
    check(false, "vector range: entity 0 state present");
    return;
  }
  const auto& properties = summary.entityStates[0].properties;
  const auto angles = properties.find("DT_TestCart.m_angRotation");
  check(angles != properties.end(), "vector range: m_angRotation reached the entity state");
  if (angles != properties.end()) {
    check(angles->second.type == SendPropType::Vector, "vector range: m_angRotation type is Vector");
    check(std::fabs(angles->second.x - 180.021975f) <= 1e-3f,
          "vector range: raw 4096 of 13 bits scales to 180.021975 degrees");
    check(std::fabs(angles->second.y) <= 1e-6f && std::fabs(angles->second.z) <= 1e-6f,
          "vector range: m_angRotation y/z stay 0");
  }
  const auto plain = properties.find("DT_TestCart.m_vecRawControl");
  check(plain != properties.end(), "vector range control: m_vecRawControl reached the entity state");
  if (plain != properties.end()) {
    check(std::fabs(plain->second.x - 4096.0f) <= 1e-3f,
          "vector range control: without a range the same bits stay the raw 4096");
  }
  const auto anglesXY = properties.find("DT_TestCart.m_angRotationXY");
  check(anglesXY != properties.end(), "vector range: m_angRotationXY reached the entity state");
  if (anglesXY != properties.end()) {
    check(anglesXY->second.type == SendPropType::VectorXY, "vector range: m_angRotationXY type is VectorXY");
    check(std::fabs(anglesXY->second.x - 90.010988f) <= 1e-3f,
          "vector range: VectorXY raw 2048 of 13 bits scales to 90.010988 degrees");
  }
}

// ------------------------------------- CA-09 array element, through the parser

// The fixture above builds its summary by hand, so it proves the element
// scaling but says nothing about where arrayElementLowValue, HighValue and
// HasFloatRange come from. They come from message parsing: the engine emits the
// element's own SendProp immediately before the array prop that uses it
// (SENDINFO_ARRAY, source-sdk-2013 public/dt_send.h:587) carrying
// SPROP_INSIDEARRAY (public/dt_common.h:59), and readDataTableBody folds that
// element prop into the array it precedes (demo_header_net.cpp:123-138).
//
// This fixture drives the real parser instead: a synthetic .dem whose
// svc_DataTable entry carries the body below, through parseDemoHeader ->
// indexDemoCommands -> scanKnownDemoMessages, which is the path the product
// runs (demo_header.cpp:279-288). Delete the fold and these assertions fail;
// a hand-built summary cannot notice.
//
// The body is what the engine sends for
// game/shared/baseviewmodel_shared.cpp:576,
// SendPropFloat(m_flPoseParameter, 8, 0, 0.0f, 1.0f), next to an Int prop.
// elementFlags exists so the negative control can clear SPROP_INSIDEARRAY and
// change nothing else about the body.
std::vector<std::uint8_t> dataTableArrayBody(std::uint32_t elementFlags) {
  BitWriter writer;
  writer.write(1, 1);
  writer.write(0, 1);
  writer.writeString("DT_TestViewModel");
  writer.write(3, 10);
  // m_iHealth: SendPropInt(..., 8, SPROP_UNSIGNED).
  writer.write(0, 5);
  writer.writeString("m_iHealth");
  writer.write(1, 16);
  writer.write(0u, 32);
  writer.write(0u, 32);
  writer.write(8, 7);
  // m_flPoseParameter element prop: SendPropFloat(8, 0, 0.0f, 1.0f).
  writer.write(1, 5);
  writer.writeString("m_flPoseParameter");
  writer.write(elementFlags, 16);
  writer.write(0x00000000u, 32);
  writer.write(0x3F800000u, 32);
  writer.write(8, 7);
  // m_flPoseParameter array: element count plus the shared element type.
  writer.write(5, 5);
  writer.writeString("m_flPoseParameter");
  writer.write(0, 16);
  writer.write(8, 10);
  writer.write(0, 1);
  writer.write(1, 16);
  writer.write(0, 16);
  writer.writeString("CTestViewModel");
  writer.writeString("DT_TestViewModel");
  writer.padToByte();
  return writer.bytes;
}

// A demo the indexer accepts: 1072-byte header, protocol-4 command framing, one
// packet that decodes (scanKnownDemoMessages requires packetsScanned > 0), the
// command-6 body under test, and a three-byte DEM_STOP.
std::vector<std::uint8_t> syntheticDataTableDemo(const std::vector<std::uint8_t>& dataTableBody) {
  std::vector<std::uint8_t> bytes(1072, 0);
  const char signature[8] = {'H', 'L', '2', 'D', 'E', 'M', 'O', 0};
  std::memcpy(bytes.data(), signature, sizeof(signature));
  const auto setI32 = [&bytes](std::size_t offset, std::int32_t value) {
    std::memcpy(bytes.data() + offset, &value, 4);
  };
  setI32(8, 4);    // demoProtocol 4: every command but DEM_STOP carries a player slot
  setI32(12, 24);  // networkProtocol > 23: svc_CreateStringTable lengths are varints
  std::memcpy(bytes.data() + 536, "cp_synthetic", 12);
  const auto appendI32 = [&bytes](std::int32_t value) {
    const std::uint8_t raw[4] = {static_cast<std::uint8_t>(value & 0xff),
                                 static_cast<std::uint8_t>((value >> 8) & 0xff),
                                 static_cast<std::uint8_t>((value >> 16) & 0xff),
                                 static_cast<std::uint8_t>((value >> 24) & 0xff)};
    bytes.insert(bytes.end(), raw, raw + 4);
  };
  // The player slot comes AFTER the tick (demo_header_core.cpp:120-140); writing
  // it first leaves the framing intact but the tick reads back multiplied.
  const auto beginCommand = [&bytes, &appendI32](std::uint8_t command, std::int32_t tick) {
    bytes.push_back(command);
    appendI32(tick);
    bytes.push_back(0);
  };
  beginCommand(2, 0);
  bytes.insert(bytes.end(), 84u, 0);  // 76-byte cmdinfo + in/out int32; nothing reads them here
  appendI32(1);
  bytes.push_back(0);  // payload {0} is one net_NOP, which counts as decoded
  beginCommand(6, 0);
  appendI32(static_cast<std::int32_t>(dataTableBody.size()));
  bytes.insert(bytes.end(), dataTableBody.begin(), dataTableBody.end());
  bytes.push_back(7);
  for (int i = 0; i < 3; ++i) bytes.push_back(0);
  return bytes;
}

struct WireScan {
  bool scanOk = false;
  DemoNetworkSummary summary;
};

// scanKnownDemoMessages reads from a path, so the fixture reaches disk: it is
// the only public entry point that runs the command-6 body (demo_header.cpp:279).
bool scanSyntheticDataTable(const std::vector<std::uint8_t>& bytes, WireScan& out) {
  static std::size_t sequence = 0;
  std::error_code error;
  const std::filesystem::path directory = std::filesystem::temp_directory_path(error);
  if (error) return false;
  const std::filesystem::path path = directory
      / ("t35_datatable_" + std::to_string(++sequence) + "_"
         + std::to_string(reinterpret_cast<std::uintptr_t>(&bytes)) + ".dem");
  {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) return false;
  }
  tf2::native::DemoHeader header;
  tf2::native::DemoIndex index;
  const bool indexed = tf2::native::parseDemoHeader(bytes, header)
      && tf2::native::indexDemoCommands(bytes, header, index);
  if (indexed) {
    out.summary.networkProtocol = header.networkProtocol;
    out.scanOk = tf2::native::scanKnownDemoMessages(path, index, out.summary);
  }
  std::filesystem::remove(path, error);
  return out.scanOk;
}

void fixtureDataTableArrayElement() {
  std::cout << "-- CA-09 array element through the data table parser\n";

  // Only the Array prop carries a range; finding by type is what keeps the
  // negative control from matching the element prop that shares its name.
  const auto findArrayProp = [](const std::vector<SendPropSchema>& props) -> const SendPropSchema* {
    for (const SendPropSchema& prop : props) {
      if (prop.type == SendPropType::Array) return &prop;
    }
    return nullptr;
  };

  WireScan scanned;
  check(scanSyntheticDataTable(syntheticDataTableDemo(dataTableArrayBody(256u)), scanned),
        "datatable wire: synthetic demo indexed and scanned");
  const DemoNetworkSummary& summary = scanned.summary;
  check(summary.packetsScanned == 1 && summary.malformedPackets == 0,
        "datatable wire: one packet scanned, none malformed");
  check(summary.dataTablePacketCount == 1, "datatable wire: command-6 body parsed as a data table");
  check(summary.dataTableServerClassCount == 1, "datatable wire: body kept its server class count");
  check(summary.sendTableSchemas.size() == 1, "datatable wire: body built one table");
  if (summary.sendTableSchemas.size() != 1) return;
  const SendTableSchema& table = summary.sendTableSchemas[0];
  check(table.name == "DT_TestViewModel", "datatable wire: table keeps its name");
  check(table.props.size() == 2, "datatable wire: element prop folded into the array, not kept apart");
  check(table.flattenedProps.size() == 2, "datatable wire: flatten keeps both leaf props");

  const SendPropSchema* pose = findArrayProp(table.props);
  check(pose != nullptr, "datatable wire: array prop present");
  if (pose == nullptr) return;
  check(pose->name == "m_flPoseParameter", "datatable wire: array prop keeps its name");
  check(pose->elementCount == 8, "datatable wire: array keeps elementCount 8");
  check(pose->arrayElementType == SendPropType::Float, "datatable wire: element type came from the element prop");
  check(pose->arrayElementFlags == 256, "datatable wire: element flags came from the element prop");
  check(pose->arrayElementBitCount == 8, "datatable wire: element bitCount came from the element prop");
  check(std::fabs(pose->arrayElementLowValue - 0.0f) <= 1e-6f,
        "datatable wire: element low 0.0 came from the element prop");
  check(std::fabs(pose->arrayElementHighValue - 1.0f) <= 1e-6f,
        "datatable wire: element high 1.0 came from the element prop");
  check(pose->arrayElementHasFloatRange, "datatable wire: element float-range flag came from the element prop");

  // The decoder reads the flattened list, so the range has to survive flatten.
  const SendPropSchema* flattenedPose = findArrayProp(table.flattenedProps);
  check(flattenedPose != nullptr, "datatable wire: array prop survives flatten");
  if (flattenedPose == nullptr) return;
  check(std::fabs(flattenedPose->arrayElementHighValue - 1.0f) <= 1e-6f,
        "datatable wire: flatten keeps the element high 1.0");
  check(flattenedPose->arrayElementHasFloatRange, "datatable wire: flatten keeps the element float-range flag");

  // Negative control: the same body with SPROP_INSIDEARRAY cleared. The element
  // prop is then an ordinary prop, nothing is folded, and the array keeps its
  // defaults -- which is what the assertions above would be reading if the fold
  // were removed from the parser.
  WireScan control;
  check(scanSyntheticDataTable(syntheticDataTableDemo(dataTableArrayBody(0u)), control),
        "datatable wire control: same body without INSIDEARRAY still scans");
  check(control.summary.dataTablePacketCount == 1, "datatable wire control: body still parses");
  check(control.summary.malformedPackets == 0, "datatable wire control: no malformed packets");
  if (control.summary.sendTableSchemas.size() != 1) {
    check(false, "datatable wire control: body built one table");
    return;
  }
  const SendTableSchema& controlTable = control.summary.sendTableSchemas[0];
  check(controlTable.props.size() == 3, "datatable wire control: without INSIDEARRAY nothing is folded");
  const SendPropSchema* controlPose = findArrayProp(controlTable.props);
  check(controlPose != nullptr, "datatable wire control: array prop still present");
  if (controlPose == nullptr) return;
  check(!controlPose->arrayElementHasFloatRange,
        "datatable wire control: array element float-range stays default");
  check(std::fabs(controlPose->arrayElementHighValue - 0.0f) <= 1e-6f,
        "datatable wire control: array element high stays 0.0");
  check(controlPose->arrayElementType == SendPropType::Int,
        "datatable wire control: array element type stays default");
}

// ------------------------------------- PARSE-2 post-gap delta recovery
void fixtureGapRecovery() {
  std::cout << "-- PARSE-2 post-gap delta checkpoint recovery\n";
  const std::string healthKey = "DT_TestEntity.m_iHealth";
  const std::string teamKey = "DT_TestEntity.m_iTeamNum";
  DemoNetworkSummary summary = makeSummary();
  const auto propertyValue = [](const tf2::native::EntityState& state,
                                const std::string& key, std::int64_t* out) {
    const auto it = state.properties.find(key);
    if (it == state.properties.end()) return false;
    *out = it->second.intValue;
    return true;
  };
  const auto pushPacket = [&](std::int32_t tick, BitWriter& out) {
    BitWriter stream;
    stream.write(3, 6);
    stream.write(static_cast<std::uint32_t>(tick), 32);
    stream.write(0, 16);
    stream.write(0, 16);
    stream.append(out);
    writeSentinelTick(stream);
    return run(summary, stream);
  };

  {
    BitWriter body;
    writeUpdate(body, 0, 2);       // Enter entity 0
    body.write(0, 1);
    body.write(1, 10);
    writeProp(body, 0, 100);       // m_iHealth = 100
    writeProp(body, 0, 2);         // m_iTeamNum = 2
    writePropListEnd(body);
    BitWriter out;
    writePacketEntities(out, 16, false, 0, 1, body, 0, false);
    check(sentinelReached(summary, pushPacket(100, out)), "gap recovery: initial full packet");
  }
  {
    BitWriter body;
    writeUpdate(body, 7, 0);       // Incomplete: unbound entity 7 -> gap at tick 120
    BitWriter out;
    writePacketEntities(out, 16, false, 0, 1, body, 0, false);
    check(sentinelReached(summary, pushPacket(120, out)), "gap recovery: incomplete packet");
    check(summary.entityHistoryHasGap, "gap recovery: incomplete packet flagged gap");
  }
  {
    BitWriter body;
    writeUpdate(body, 0, 0);       // Complete delta Preserve after gap -> recovers history!
    writeProp(body, 0, 175);       // m_iHealth = 175
    writePropListEnd(body);
    body.write(0, 1);
    BitWriter out;
    writePacketEntities(out, 16, true, 100, 1, body, 0, false);
    check(sentinelReached(summary, pushPacket(130, out)), "gap recovery: delta recovery packet");
    check(!summary.entityHistoryHasGap, "gap recovery: gap cleared by complete delta packet");
    check(summary.entityHistoryDroppedPackets == 0, "gap recovery: post-gap delta was NOT dropped");
  }
  {
    BitWriter body;
    writeUpdate(body, 0, 0);       // Subsequent delta Preserve at tick 140
    writeProp(body, 0, 200);       // m_iHealth = 200
    writePropListEnd(body);
    body.write(0, 1);
    BitWriter out;
    writePacketEntities(out, 16, true, 130, 1, body, 0, false);
    check(sentinelReached(summary, pushPacket(140, out)), "gap recovery: post-recovery delta packet");
    check(summary.entityHistoryDroppedPackets == 0, "gap recovery: subsequent delta not dropped");
    std::vector<tf2::native::EntityState> states;
    std::int32_t resolved = -1;
    std::int64_t val = 0;
    const auto st140 = tf2::native::queryEntitySnapshotAtOrBeforeTick(summary, 140, states, &resolved);
    check(st140 == tf2::native::EntitySnapshotQueryStatus::Available && resolved == 140,
          "gap recovery: tick 140 resolves as Available");
    check(states.size() > 0 && propertyValue(states[0], healthKey, &val) && val == 200,
          "gap recovery: tick 140 carries updated health");
    check(states.size() > 0 && propertyValue(states[0], teamKey, &val) && val == 2,
          "gap recovery: tick 140 retained untouched team property from live state");
    const auto st90 = tf2::native::queryEntitySnapshotAtOrBeforeTick(summary, 90, states, &resolved);
    check(st90 == tf2::native::EntitySnapshotQueryStatus::Gap,
          "gap recovery: pre-gap tick without archive still reports Gap");
  }
}

}  // namespace

int main() {
  std::cout << "entity_message_fixture_probe\n";
  fixtureMessageLayouts();
  fixtureEntityUpdates();
  fixtureBaselineSlots();
  fixtureArrayProperty();
  fixtureVectorQAngles();
  fixtureDataTableArrayElement();
  fixtureGapRecovery();
  std::cout << "fixture_failures=" << g_failures << '\n';
  return g_failures == 0 ? 0 : 1;
}
