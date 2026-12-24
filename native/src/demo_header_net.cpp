#include "demo_header.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <queue>
#include <chrono>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "demo_header_internal.h"

namespace tf2::native {

bool readVoiceInit(MessageBits& bits, DemoNetworkSummary& summary) {
  std::string codec;
  std::uint32_t quality = 0;
  std::uint32_t sampleRate = 0;
  if (!bits.readString(codec) || !bits.read(8, quality)) return false;
  if (quality == 255 && !bits.read(16, sampleRate)) return false;
  ++summary.voiceInitCount;
  return true;
}

bool readVoiceData(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t fromClient = 0;
  std::uint32_t proximity = 0;
  std::uint32_t payloadBits = 0;
  if (!bits.read(8, fromClient) || !bits.read(8, proximity) || !bits.read(16, payloadBits)) return false;
  if (payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.voiceDataCount;
  summary.voicePayloadBits += payloadBits;
  return true;
}
namespace {

// F0-a (QA1B-01/02): budgets for svc_DataTable. A local demo carries 100-300
// tables and each flattens to a few hundred props, so these numbers sit two
// orders of magnitude above anything a real map needs. What they stop is not a
// big map: it is a 20 KB body naming 50000 tables, and a diamond whose
// two-props-per-level shape makes the flatten pass emit 2^depth copies of one
// leaf table. Both are refused before the allocation they would pay for, and
// the reason is named so a gate can assert WHICH bound fired instead of
// inferring it from a size.
constexpr std::size_t kMaxSendTableSchemas = 4096;
constexpr std::size_t kMaxFlattenedPropsPerTable = 4096;
constexpr std::size_t kMaxFlattenedPropsTotal = 1u << 18;
const char* g_budgetRejectReason = nullptr;

void noteBudgetReject(const char* reason) { g_budgetRejectReason = reason; }

bool flattenSendTableSchemas(DemoNetworkSummary& summary);
bool readDataTablePacket(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t tick = 0, lengthBytes = 0;
  if (!bits.read(32, tick) || !bits.read(32, lengthBytes)) return false;
  if (lengthBytes > bits.remaining() / 8u || lengthBytes > 128u * 1024u * 1024u) return false;
  std::vector<std::uint8_t> payload((static_cast<std::size_t>(lengthBytes) + 7u) / 8u, 0);
  for (std::size_t bit = 0; bit < static_cast<std::size_t>(lengthBytes) * 8u; ++bit) {
    std::uint32_t value = 0;
    if (!bits.read(1, value)) return false;
    payload[bit / 8u] |= static_cast<std::uint8_t>(value << (bit % 8u));
  }
  MessageBits body(payload);
  return readDataTableBody(body, summary);
}
} // namespace

// The decoders report rejection through their bool and DemoNetworkSummary has no
// field for a name; recording the last budget rejection here is what lets a gate
// assert the reason. Cleared at the start of every scan.
void setParserBudgetRejectReason(const char* reason) { g_budgetRejectReason = reason; }
const char* parserBudgetRejectReason() { return g_budgetRejectReason; }

bool readDataTableBody(MessageBits& bits, DemoNetworkSummary& summary) {
  summary.sendTableIndexByClass.clear();
  while (bits.remaining() > 16u) {
    std::uint32_t hasTable = 0;
    if (!bits.read(1, hasTable)) return false;
    if (hasTable == 0) break;
    // 20 bits buy one table, so the count -- not the body length -- is what an
    // attacker controls here. Refuse before the next schema is constructed.
    if (summary.sendTableSchemas.size() >= kMaxSendTableSchemas) {
      noteBudgetReject("datatable-schema-cap");
      return false;
    }
    std::uint32_t needsDecoder = 0, propCount = 0;
    SendTableSchema table;
    if (!bits.read(1, needsDecoder) || !bits.readString(table.name) || !bits.read(10, propCount)) return false;
    table.needsDecoder = needsDecoder != 0;
    table.props.reserve(propCount);
    ++summary.dataTableDefinitionCount;
    summary.dataTablePropCount += propCount;
    if (summary.dataTableNames.size() < 256) summary.dataTableNames.push_back(table.name);
    SendPropSchema pendingArrayElement;
    bool hasPendingArrayElement = false;
    for (std::uint32_t i = 0; i < propCount; ++i) {
      std::uint32_t type = 0, flags = 0;
      SendPropSchema prop;
      if (!bits.read(5, type) || type > 6 || !bits.readString(prop.name) || !bits.read(16, flags)) return false;
      prop.type = static_cast<SendPropType>(type);
      prop.flags = static_cast<std::uint16_t>(flags);
      if ((flags & 64u) != 0 || type == 6u) {
        if (!bits.readString(prop.referencedTable)) return false;
      } else if (type == 5u) {
        std::uint32_t elementCount = 0;
        if (!bits.read(10, elementCount)) return false;
        prop.elementCount = static_cast<std::uint16_t>(elementCount);
      } else {
        std::uint32_t lowBits = 0, highBits = 0, bitCount = 0;
        if (!bits.read(32, lowBits) || !bits.read(32, highBits) || !bits.read(7, bitCount)) return false;
        std::memcpy(&prop.lowValue, &lowBits, sizeof(prop.lowValue));
        std::memcpy(&prop.highValue, &highBits, sizeof(prop.highValue));
        prop.hasFloatRange = type == static_cast<std::uint32_t>(SendPropType::Float) || type == static_cast<std::uint32_t>(SendPropType::Vector) || type == static_cast<std::uint32_t>(SendPropType::VectorXY);
        prop.bitCount = static_cast<std::uint8_t>(bitCount);
      }
      if ((flags & 256u) != 0) {
        pendingArrayElement = prop;
        hasPendingArrayElement = true;
      } else if (hasPendingArrayElement) {
        if (prop.type != SendPropType::Array) return false;
        prop.arrayElementType = pendingArrayElement.type;
        prop.arrayElementFlags = pendingArrayElement.flags;
        prop.arrayElementBitCount = pendingArrayElement.bitCount;
        // The element prop carries its own low/high pair; keep it so the
        // element decode can scale instead of reading a raw integer
        // (engine/dt_encode.cpp:951 decodes the element with this prop).
        prop.arrayElementLowValue = pendingArrayElement.lowValue;
        prop.arrayElementHighValue = pendingArrayElement.highValue;
        prop.arrayElementHasFloatRange = pendingArrayElement.hasFloatRange;
        hasPendingArrayElement = false;
        table.props.push_back(std::move(prop));
      } else {
        table.props.push_back(std::move(prop));
      }
    }
    if (hasPendingArrayElement) return false;
    summary.sendTableSchemas.push_back(std::move(table));
  }
  std::uint32_t classCount = 0;
  if (!bits.read(16, classCount) || classCount > 2048) return false;
  summary.dataTableServerClassCount = classCount;
  summary.serverClassSchemas.reserve(classCount);
  for (std::uint32_t i = 0; i < classCount; ++i) {
    ServerClassSchema serverClass;
    std::uint32_t classId = 0;
    if (!bits.read(16, classId) || !bits.readString(serverClass.name) || !bits.readString(serverClass.dataTable)) return false;
    serverClass.id = static_cast<std::uint16_t>(classId);
    if (summary.dataTableServerClassNames.size() < 512) summary.dataTableServerClassNames.push_back(serverClass.name);
    summary.serverClassSchemas.push_back(std::move(serverClass));
  }
  if (!flattenSendTableSchemas(summary)) return false;
  auto& indices = summary.sendTableIndexByClass;
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.id >= indices.size()) indices.resize(schema.id + 1u, summary.sendTableSchemas.size());
    if (indices[schema.id] < summary.sendTableSchemas.size()) continue;
    const auto table = std::find_if(summary.sendTableSchemas.begin(), summary.sendTableSchemas.end(),
      [&](const SendTableSchema& candidate) { return candidate.name == schema.dataTable; });
    if (table != summary.sendTableSchemas.end()) {
      indices[schema.id] = static_cast<std::size_t>(table - summary.sendTableSchemas.begin());
    }
  }
  ++summary.dataTablePacketCount;
  return true;
}
namespace {

bool flattenSendTableSchemas(DemoNetworkSummary& summary) {
  std::unordered_map<std::string, std::size_t> tableIndex;
  tableIndex.reserve(summary.sendTableSchemas.size());
  for (std::size_t i = 0; i < summary.sendTableSchemas.size(); ++i) tableIndex.emplace(summary.sendTableSchemas[i].name, i);
  using ExcludeSet = std::unordered_set<std::string>;
  constexpr std::size_t kMaxTableFlattenDepth = 128;
  std::function<void(std::size_t, ExcludeSet&, std::unordered_set<std::string>&)> collectExcludes;
  collectExcludes = [&](std::size_t index, ExcludeSet& excludes, std::unordered_set<std::string>& stack) {
    if (index >= summary.sendTableSchemas.size()) return;
    if (stack.size() >= kMaxTableFlattenDepth) return;
    const auto& table = summary.sendTableSchemas[index];
    if (!stack.insert(table.name).second) return;
    for (const auto& prop : table.props) {
      if ((prop.flags & 64u) != 0) {
        excludes.insert(prop.referencedTable + "|" + prop.name);
      } else if (prop.type == SendPropType::DataTable) {
        const auto child = tableIndex.find(prop.referencedTable);
        if (child != tableIndex.end()) collectExcludes(child->second, excludes, stack);
      }
    }
    stack.erase(table.name);
  };
  std::function<void(std::size_t, const ExcludeSet&, std::vector<SendPropSchema>&, std::vector<SendPropSchema>&, std::unordered_set<std::string>&, bool&)> pushCollapse;
  std::function<void(std::size_t, const ExcludeSet&, std::vector<SendPropSchema>&, std::unordered_set<std::string>&, bool&)> pushEnd;
  pushEnd = [&](std::size_t index, const ExcludeSet& excludes, std::vector<SendPropSchema>& output, std::unordered_set<std::string>& stack, bool& overBudget) {
    if (overBudget) return;
    if (stack.size() >= kMaxTableFlattenDepth) return;
    std::vector<SendPropSchema> local;
    pushCollapse(index, excludes, local, output, stack, overBudget);
    if (overBudget) return;
    // Checked before the append: the emission count is the quantity a diamond
    // multiplies, so a cap applied after the vector had grown would already
    // have paid for the allocation it exists to prevent.
    if (local.size() > kMaxFlattenedPropsPerTable - output.size()) {
      overBudget = true;
      return;
    }
    output.insert(output.end(), local.begin(), local.end());
  };
  pushCollapse = [&](std::size_t index, const ExcludeSet& excludes, std::vector<SendPropSchema>& local, std::vector<SendPropSchema>& output, std::unordered_set<std::string>& stack, bool& overBudget) {
    if (overBudget) return;
    if (index >= summary.sendTableSchemas.size()) return;
    if (stack.size() >= kMaxTableFlattenDepth) return;
    const auto& table = summary.sendTableSchemas[index];
    if (!stack.insert(table.name).second) return;
    for (const auto& prop : table.props) {
      if ((prop.flags & 64u) != 0 || excludes.find(table.name + "|" + prop.name) != excludes.end()) continue;
      if (prop.type == SendPropType::DataTable) {
        const auto child = tableIndex.find(prop.referencedTable);
        if (child == tableIndex.end() || stack.count(prop.referencedTable) != 0) continue;
        if ((prop.flags & 4096u) != 0) pushCollapse(child->second, excludes, local, output, stack, overBudget);
        else pushEnd(child->second, excludes, output, stack, overBudget);
        if (overBudget) return;
      } else {
        // A single local vector can grow without bound on a wide table; the
        // per-table budget has to hold here too, not only at the append.
        if (local.size() >= kMaxFlattenedPropsPerTable) {
          overBudget = true;
          return;
        }
        auto leaf = prop;
        leaf.ownerTable = table.name;
        local.push_back(std::move(leaf));
      }
    }
    stack.erase(table.name);
  };
  summary.dataTableFlattenedPropCount = 0;
  for (std::size_t i = 0; i < summary.sendTableSchemas.size(); ++i) {
    ExcludeSet excludes;
    std::unordered_set<std::string> excludeStack;
    collectExcludes(i, excludes, excludeStack);
    std::vector<SendPropSchema> output;
    std::unordered_set<std::string> stack;
    bool overBudget = false;
    pushEnd(i, excludes, output, stack, overBudget);
    if (overBudget) {
      // A table that cannot be flattened inside the budget abandons the whole
      // packet: downstream wire property indexes are derived from this vector,
      // so a half-filled table would be a wrong answer rather than a smaller one.
      noteBudgetReject("datatable-flatten-budget");
      summary.sendTableSchemas[i].flattenedProps.clear();
      return false;
    }
    if (output.size() > kMaxFlattenedPropsTotal - summary.dataTableFlattenedPropCount) {
      noteBudgetReject("datatable-flatten-total-budget");
      return false;
    }
    // Source's flatten pass moves each CHANGES_OFTEN prop to the next front
    // slot with a swap. A stable partition changes the relative order of the
    // remaining props and therefore changes the wire property indexes.
    std::size_t changesOftenEnd = 0;
    for (std::size_t propIndex = 0; propIndex < output.size(); ++propIndex) {
      if ((output[propIndex].flags & 1024u) == 0) continue;
      if (propIndex != changesOftenEnd) std::swap(output[propIndex], output[changesOftenEnd]);
      ++changesOftenEnd;
    }
    for (auto& prop : output) {
      prop.fullName = prop.ownerTable.empty() ? prop.name : (prop.ownerTable + "." + prop.name);
    }
    summary.sendTableSchemas[i].flattenedProps = std::move(output);
    summary.sendTableSchemas[i].watchMaskReady = false;
    ensureSendTableWatchMasks(summary.sendTableSchemas[i]);
    summary.dataTableFlattenedPropCount += summary.sendTableSchemas[i].flattenedProps.size();
  }
  return true;
}
} // namespace

void ensureSendTableWatchMasks(const SendTableSchema& table) {
  if (table.watchMaskReady) return;
  table.renderModelProp = -1;
  table.renderSeqProp = -1;
  table.renderCycleProp = -1;
  table.renderRateProp = -1;
  table.renderEffectsProp = -1;
  table.renderAmbiguous = false;
  table.visLifeStateProp = -1;
  table.visHealthProp = -1;
  table.visCondProp = -1;
  table.visCondBitsProp = -1;
  table.visAmbiguous = false;
  table.stancePropIndices.clear();
  table.vmPropIndices.clear();
  table.teamClassPropIndices.clear();
  const auto recordUnique = [](std::int16_t& slot, bool& ambiguous, std::size_t idx) {
    if (idx > static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max())) {
      ambiguous = true;
      return;
    }
    if (slot >= 0) ambiguous = true;
    else slot = static_cast<std::int16_t>(idx);
  };
  for (std::size_t idx = 0; idx < table.flattenedProps.size(); ++idx) {
    const auto& prop = table.flattenedProps[idx];
    const std::string& raw = prop.name;
    const std::size_t dot = raw.find_last_of('.');
    const std::string_view name = dot == std::string::npos
      ? std::string_view(raw)
      : std::string_view(raw).substr(dot + 1u);
    std::uint32_t mask = 0u;
    if (!name.empty()) {
      switch (name.back()) {
        case 'x':
          if (name == "m_nModelIndex") {
            mask |= kPropWatchRenderTrack | kPropWatchViewModelSeq | kPropWatchAuditExtra;
            recordUnique(table.renderModelProp, table.renderAmbiguous, idx);
          } else if (name == "m_nViewModelIndex") {
            mask |= kPropWatchViewModelSeq;
          } else if (name == "m_iWorldModelIndex") {
            mask |= kPropWatchWeaponWorldModel;
          } else if (name == "m_iItemDefinitionIndex" || name == "m_nPlayerCondEx") {
            mask |= kPropWatchAuditCore;
          }
          break;
        case 'e':
          if (name == "m_nSequence") {
            mask |= kPropWatchRenderTrack | kPropWatchViewModelSeq | kPropWatchAuditExtra;
            recordUnique(table.renderSeqProp, table.renderAmbiguous, idx);
          } else if (name == "m_flCycle") {
            mask |= kPropWatchRenderTrack | kPropWatchViewModelSeq | kPropWatchAuditExtra;
            recordUnique(table.renderCycleProp, table.renderAmbiguous, idx);
          } else if (name == "m_flPlaybackRate") {
            mask |= kPropWatchRenderTrack | kPropWatchViewModelSeq | kPropWatchAuditExtra;
            recordUnique(table.renderRateProp, table.renderAmbiguous, idx);
          } else if (name == "m_lifeState") {
            mask |= kPropWatchPlayerVis | kPropWatchTravelled | kPropWatchAuditCore;
            recordUnique(table.visLifeStateProp, table.visAmbiguous, idx);
          } else if (name == "m_flDucktime") {
            mask |= kPropWatchPlayerStance;
          } else if (name == "m_flSimulationTime") {
            mask |= kPropWatchAuditSimTime | kPropWatchAuditCore;
          } else if (name == "m_nChargeResistType" || name == "m_iWeaponState"
              || name == "m_bCritFire" || name == "m_iType") {
            mask |= kPropWatchAuditCore;
          } else if (name == "m_iCurrentTube" || name == "m_iGoalTube") {
            mask |= kPropWatchAuditExtra;
          } else if (name == "m_iObserverMode" || name == "m_iObjectMode") {
            mask |= kPropWatchAuditCore;
          }
          break;
        case 's':
          if (name == "m_fEffects") {
            mask |= kPropWatchRenderTrack | kPropWatchViewModelSeq;
            recordUnique(table.renderEffectsProp, table.renderAmbiguous, idx);
          } else if (name == "_condition_bits") {
            mask |= kPropWatchPlayerVis | kPropWatchAuditCore;
            recordUnique(table.visCondBitsProp, table.visAmbiguous, idx);
          } else if (name == "m_fFlags") {
            mask |= kPropWatchPlayerStance | kPropWatchAuditCore;
          } else if (name == "m_angEyeAngles") {
            mask |= kPropWatchTransform;
          } else if (name == "m_iClass") {
            mask |= kPropWatchTeamClass | kPropWatchAuditCore;
          }
          break;
        case 'h':
          if (name == "m_iHealth") {
            mask |= kPropWatchPlayerVis;
            recordUnique(table.visHealthProp, table.visAmbiguous, idx);
          }
          break;
        case 'd':
          if (name == "m_nPlayerCond") {
            mask |= kPropWatchPlayerVis | kPropWatchAuditCore;
            recordUnique(table.visCondProp, table.visAmbiguous, idx);
          } else if (name == "m_bDucked") {
            mask |= kPropWatchPlayerStance;
          } else if (name == "m_iDeflected") {
            mask |= kPropWatchAuditCore;
          }
          break;
        case 'g':
          if (name == "m_bDucking") mask |= kPropWatchPlayerStance;
          break;
        case 'y':
          if (name == "m_nAnimationParity") {
            mask |= kPropWatchViewModelSeq | kPropWatchAuditExtra;
          } else if (name == "m_nNewSequenceParity") {
            mask |= kPropWatchViewModelSeq;
          } else if (name == "m_hOwnerEntity" || name == "m_vecVelocity") {
            mask |= kPropWatchAuditCore;
          }
          break;
        case 'n':
          if (name == "m_hWeapon") mask |= kPropWatchViewModelSeq;
          else if (name == "m_vecOrigin") mask |= kPropWatchTransform | kPropWatchTravelled | kPropWatchAuditCore;
          else if (name == "m_angRotation") mask |= kPropWatchTransform;
          break;
        case 'r':
          if (name == "m_hOwner") mask |= kPropWatchViewModelSeq | kPropWatchAuditCore;
          break;
        case 'm':
          if (name == "m_iTeamNum") mask |= kPropWatchTeamClass | kPropWatchAuditCore;
          break;
        case 'l':
          if (name == "m_flChargeLevel") mask |= kPropWatchAuditCore;
          else if (name == "m_bCritical") mask |= kPropWatchAuditCore;
          break;
        case ']':
          if (name == "m_vecViewOffset[2]") mask |= kPropWatchPlayerStance;
          else if (name == "m_vecOrigin[2]") mask |= kPropWatchTransform | kPropWatchTravelled | kPropWatchAuditCore;
          else if (name == "m_angEyeAngles[0]" || name == "m_angEyeAngles[1]") {
            mask |= kPropWatchTransform | kPropWatchAuditCore;
          } else if (name == "m_angEyeAngles[2]" || name == "m_vecVelocity[0]"
              || name == "m_vecVelocity[1]" || name == "m_vecVelocity[2]") {
            mask |= kPropWatchAuditCore;
          } else if (name == "m_angRotation[0]" || name == "m_angRotation[1]"
              || name == "m_angRotation[2]") {
            mask |= kPropWatchTransform;
          } else if (name == "m_hViewModel[0]" || name == "m_hViewModel[1]") {
            mask |= kPropWatchViewModelSeq;
          }
          break;
        case 't':
          if (name == "m_hMoveParent" || name == "m_iParentAttachment") {
            mask |= kPropWatchTransform;
          } else if (name == "m_bHitTarget" || name == "m_hObserverTarget") {
            mask |= kPropWatchAuditCore;
          }
          break;
        case '2':
          if (name == "m_nPlayerCondEx2") mask |= kPropWatchAuditCore;
          break;
        case '3':
          if (name == "m_nPlayerCondEx3") mask |= kPropWatchAuditCore;
          break;
        case '4':
          if (name == "m_nPlayerCondEx4") mask |= kPropWatchAuditCore;
          break;
        case '1':
          if (name == "m_iClip1") mask |= kPropWatchWeaponFire;
          break;
        case 'k':
          if (name == "m_flNextPrimaryAttack") mask |= kPropWatchWeaponFire;
          break;
        default:
          break;
      }
    }
    if (name == "m_hOwnerEntity" || name == "m_hOwner" || name == "m_iItemDefinitionIndex"
        || name == "m_hLauncher" || name == "m_hOriginalLauncher" || name == "m_hThrower"
        || name == "m_hActiveWeapon") {
      mask |= kPropWatchAnalysisAux;
    }
    if (idx <= static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max())) {
      const auto i16 = static_cast<std::int16_t>(idx);
      if (mask & kPropWatchPlayerStance) table.stancePropIndices.push_back(i16);
      if (mask & (kPropWatchViewModelSeq | kPropWatchWeaponWorldModel)) table.vmPropIndices.push_back(i16);
      if (mask & kPropWatchTeamClass) table.teamClassPropIndices.push_back(i16);
    }
    const_cast<SendPropSchema&>(prop).watchMask = mask;
  }
  table.watchMaskReady = true;
}

bool readSendTable(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t needsDecoder = 0;
  std::uint32_t payloadBits = 0;
  if (!bits.read(1, needsDecoder) || !bits.read(16, payloadBits)) return false;
  if (payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.sendTableCount;
  summary.sendTablePayloadBits += payloadBits;
  return true;
}

bool readEntityMessage(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t entityIndex = 0;
  std::uint32_t classId = 0;
  std::uint32_t payloadBits = 0;
  if (!bits.read(11, entityIndex) || !bits.read(9, classId) || !bits.read(11, payloadBits)) return false;
  if (payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.entityMessageCount;
  summary.entityMessagePayloadBits += payloadBits;
  return true;
}

bool readGetCvarValue(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t cookie = 0;
  std::string name;
  if (!bits.read(32, cookie) || !bits.readString(name)) return false;
  ++summary.getCvarValueCount;
  return true;
}
namespace {

} // namespace

bool readFixAngle(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick) {
  std::uint32_t relative = 0;
  if (!bits.read(1, relative)) return false;
  float angles[3] = {};
  for (float& angle : angles) {
    std::uint32_t raw = 0;
    if (!bits.read(16, raw)) return false;
    angle = demoBitAngleToDegrees(raw, 16);
  }
  if (relative != 0 && summary.lastFixAngleValid) {
    for (int axis = 0; axis < 3; ++axis) {
      angles[axis] = std::fmod(angles[axis] + summary.lastFixAngle[axis], 360.0f);
      if (angles[axis] < 0.0f) angles[axis] += 360.0f;
    }
  }
  summary.lastFixAngle[0] = angles[0];
  summary.lastFixAngle[1] = angles[1];
  summary.lastFixAngle[2] = angles[2];
  summary.lastFixAngleValid = true;
  summary.lastFixAngleRelative = relative != 0;
  ++summary.fixAngleCount;
  ++summary.fixAngleDecoded;
  if (summary.fixAngleSamples.size() >= kMaxViewSamples) ++summary.viewSamplesDropped;
  else {
    DemoViewSample sample;
    sample.tick = packetTick;
    sample.angles[0] = angles[0]; sample.angles[1] = angles[1]; sample.angles[2] = angles[2];
    sample.hasAngles = true;
    sample.source = DemoViewSource::FixAngle;
    summary.fixAngleSamples.push_back(sample);
  }
  return true;
}

bool readStringCommand(MessageBits& bits, DemoNetworkSummary& summary) {
  std::string command;
  if (!bits.readString(command)) return false;
  ++summary.stringCommandCount;
  return true;
}

bool readPrefetch(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t soundIndex = 0;
  // MAX_SOUND_INDEX_BITS is 14 from protocol 23 onward, not 24. First source:
  // Valve source-sdk-2013, src/public/soundinfo.h -- SoundInfo_t::ReadDelta()
  // does `if ( nProtoVersion > 22 ) READ_DELTA_UINT( nSoundNum,
  // MAX_SOUND_INDEX_BITS )` and src/public/soundflags.h defines
  // MAX_SOUND_INDEX_BITS 14. The local Rust reference agrees:
  // work/_refs_demostf/src/demo/message/prefetch.rs uses
  // `if protocol_version > 22 { 14 } else { 13 }`.
  // Reading 13 bits for a protocol-23 demo shifts every later message in the
  // packet by one bit, so the rest of the packet decodes as garbage types.
  const std::uint32_t width = summary.networkProtocol > 22 ? 14u : 13u;
  if (!bits.read(width, soundIndex)) return false;
  ++summary.prefetchCount;
  return true;
}
namespace {

// --- Message types the local reference parser implements and this decoder
// --- used to abandon the whole packet on.
// Numbers are Valve's SVC_MESSAGES / NET_Messages enumerations
// (source-sdk-2013 src/engine/netmessages.h). Layouts are from the local Rust
// reference, work/_refs_demostf/src/demo/message/:
//   generated.rs -- FileMessage, SetPauseMessage, MenuMessage,
//                   CmdKeyValuesMessage (primitive-only structs)
//   bspdecal.rs  -- BSPDecalMessage (uses read_bit_coord, NOT BitCoordMP)
// Leaving any of these unimplemented does not merely skip a message: the
// message loop cannot know its length, so it drops the rest of the packet,
// including the svc_PacketEntities that follows in the same packet.

// bf_read::ReadBitCoord -- source-sdk-2013 src/public/bitbuf.cpp.
// 1 bit has_int, 1 bit has_frac, and only if either is set: 1 bit sign,
// 14-bit integer part, 5-bit fractional part. Max 22 bits.
bool skipBitCoord(MessageBits& bits) {
  std::uint32_t hasInt = 0, hasFrac = 0;
  if (!bits.read(1, hasInt) || !bits.read(1, hasFrac)) return false;
  if (!hasInt && !hasFrac) return true;
  std::uint32_t sign = 0;
  if (!bits.read(1, sign)) return false;
  if (hasInt && !bits.skip(14)) return false;
  if (hasFrac && !bits.skip(5)) return false;
  return true;
}
} // namespace

// net_File = 2: transfer_id(32) + null-terminated name + requested(1).
bool readFileMessage(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t transferId = 0, requested = 0;
  std::string fileName;
  if (!bits.read(32, transferId) || !bits.readString(fileName) || !bits.read(1, requested)) return false;
  ++summary.fileMessageCount;
  return true;
}

// svc_SetPause = 11: 1 bit. This is the type that used to truncate the packet
// that carried the demo's first svc_PacketEntities after a pause.
bool readSetPause(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t pause = 0;
  if (!bits.read(1, pause)) return false;
  ++summary.setPauseCount;
  summary.setPauseState = pause != 0;
  return true;
}

// svc_BSPDecal = 21: 3 presence flags, a conditional BitCoord per axis, a
// 9-bit texture index, a 1-bit "has entity/model" flag with an 11-bit entity
// and 13-bit model index, then a low-priority bit.
bool readBspDecal(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t hasX = 0, hasY = 0, hasZ = 0;
  if (!bits.read(1, hasX) || !bits.read(1, hasY) || !bits.read(1, hasZ)) return false;
  if (hasX && !skipBitCoord(bits)) return false;
  if (hasY && !skipBitCoord(bits)) return false;
  if (hasZ && !skipBitCoord(bits)) return false;
  std::uint32_t textureIndex = 0;
  if (!bits.read(9, textureIndex)) return false;
  std::uint32_t hasIndices = 0;
  if (!bits.read(1, hasIndices)) return false;
  if (hasIndices) {
    std::uint32_t entIndex = 0, modelIndex = 0;
    if (!bits.read(11, entIndex) || !bits.read(13, modelIndex)) return false;
  }
  std::uint32_t lowPriority = 0;
  if (!bits.read(1, lowPriority)) return false;
  ++summary.bspDecalCount;
  return true;
}

// svc_Menu = 29: kind(16) + byte length(16) + that many bytes.
bool readMenu(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t kind = 0, length = 0;
  if (!bits.read(16, kind) || !bits.read(16, length)) return false;
  const std::size_t payloadBits = static_cast<std::size_t>(length) * 8u;
  if (payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.menuCount;
  return true;
}

// svc_CmdKeyValues = 32: byte length(32) + that many bytes.
bool readCmdKeyValues(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t length = 0;
  if (!bits.read(32, length)) return false;
  const std::size_t payloadBits = static_cast<std::size_t>(length) * 8u;
  if (payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.cmdKeyValuesCount;
  return true;
}

bool readUserMessage(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t messageType = 0;
  std::uint32_t payloadBits = 0;
  if (!bits.read(8, messageType) || !bits.read(11, payloadBits) || payloadBits > bits.remaining() || !bits.skip(payloadBits)) return false;
  ++summary.userMessageCount;
  summary.userMessagePayloadBits += payloadBits;
  return true;
}
namespace {

bool skipCoord(MessageBits& bits, bool integral, bool lowPrecision, bool multiplayer) {
  if (!multiplayer) {
    std::uint32_t hasInt = 0, hasFraction = 0;
    if (!bits.read(1, hasInt) || !bits.read(1, hasFraction)) return false;
    if (!hasInt && !hasFraction) return true;
    if (!bits.skip(1)) return false;
    if (hasInt && !bits.skip(14)) return false;
    return !hasFraction || bits.skip(5);
  }
  std::uint32_t inBounds = 0, hasInt = 0;
  if (!bits.read(1, inBounds) || !bits.read(1, hasInt)) return false;
  if (integral) {
    if (!hasInt) return true;
    if (!bits.skip(1)) return false;
    return bits.skip(inBounds ? 11 : 14);
  }
  if (!bits.skip(1)) return false;
  if (hasInt && !bits.skip(inBounds ? 11 : 14)) return false;
  return bits.skip(lowPrecision ? 3 : 5);
}

// CA-07: the denominator is NORMAL_DENOMINATOR = (1 << 11) - 1 = 2047, not 2048.
// [S] public/coordsize.h:27-29 defines NORMAL_FRACTIONAL_BITS 11,
// NORMAL_DENOMINATOR ((1<<11)-1) and NORMAL_RESOLUTION (1.0f/NORMAL_DENOMINATOR);
// [S] tier1/bitbuf.cpp:1291-1307 bf_read::ReadBitNormal multiplies the 11-bit
// fraction by NORMAL_RESOLUTION, and bf_write::WriteBitNormal (same file,
// :674-690) encodes fractval = (int)(f * NORMAL_DENOMINATOR) clamped to 2047.
// Dividing by 2048 therefore loses the top step (fraction 2047 reads back as
// 0.99951 instead of 1.0) and shifts every value by ~1 LSB -- CA-07.
// (This is not the D-95 1-LSB jitter: that one is downstream in the render/depth
// chain; this is a wire-format inverse that happens to be off by one step.)
bool readNormalFloatValue(MessageBits& bits, float& value) {
  std::uint32_t negative = 0, fraction = 0;
  if (!bits.read(1, negative) || !bits.read(11, fraction)) return false;
  value = static_cast<float>(fraction) / 2047.0f;
  if (negative != 0) value = -value;
  return true;
}

bool readCoordValue(MessageBits& bits, bool integral, bool lowPrecision, bool multiplayer, float& value) {
  if (!multiplayer) {
    std::uint32_t hasInt = 0, hasFraction = 0;
    if (!bits.read(1, hasInt) || !bits.read(1, hasFraction)) return false;
    if (!hasInt && !hasFraction) { value = 0.0f; return true; }
    std::uint32_t negative = 0;
    if (!bits.read(1, negative)) return false;
    std::uint32_t integer = 0, fraction = 0;
    if (hasInt && !bits.read(14, integer)) return false;
    if (hasFraction && !bits.read(5, fraction)) return false;
    value = (static_cast<float>(hasInt ? integer + 1u : 0u) + static_cast<float>(fraction) / 32.0f) * (negative ? -1.0f : 1.0f);
    return true;
  }
  std::uint32_t inBounds = 0, hasInt = 0, negative = 0;
  if (!bits.read(1, inBounds) || !bits.read(1, hasInt)) return false;
  if (integral) {
    if (!hasInt) { value = 0.0f; return true; }
    if (!bits.read(1, negative)) return false;
    std::uint32_t integer = 0;
    if (!bits.read(inBounds ? 11u : 14u, integer)) return false;
    value = static_cast<float>(integer + 1u) * (negative ? -1.0f : 1.0f);
    return true;
  }
  if (!bits.read(1, negative)) return false;
  std::uint32_t integer = 0, fraction = 0;
  if (hasInt && !bits.read(inBounds ? 11u : 14u, integer)) return false;
  const std::uint32_t fractionBits = lowPrecision ? 3u : 5u;
  if (!bits.read(fractionBits, fraction)) return false;
  value = (static_cast<float>(hasInt ? integer + 1u : 0u) + static_cast<float>(fraction) / static_cast<float>(1u << fractionBits)) * (negative ? -1.0f : 1.0f);
  return true;
}
} // namespace

const SendTableSchema* tableForClass(const DemoNetworkSummary& summary, std::uint32_t classId) {
  if (classId < summary.sendTableIndexByClass.size()) {
    const auto index = summary.sendTableIndexByClass[classId];
    if (index < summary.sendTableSchemas.size()) return &summary.sendTableSchemas[index];
  }
  std::string className;
  for (const auto& classSchema : summary.serverClassSchemas) {
    if (classSchema.id != classId) continue;
    for (const auto& table : summary.sendTableSchemas) if (table.name == classSchema.dataTable) return &table;
  }
  if (classId < summary.serverClassNames.size()) className = summary.serverClassNames[classId];
  if (!className.empty()) for (const auto& classSchema : summary.serverClassSchemas) {
    if (classSchema.name != className) continue;
    for (const auto& table : summary.sendTableSchemas) if (table.name == classSchema.dataTable) return &table;
  }
  return nullptr;
}

std::uint32_t effectiveServerClassCount(const DemoNetworkSummary& summary) {
  return summary.serverClassCount != 0
      ? summary.serverClassCount
      : static_cast<std::uint32_t>(summary.dataTableServerClassCount);
}
namespace {

bool readSendPropFloat(MessageBits& bits, const SendPropSchema& prop, float& out) {
  const std::uint16_t flags = prop.flags;
  if ((flags & 2u) != 0) return readCoordValue(bits, false, false, false, out);
  if ((flags & 32u) != 0) return readNormalFloatValue(bits, out);
  if ((flags & 32768u) != 0) return readCoordValue(bits, true, false, true, out);
  if ((flags & 16384u) != 0) return readCoordValue(bits, false, true, true, out);
  if ((flags & 8192u) != 0) return readCoordValue(bits, false, false, true, out);
  const std::uint32_t width = (flags & 4u) != 0 ? 32u : (prop.bitCount == 0 ? 32u : prop.bitCount);
  std::uint32_t raw = 0;
  if (!bits.read(width, raw)) return false;
  if (width == 32u && (flags & 4u) != 0) {
    std::memcpy(&out, &raw, sizeof(out));
  } else if (prop.hasFloatRange && prop.bitCount > 0 && prop.bitCount < 32u && prop.highValue > prop.lowValue) {
    const std::uint32_t maxRaw = (1u << prop.bitCount) - 1u;
    out = prop.lowValue + (prop.highValue - prop.lowValue) * (static_cast<float>(raw) / static_cast<float>(maxRaw));
  } else {
    out = static_cast<float>(raw);
  }
  return true;
}

bool readSendPropValueDepth(MessageBits& bits, const SendPropSchema& prop, EntityPropertyValue& value,
                            std::uint32_t depth) {
  constexpr std::uint32_t kMaxValueDepth = 64;
  if (depth > kMaxValueDepth) return false;
  if (prop.type == SendPropType::Array || prop.type == SendPropType::String
      || prop.type == SendPropType::DataTable) {
    value = {};
  }
  value.type = prop.type;
  const std::uint16_t flags = prop.flags;
  switch (prop.type) {
    case SendPropType::Int: {
      if ((flags & 32u) != 0) {
        std::uint32_t raw = 0;
        if (!bits.readVarInt(raw)) return false;
        if ((flags & 1u) != 0) value.intValue = static_cast<std::int64_t>(raw);
        else {
          const std::uint32_t sign = static_cast<std::uint32_t>(-static_cast<std::int32_t>(raw & 1u));
          value.intValue = static_cast<std::int64_t>((raw >> 1u) ^ sign);
        }
        return true;
      }
      const std::uint32_t width = prop.bitCount == 0 ? 32u : prop.bitCount;
      std::uint32_t raw = 0;
      if (!bits.read(width, raw)) return false;
      if ((flags & 1u) != 0 || width >= 32u) value.intValue = static_cast<std::int64_t>(static_cast<std::int32_t>(raw));
      else if ((raw & (1u << (width - 1u))) != 0) value.intValue = static_cast<std::int64_t>(raw | (~0u << width));
      else value.intValue = static_cast<std::int64_t>(raw);
      // Source sends DT_LocalWeaponData clips with SendPropIntWithMinusOneFlag:
      // 0 means no clip, 1 means empty, and the remaining counts are offset by one.
      if ((flags & 1u) != 0 && width == 8u && prop.ownerTable == "DT_LocalWeaponData"
          && (prop.name == "m_iClip1" || prop.name == "m_iClip2")) {
        --value.intValue;
      }
      return true;
    }
    case SendPropType::Float:
      return readSendPropFloat(bits, prop, value.x);
    case SendPropType::Vector:
      if ((flags & 128u) != 0) return readCoordValue(bits, false, false, false, value.x) && readCoordValue(bits, false, false, false, value.y) && readCoordValue(bits, false, false, false, value.z);
      if ((flags & 32u) != 0) {
        // CA-06: SPROP_NORMAL on a Vector does NOT put three normal components on
        // the wire. [S] engine/dt_encode.cpp:119-143 DecodeVector reads v[0] and
        // v[1] with DecodeFloat (:94-117 -> :106-109 SPROP_NORMAL ->
        // bf_read::ReadBitNormal) and then, for normals only, takes ONE sign bit
        // and rebuilds z from x and y:
        //   int signbit = pIn->ReadOneBit();
        //   float v0v0v1v1 = v[0]*v[0] + v[1]*v[1];
        //   v[2] = (v0v0v1v1 < 1.0f) ? sqrtf(1.0f - v0v0v1v1) : 0.0f;
        //   if (signbit) v[2] *= -1.0f;
        // The writer agrees: [S] dt_encode.cpp:507-522 Vector_Encode skips the
        // third component ("Don't write out the third component for normals")
        // and writes the sign bit instead, and :419 budgets
        // NORMAL_FRACTIONAL_BITS+1 bits for it.
        // Wire cost is therefore 12 + 12 + 1 = 25 bits, not 36. Reading z as a
        // third normal component is CA-06: it consumes 11 bits that belong to the
        // next prop, so every prop after this one in the same packet decodes from
        // the wrong bit offset, and z itself is a number the encoder never wrote.
        // The CA-08 XYZE branch above is unrelated and untouched.
        float x = 0.0f, y = 0.0f;
        if (!readNormalFloatValue(bits, x) || !readNormalFloatValue(bits, y)) return false;
        std::uint32_t signbit = 0;
        if (!bits.read(1, signbit)) return false;
        const float x2y2 = x * x + y * y;
        float z = (x2y2 < 1.0f) ? std::sqrt(1.0f - x2y2) : 0.0f;
        if (signbit != 0) z = -z;
        value.x = x;
        value.y = y;
        value.z = z;
        return true;
      }
      // Source applies the vector's float encoding independently to each component.
      return depth < kMaxValueDepth
        && readSendPropFloat(bits, prop, value.x)
        && readSendPropFloat(bits, prop, value.y)
        && readSendPropFloat(bits, prop, value.z);
    case SendPropType::VectorXY:
      return depth < kMaxValueDepth
        && readSendPropFloat(bits, prop, value.x)
        && readSendPropFloat(bits, prop, value.y);
    case SendPropType::String: {
      std::uint32_t length = 0;
      if (!bits.read(9, length) || length > 512u) return false;
      auto& str = value.mutableStringValue();
      str.clear();
      str.reserve(length);
      for (std::uint32_t i = 0; i < length; ++i) { std::uint32_t byte = 0; if (!bits.read(8, byte)) return false; str.push_back(static_cast<char>(byte)); }
      return true;
    }
    case SendPropType::Array: {
      std::uint32_t count = 0;
      std::uint32_t countBits = 1;
      // SendProp::GetNumArrayLengthBits is Q_log2(GetNumElements()) + 1
      // (source-sdk-2013 public/dt_send.cpp:835-846), so an exact power of two
      // still costs the extra bit: 8 elements -> 4 bits.
      while (countBits < 31u && (1u << countBits) <= std::max<std::uint32_t>(1u, prop.elementCount)) ++countBits;
      if (!bits.read(countBits, count) || count > prop.elementCount) return false;
      // Each element is decoded with the ARRAY ELEMENT prop as its schema
      // (engine/dt_encode.cpp:921,951), so the element's own bit width and
      // low/high range govern the value, not the array prop's.
      SendPropSchema child;
      child.type = prop.arrayElementType;
      child.flags = prop.arrayElementFlags;
      child.bitCount = prop.arrayElementBitCount;
      child.lowValue = prop.arrayElementLowValue;
      child.highValue = prop.arrayElementHighValue;
      child.hasFloatRange = prop.arrayElementHasFloatRange;
      auto& arrayElems = value.mutableArrayElements();
      arrayElems.clear();
      arrayElems.reserve(count);
      for (std::uint32_t i = 0; i < count; ++i) {
        EntityPropertyValue element{};
        if (!readSendPropValueDepth(bits, child, element, depth + 1)) return false;
        arrayElems.push_back(std::move(element));
      }
      // Still recorded because the count is what callers read before CA-09 and
      // the element values do not exist for every array (a zero-length array
      // decode keeps an empty vector).
      value.intValue = static_cast<std::int64_t>(count);
      return true;
    }
    case SendPropType::DataTable:
      return false;
  }
  return false;
}
bool skipSendPropValueDepth(MessageBits& bits, const SendPropSchema& prop, std::uint32_t depth) {
  constexpr std::uint32_t kMaxValueDepth = 64;
  if (depth > kMaxValueDepth) return false;
  const std::uint16_t flags = prop.flags;
  float discard = 0.0f;
  switch (prop.type) {
    case SendPropType::Int: {
      if ((flags & 32u) != 0) { std::uint32_t raw = 0; return bits.readVarInt(raw); }
      const std::uint32_t width = prop.bitCount == 0 ? 32u : prop.bitCount;
      return bits.skip(width);
    }
    case SendPropType::Float:
      return readSendPropFloat(bits, prop, discard);
    case SendPropType::Vector:
      if ((flags & 128u) != 0) return readCoordValue(bits, false, false, false, discard) && readCoordValue(bits, false, false, false, discard) && readCoordValue(bits, false, false, false, discard);
      if ((flags & 32u) != 0) return readNormalFloatValue(bits, discard) && readNormalFloatValue(bits, discard) && bits.skip(1);
      return depth < kMaxValueDepth && readSendPropFloat(bits, prop, discard) && readSendPropFloat(bits, prop, discard) && readSendPropFloat(bits, prop, discard);
    case SendPropType::VectorXY:
      return depth < kMaxValueDepth && readSendPropFloat(bits, prop, discard) && readSendPropFloat(bits, prop, discard);
    case SendPropType::String: {
      std::uint32_t length = 0;
      if (!bits.read(9, length) || length > 512u) return false;
      return bits.skip(length * 8u);
    }
    case SendPropType::Array: {
      std::uint32_t count = 0, countBits = 1;
      while (countBits < 31u && (1u << countBits) <= std::max<std::uint32_t>(1u, prop.elementCount)) ++countBits;
      if (!bits.read(countBits, count) || count > prop.elementCount) return false;
      SendPropSchema child;
      child.type = prop.arrayElementType; child.flags = prop.arrayElementFlags;
      child.bitCount = prop.arrayElementBitCount; child.lowValue = prop.arrayElementLowValue;
      child.highValue = prop.arrayElementHighValue; child.hasFloatRange = prop.arrayElementHasFloatRange;
      for (std::uint32_t i = 0; i < count; ++i) { if (!skipSendPropValueDepth(bits, child, depth + 1)) return false; }
      return true;
    }
    case SendPropType::DataTable: return false;
  }
  return false;
}
} // namespace

bool readSendPropValue(MessageBits& bits, const SendPropSchema& prop, EntityPropertyValue& value) {
  return readSendPropValueDepth(bits, prop, value, 0);
}

bool skipSendPropValue(MessageBits& bits, const SendPropSchema& prop) {
  return skipSendPropValueDepth(bits, prop, 0);
}

bool readSetConVar(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t count = 0;
  if (!bits.read(8, count) || count > 255) return false;
  for (std::uint32_t i = 0; i < count; ++i) {
    std::string name;
    std::string value;
    if (!bits.readString(name) || !bits.readString(value)) return false;
    ++summary.setConVarPairCount;
  }
  ++summary.setConVarCount;
  return true;
}

bool readSetView(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t entityIndex = 0;
  if (!bits.read(11, entityIndex)) return false;
  ++summary.setViewCount;
  summary.lastViewEntity = entityIndex;
  return true;
}

bool readClassInfo(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t classCount = 0;
  std::uint32_t createOnClient = 0;
  if (!bits.read(16, classCount) || classCount > 2048 || !bits.read(1, createOnClient)) return false;
  if (!createOnClient) {
    std::uint32_t classIdBits = 0;
    while ((1u << classIdBits) <= classCount && classIdBits < 31) ++classIdBits;
    if (classIdBits == 0) classIdBits = 1;
    for (std::uint32_t i = 0; i < classCount; ++i) {
      std::uint32_t classId = 0;
      std::string className;
      std::string dataTableName;
      if (!bits.read(classIdBits, classId) || !bits.readString(className) || !bits.readString(dataTableName)) return false;
      if (summary.serverClassNames.size() < 512) {
        summary.serverClassNames.push_back(className);
        summary.serverDataTableNames.push_back(dataTableName);
      }
    }
  }
  ++summary.classInfoCount;
  summary.serverClassCount = classCount;
  summary.classCreateOnClient = createOnClient != 0;
  return true;
}

bool readSignonState(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t state = 0;
  std::uint32_t spawnCount = 0;
  if (!bits.read(8, state) || !bits.read(32, spawnCount)) return false;
  ++summary.signonStateCount;
  summary.lastSignonState = state;
  summary.signonSpawnCount = spawnCount;
  return state <= 7;
}

bool readServerInfo(MessageBits& bits, DemoNetworkSummary& summary) {
  std::uint32_t value = 0, hltv = 0, dedicated = 0, replay = 0, playerSlot = 0, maxClients = 0;
  if (!bits.read(16, value) || !bits.read(32, value) || !bits.read(1, hltv) || !bits.read(1, dedicated) || !bits.read(32, value) || !bits.read(16, value)) return false;
  for (int i = 0; i < 16; ++i) if (!bits.read(8, value)) return false;
  if (!bits.read(8, playerSlot) || !bits.read(8, maxClients) || !bits.read(32, value)) return false;
  std::string platform, game, map, skybox, server;
  if (!bits.readStringLimit(platform, 1) || !bits.readString(game) || !bits.readString(map) || !bits.readString(skybox) || !bits.readString(server) || !bits.read(1, replay)) return false;
  summary.serverMap = map; summary.serverName = server;
  summary.serverInfoHltv = hltv != 0;
  summary.serverInfoDedicated = dedicated != 0;
  summary.serverInfoReplayBit = replay != 0;
  summary.serverInfoPlayerSlot = static_cast<std::int32_t>(playerSlot);
  summary.serverInfoMaxClients = maxClients;
  summary.sourceTv = summary.serverInfoHltv;
  return true;
}

} // namespace tf2::native
