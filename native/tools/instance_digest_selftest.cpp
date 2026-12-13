// D84-1 selftest: same input -> same digest; any single field change -> different.
#include "instance_digest.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;
void expect(bool ok, const char* what) {
  if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
}

int main() {
  using tf2::native::InstanceDigestInput;
  InstanceDigestInput base;
  base.entityIndex = 42;
  base.modelPath = "models/player/scout.mdl";
  base.sequence = 7;
  base.cycle = 0.123456789f;
  base.poseParams = "move=0.75,aim=12.5";
  base.bonesHash = 0x0123456789abcdefull;

  const std::string d0 = tf2::native::instanceDigestHex(base);
  expect(d0 == tf2::native::instanceDigestHex(base), "same input is stable");
  expect(d0.size() == 16, "digest is 16 hex digits");

  InstanceDigestInput v = base; v.entityIndex = 43;
  expect(tf2::native::instanceDigestHex(v) != d0, "entity change flips digest");
  v = base; v.modelPath = "models/player/soldier.mdl";
  expect(tf2::native::instanceDigestHex(v) != d0, "model change flips digest");
  v = base; v.sequence = 8;
  expect(tf2::native::instanceDigestHex(v) != d0, "sequence change flips digest");
  v = base; v.cycle += 1e-6f;
  expect(tf2::native::instanceDigestHex(v) != d0, "cycle bit change flips digest");
  v = base; v.poseParams = "move=0.7501,aim=12.5";
  expect(tf2::native::instanceDigestHex(v) != d0, "poseParams change flips digest");
  v = base; v.bonesHash ^= 1ull;
  expect(tf2::native::instanceDigestHex(v) != d0, "bonesHash change flips digest");

  std::vector<std::array<float, 16>> bones(2);
  bones[0][0] = 1.0f; bones[1][15] = 1.0f;
  const auto bh0 = tf2::native::boneMatricesHash(bones);
  expect(bh0 == tf2::native::boneMatricesHash(bones), "bone hash stable");
  auto bones2 = bones; bones2[1][15] = 0.99999994f;
  expect(tf2::native::boneMatricesHash(bones2) != bh0, "one bone bit flips bone hash");
  bones2 = bones; bones2.push_back({});
  expect(tf2::native::boneMatricesHash(bones2) != bh0, "matrix count flips bone hash");

  const std::string line = tf2::native::formatInstanceDigestLine(base, d0);
  expect(line.find("ent=42") != std::string::npos, "line has ent");
  // A float printed with %.9f shows its exact binary value (0.123456789f -> 0.123456791),
  // so assert the stable 9-decimal field rather than the decimal literal.
  expect(line.find("cycle=0.1234567") != std::string::npos, "line has %.9f cycle field");
  expect(line.find("digest=" + d0) != std::string::npos, "line has digest");

  std::printf("SELFTEST=%s %d/12 passed\n", failures == 0 ? "PASS" : "FAIL", 12 - failures);
  return failures == 0 ? 0 : 1;
}
