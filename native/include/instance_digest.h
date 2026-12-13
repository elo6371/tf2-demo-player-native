// native/include/instance_digest.h
// D84-1 (2026-11-28): a stable per-instance digest for the --trace-instance-digest
// diagnostic (default off). Prints one line per drawn instance on the capture frame
// so D84-2 can diff A/B runs and locate the accumulator that depends on draw history.
//
// The digest is over the BIT PATTERN of the inputs (via memcpy), not their text
// rendering: two floats that print the same %.9f but differ in low bits must hash
// differently. poseParams and bonesHash are caller-supplied stable summaries.
// Hash: FNV-1a 64-bit, offset basis 1469598103934665603, prime 1099511628211.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

struct InstanceDigestInput {
  int entityIndex = -1;
  std::string modelPath;
  int sequence = -1;
  float cycle = 0.0f;
  std::string poseParams;
  std::uint64_t bonesHash = 0;
};

// FNV-1a over: entityIndex (4 bytes LE), modelPath bytes + 0 separator,
// sequence (4 bytes LE), cycle (4 bytes IEEE-754 bit pattern), poseParams bytes
// + 0 separator, bonesHash (8 bytes LE). Returns the hex digest (16 lowercase
// digits, no prefix), suitable for a trace line.
std::string instanceDigestHex(const InstanceDigestInput& input);

// Stable hash of a bone-matrix block: FNV-1a over the raw float bit patterns,
// row-major, with the matrix count folded in first. 0 matrices -> hash of just
// the count (never 0 unless caller passes an empty tail that hashes to 0).
std::uint64_t boneMatricesHash(const std::vector<std::array<float, 16>>& matrices);

// Convenience: append one comment-free trace line into out, e.g.
//   digest: ent=42 model=... seq=7 cycle=0.123456789 poseParams=... bonesHash=... digest=...
std::string formatInstanceDigestLine(const InstanceDigestInput& input,
                                     const std::string& digestHex);

}  // namespace tf2::native
