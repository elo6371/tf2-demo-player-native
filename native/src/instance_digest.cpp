// native/src/instance_digest.cpp -- D84-1 diagnostic helper (default off).
#include "instance_digest.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace tf2::native {
namespace {

constexpr std::uint64_t kOffsetBasis = 1469598103934665603ull;
constexpr std::uint64_t kPrime = 1099511628211ull;

void fnvBytes(std::uint64_t& hash, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < size; ++i) {
    hash ^= static_cast<std::uint64_t>(bytes[i]);
    hash *= kPrime;
  }
}

void fnvInt32(std::uint64_t& hash, std::int32_t value) {
  fnvBytes(hash, &value, sizeof(value));
}

void fnvUInt64(std::uint64_t& hash, std::uint64_t value) {
  fnvBytes(hash, &value, sizeof(value));
}

void fnvString(std::uint64_t& hash, const std::string& value) {
  fnvBytes(hash, value.data(), value.size());
  const unsigned char zero = 0;
  fnvBytes(hash, &zero, 1);
}

std::string hex64(std::uint64_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] = kDigits[value & 0xfu];
    value >>= 4;
  }
  return out;
}

}  // namespace

std::string instanceDigestHex(const InstanceDigestInput& input) {
  std::uint64_t hash = kOffsetBasis;
  fnvInt32(hash, static_cast<std::int32_t>(input.entityIndex));
  fnvString(hash, input.modelPath);
  fnvInt32(hash, static_cast<std::int32_t>(input.sequence));
  const std::uint32_t cycleBits = [](float value) {
    std::uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value), "float bit pattern needs 32 bits");
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
  }(input.cycle);
  fnvBytes(hash, &cycleBits, sizeof(cycleBits));
  fnvString(hash, input.poseParams);
  fnvUInt64(hash, input.bonesHash);
  return hex64(hash);
}

std::uint64_t boneMatricesHash(const std::vector<std::array<float, 16>>& matrices) {
  std::uint64_t hash = kOffsetBasis;
  fnvUInt64(hash, static_cast<std::uint64_t>(matrices.size()));
  for (const auto& matrix : matrices) {
    for (float value : matrix) {
      const std::uint32_t bits = [](float v) {
        std::uint32_t b = 0;
        std::memcpy(&b, &v, sizeof(b));
        return b;
      }(value);
      fnvBytes(hash, &bits, sizeof(bits));
    }
  }
  return hash;
}

std::string formatInstanceDigestLine(const InstanceDigestInput& input,
                                     const std::string& digestHex) {
  char cycleText[32] = {};
  std::snprintf(cycleText, sizeof(cycleText), "%.9f", static_cast<double>(input.cycle));
  std::string line = "digest: ent=" + std::to_string(input.entityIndex)
    + " model=" + input.modelPath
    + " seq=" + std::to_string(input.sequence)
    + " cycle=" + cycleText
    + " poseParams=" + input.poseParams
    + " bonesHash=" + hex64(input.bonesHash)
    + " digest=" + digestHex;
  return line;
}

}  // namespace tf2::native
