// dynamic_brush_rotation_selftest.cpp -- lock-free proof for MASTER-TASKLIST 19.7.
//
// The function under test is NOT copied into this file. dynamic-brush-rotation-check.sh
// extracts the product body verbatim out of native/src/main.cpp and splices it in
// where the marker below sits, so the code this program scores is the code that
// ships. Everything else here is the reference restatement of Source AngleMatrix
// and the assertions.
//
// Reference form used here is algebraic, not a copy of the product formulas:
// Source AngleMatrix documents QAngle(pitch,yaw,roll) as (YAW * PITCH) * ROLL,
// so the expected rotation is the product of three explicit axis matrices with
// pitch about Y, yaw about Z and roll about X, in that order.
//
// Exit: 0 = every assertion held, 1 = at least one failed.
#include <cmath>
#include <cstdio>
#include <cstring>

// @@PRODUCT:dynamicBrushRotationRows@@

namespace {
constexpr float kEps = 1e-5f;
int g_checks = 0;
int g_failures = 0;

void checkTrue(bool ok, const char* what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL line %d  %s\n", line, what);
  }
}

void checkNear(float actual, float expected, const char* what, int line) {
  ++g_checks;
  if (!(std::fabs(actual - expected) <= kEps)) {
    ++g_failures;
    std::printf("FAIL line %d  %s  actual=%.6f expected=%.6f\n", line, what, actual, expected);
  }
}

void mul3(const float a[3][3], const float b[3][3], float out[3][3]) {
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      float sum = 0.0f;
      for (int k = 0; k < 3; ++k) sum += a[i][k] * b[k][j];
      out[i][j] = sum;
    }
  }
}

// (YAW * PITCH) * ROLL, row-major, exact axis axes of the Z-up map frame.
void referenceRows(const float angles[3], float ref[12]) {
  constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
  const float sp = std::sin(angles[0] * kDegToRad), cp = std::cos(angles[0] * kDegToRad);
  const float sy = std::sin(angles[1] * kDegToRad), cy = std::cos(angles[1] * kDegToRad);
  const float sr = std::sin(angles[2] * kDegToRad), cr = std::cos(angles[2] * kDegToRad);
  const float yaw[3][3] = {{cy, -sy, 0.0f}, {sy, cy, 0.0f}, {0.0f, 0.0f, 1.0f}};
  const float pitch[3][3] = {{cp, 0.0f, sp}, {0.0f, 1.0f, 0.0f}, {-sp, 0.0f, cp}};
  const float roll[3][3] = {{1.0f, 0.0f, 0.0f}, {0.0f, cr, -sr}, {0.0f, sr, cr}};
  float yawPitch[3][3];
  mul3(yaw, pitch, yawPitch);
  float m[3][3];
  mul3(yawPitch, roll, m);
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) ref[r * 4 + c] = m[r][c];
  }
}

float det3(const float rows[12]) {
  return rows[0] * (rows[5] * rows[10] - rows[6] * rows[9])
       - rows[1] * (rows[4] * rows[10] - rows[6] * rows[8])
       + rows[2] * (rows[4] * rows[9] - rows[5] * rows[8]);
}

void printRows(const char* tag, const float angles[3], const float rows[12]) {
  std::printf("  %s angles=(%.3f,%.3f,%.3f) rows=[%.6f %.6f %.6f | %.6f %.6f %.6f | %.6f %.6f %.6f]\n",
      tag, static_cast<double>(angles[0]), static_cast<double>(angles[1]),
      static_cast<double>(angles[2]), static_cast<double>(rows[0]),
      static_cast<double>(rows[1]), static_cast<double>(rows[2]),
      static_cast<double>(rows[4]), static_cast<double>(rows[5]),
      static_cast<double>(rows[6]), static_cast<double>(rows[8]),
      static_cast<double>(rows[9]), static_cast<double>(rows[10]));
}
}  // namespace

int main() {
  static const float kCases[][3] = {
    {0.0f, 0.0f, 0.0f},     // identity: a permutation with no inverse still shows here
    {0.0f, 90.0f, 0.0f},
    {0.0f, 45.0f, 0.0f},
    {0.0f, 180.0f, 0.0f},
    {0.0f, -90.0f, 0.0f},
    {0.0f, 270.0f, 0.0f},
    {0.0f, 33.3f, 0.0f},
    {12.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, 25.0f},
    {30.0f, 60.0f, 90.0f},
    {-20.0f, 15.0f, 40.0f},
    {89.0f, 179.0f, -37.0f},
  };
  const int caseCount = static_cast<int>(sizeof(kCases) / sizeof(kCases[0]));
  for (int i = 0; i < caseCount; ++i) {
    const float* angles = kCases[i];
    float rows[12];
    for (int s = 0; s < 12; ++s) rows[s] = 0.0f;
    dynamicBrushRotationRows(angles, rows);
    float ref[12];
    referenceRows(angles, ref);
    int mismatches = 0;
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c) {
        if (!(std::fabs(rows[r * 4 + c] - ref[r * 4 + c]) <= kEps)) ++mismatches;
      }
    }
    ++g_checks;
    if (mismatches != 0) {
      ++g_failures;
      std::printf("FAIL case %d: the rotation block is not Source AngleMatrix (%d of 9 elements differ)\n", i, mismatches);
      printRows("got ", angles, rows);
      printRows("want", angles, ref);
    }
    const float d = det3(rows);
    ++g_checks;
    if (!(std::fabs(d - 1.0f) <= 1e-4f)) {
      ++g_failures;
      std::printf("FAIL case %d: determinant must be +1 for a rotation, got %.6f\n", i, static_cast<double>(d));
    }
    if (angles[0] == 0.0f && angles[2] == 0.0f) {
      ++g_checks;
      if (!(std::fabs(rows[2]) <= kEps && std::fabs(rows[6]) <= kEps && std::fabs(rows[10] - 1.0f) <= kEps)) {
        ++g_failures;
        std::printf("FAIL case %d: pure yaw must leave rows[2]=0 rows[6]=0 rows[10]=1, got %.6f %.6f %.6f\n",
            i, static_cast<double>(rows[2]), static_cast<double>(rows[6]), static_cast<double>(rows[10]));
      }
    }
  }
  // The axis image of a yaw-only turn: model +Z must stay vertical (the door is
  // 128 units tall in Z and 12 thick in Y; swapping those makes it lie down).
  {
    const float angles[3] = {0.0f, 90.0f, 0.0f};
    float rows[12];
    for (int s = 0; s < 12; ++s) rows[s] = 0.0f;
    dynamicBrushRotationRows(angles, rows);
    checkNear(rows[2], 0.0f, "yaw 90: world X of model +Z", __LINE__);
    checkNear(rows[6], 0.0f, "yaw 90: world Y of model +Z", __LINE__);
    checkNear(rows[10], 1.0f, "yaw 90: world Z of model +Z (height must stay vertical)", __LINE__);
    checkNear(rows[1], -1.0f, "yaw 90: world X of model +Y", __LINE__);
    checkNear(rows[0], 0.0f, "yaw 90: world X of model +X", __LINE__);
    checkNear(rows[8], 0.0f, "yaw 90: world Z of model +X", __LINE__);
  }
  // The function owns the rotation only: translation slots belong to the caller.
  {
    const float angles[3] = {10.0f, 20.0f, 30.0f};
    float rows[12];
    for (int s = 0; s < 12; ++s) rows[s] = 0.0f;
    rows[3] = 111.0f; rows[7] = 222.0f; rows[11] = 333.0f;
    dynamicBrushRotationRows(angles, rows);
    checkNear(rows[3], 111.0f, "translation slot rows[3] untouched", __LINE__);
    checkNear(rows[7], 222.0f, "translation slot rows[7] untouched", __LINE__);
    checkNear(rows[11], 333.0f, "translation slot rows[11] untouched", __LINE__);
  }
  std::printf("checks=%d failures=%d\n", g_checks, g_failures);
  std::printf("DYNAMIC-BRUSH-ROTATION=%s\n", g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}