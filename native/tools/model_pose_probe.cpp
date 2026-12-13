#include "animation_binding.h"
#include "player_air_animation.h"
#include "animation_sequence_match.h"
#include "animation_clock.h"
#include "animation_blend.h"
#include "animation_foot_yaw.h"
#include "animation_gesture.h"
#include "animation_pose_family.h"
#include "pose_accumulate.h"
#include "asset_root.h"
#include "demo_header.h"
#include "entity_model.h"
#include "entity_overlay.h"
#include "entity_id_color.h"
#include "model_loader.h"
#include "root_diagnosis.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
bool finite3(const std::array<float, 3>& value) {
  return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
}
float length3(const std::array<float, 3>& value) {
  return std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
}

template <typename T>
void writeAt(std::vector<std::uint8_t>& bytes, std::size_t offset, T value) {
  std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

bool hasDiagnostic(const tf2::native::ModelInspection& inspection, const std::string& needle) {
  for (const auto& diagnostic : inspection.diagnostics) {
    if (diagnostic.find(needle) != std::string::npos) return true;
  }
  for (const auto& diagnostic : inspection.metadata.diagnostics) {
    if (diagnostic.find(needle) != std::string::npos) return true;
  }
  return false;
}

namespace {

constexpr double kPoseMathPi = 3.14159265358979323846;

// Angle of a quaternion's own rotation in degrees. |w| makes q and -q compare
// equal, which is what "how far is this bone from identity" needs.
float poseAngleDegrees(const std::array<float, 4>& q) {
  double w = static_cast<double>(q[3]);
  if (w < 0.0) w = -w;
  if (w > 1.0) w = 1.0;
  return static_cast<float>(2.0 * std::acos(w) * 180.0 / kPoseMathPi);
}

// Angle between two quaternions in degrees, again modulo the q/-q sign.
float poseAngleBetweenDegrees(const std::array<float, 4>& a, const std::array<float, 4>& b) {
  double dot = 0.0;
  for (std::size_t i = 0; i < 4; ++i) dot += static_cast<double>(a[i]) * static_cast<double>(b[i]);
  if (dot < 0.0) dot = -dot;
  if (dot > 1.0) dot = 1.0;
  return static_cast<float>(2.0 * std::acos(dot) * 180.0 / kPoseMathPi);
}

std::array<float, 3> applyPoseMatrix(const std::array<float, 12>& m,
    const std::array<float, 3>& v) {
  return {
    m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3],
    m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7],
    m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11],
  };
}

float poseVectorLength(const std::array<float, 3>& v) {
  return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

std::array<float, 3> poseTranslation(const std::array<float, 12>& m) {
  return {m[3], m[7], m[11]};
}

// A one-bone skeleton whose single local rotation is the test quaternion, so the
// composition path turns a quaternion into the matrix the skinning path uses.
std::array<float, 12> poseMatrixForRotation(const std::array<float, 4>& rotation,
    const std::array<float, 3>& position) {
  const std::vector<std::int32_t> parents{-1};
  const std::vector<std::array<float, 3>> positions{position};
  const std::vector<std::array<float, 4>> rotations{rotation};
  std::vector<std::array<float, 12>> matrices;
  std::string reason;
  if (!tf2::native::composeLocalToModelMatrices(parents, positions, rotations, matrices, reason)
      || matrices.size() != 1) {
    return std::array<float, 12>{{0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}};
  }
  return matrices[0];
}

} // namespace

// T108 A3: unit tests for the pose arithmetic the delta blend depends on. Each
// case prints expected and actual, so a failure names the number instead of just
// failing. Runs inside --self-test and on its own as --pose-math-selftest.
//
// The cases pin the conventions that the rest of the code silently assumes: the
// quaternion-to-matrix mapping used by the skinning path, the Euler order the
// decoder reads out of the MDL, that a parent transform is applied to its child,
// the hemisphere handling of the quaternion product, and the endpoints of the
// scale/accumulate helpers the layering code calls.
int poseMathSelfTest() {
  using namespace tf2::native;
  int failures = 0;
  const auto check = [&failures](const char* name, double expected, double actual, double tolerance) {
    const bool ok = std::fabs(expected - actual) <= tolerance;
    if (!ok) ++failures;
    std::printf("pose-math %-30s expected=%10.5f actual=%10.5f %s\n",
      name, expected, actual, ok ? "ok" : "FAIL");
  };
  const auto checkAxis = [&check](const char* name, const std::array<float, 3>& expected,
      const std::array<float, 3>& actual, double tolerance) {
    for (std::size_t axis = 0; axis < 3; ++axis) {
      std::array<char, 80> label{};
      std::snprintf(label.data(), label.size(), "%s.%c", name, "xyz"[axis]);
      check(label.data(), static_cast<double>(expected[axis]),
        static_cast<double>(actual[axis]), tolerance);
    }
  };

  const float quarterSin = std::sin(static_cast<float>(kPoseMathPi / 4.0));
  const float quarterCos = std::cos(static_cast<float>(kPoseMathPi / 4.0));
  const std::array<float, 4> identity{{0.0f, 0.0f, 0.0f, 1.0f}};
  const std::array<float, 4> quarterTurnZ{{0.0f, 0.0f, quarterSin, quarterCos}};
  const std::array<float, 4> negativeTurnZ{{0.0f, 0.0f, -quarterSin, quarterCos}};
  const std::array<float, 3> origin{{0.0f, 0.0f, 0.0f}};
  const std::array<float, 3> xAxis{{1.0f, 0.0f, 0.0f}};
  const std::array<float, 3> yAxis{{0.0f, 1.0f, 0.0f}};
  const std::array<float, 3> zAxis{{0.0f, 0.0f, 1.0f}};

  // quat -> matrix: the skinning path's rotation convention.
  checkAxis("quatZ90.x", std::array<float, 3>{{0.0f, 1.0f, 0.0f}},
    applyPoseMatrix(poseMatrixForRotation(quarterTurnZ, origin), xAxis), 1.0e-5);
  checkAxis("quatZ-90.x", std::array<float, 3>{{0.0f, -1.0f, 0.0f}},
    applyPoseMatrix(poseMatrixForRotation(negativeTurnZ, origin), xAxis), 1.0e-5);

  // Euler +-90 about each axis, through the decoder's own conversion.
  const auto eulerRotate = [](float roll, float pitch, float yaw,
      const std::array<float, 3>& axis) {
    std::array<float, 4> rotation{};
    tf2::native::radianEulerToQuat(roll, pitch, yaw, rotation);
    return applyPoseMatrix(poseMatrixForRotation(rotation, std::array<float, 3>{{0.0f, 0.0f, 0.0f}}), axis);
  };
  const float halfPi = static_cast<float>(kPoseMathPi / 2.0);
  checkAxis("eulerYaw+90.x", std::array<float, 3>{{0.0f, 1.0f, 0.0f}},
    eulerRotate(0.0f, 0.0f, halfPi, xAxis), 1.0e-5);
  checkAxis("eulerYaw-90.x", std::array<float, 3>{{0.0f, -1.0f, 0.0f}},
    eulerRotate(0.0f, 0.0f, -halfPi, xAxis), 1.0e-5);
  checkAxis("eulerRoll+90.y", std::array<float, 3>{{0.0f, 0.0f, 1.0f}},
    eulerRotate(halfPi, 0.0f, 0.0f, yAxis), 1.0e-5);
  checkAxis("eulerRoll-90.y", std::array<float, 3>{{0.0f, 0.0f, -1.0f}},
    eulerRotate(-halfPi, 0.0f, 0.0f, yAxis), 1.0e-5);
  checkAxis("eulerPitch+90.z", std::array<float, 3>{{1.0f, 0.0f, 0.0f}},
    eulerRotate(0.0f, halfPi, 0.0f, zAxis), 1.0e-5);
  checkAxis("eulerPitch-90.z", std::array<float, 3>{{-1.0f, 0.0f, 0.0f}},
    eulerRotate(0.0f, -halfPi, 0.0f, zAxis), 1.0e-5);

  // parent x local: the child's position is rotated by the parent and then
  // translated by it, and the parent's rotation is inherited.
  {
    const std::vector<std::int32_t> parents{-1, 0};
    const std::vector<std::array<float, 3>> positions{
      std::array<float, 3>{{10.0f, 0.0f, 0.0f}}, std::array<float, 3>{{1.0f, 0.0f, 0.0f}}};
    const std::vector<std::array<float, 4>> rotations{quarterTurnZ, identity};
    std::vector<std::array<float, 12>> matrices;
    std::string reason;
    const bool composed = composeLocalToModelMatrices(parents, positions, rotations, matrices,
      reason);
    check("compose.accepts", 1.0, composed ? 1.0 : 0.0, 0.0);
    if (composed && matrices.size() == 2) {
      checkAxis("compose.childPos", std::array<float, 3>{{10.0f, 1.0f, 0.0f}},
        poseTranslation(matrices[1]), 1.0e-5);
      const std::array<float, 3> childOrigin = applyPoseMatrix(matrices[1], origin);
      const std::array<float, 3> childAxis = applyPoseMatrix(matrices[1], xAxis);
      checkAxis("compose.childRotX", std::array<float, 3>{{0.0f, 1.0f, 0.0f}},
        std::array<float, 3>{{childAxis[0] - childOrigin[0], childAxis[1] - childOrigin[1],
          childAxis[2] - childOrigin[2]}}, 1.0e-5);
    } else {
      std::printf("pose-math %-30s expected=%10.5f actual=%10.5f FAIL (%s)\n",
        "compose.childPos", 10.0, 0.0, reason.c_str());
      ++failures;
    }
  }

  // The product aligns b into a's hemisphere before multiplying: composing with b
  // and with -b must give the same rotation, and the angle must add up.
  {
    const std::array<float, 4> halfTurnZ{{0.0f, 0.0f, std::sin(static_cast<float>(kPoseMathPi / 8.0)),
      std::cos(static_cast<float>(kPoseMathPi / 8.0))}};
    const std::array<float, 4> negativeHalfZ{{0.0f, 0.0f, -halfTurnZ[2], -halfTurnZ[3]}};
    std::array<float, 4> productA{};
    std::array<float, 4> productB{};
    quaternionMult(quarterTurnZ, halfTurnZ, productA);
    quaternionMult(quarterTurnZ, negativeHalfZ, productB);
    // acos near 1 amplifies float noise, so this is a "same rotation" check,
    // not a bit-exactness check: 0.1 degrees is still far below one frame.
    check("quatMult.aligned", 0.0,
      static_cast<double>(poseAngleBetweenDegrees(productA, productB)), 0.1);
    check("quatMult.addsAngles", 135.0, static_cast<double>(poseAngleDegrees(productA)), 1.0e-3);
  }

  // QuaternionScale: identity at t=0, unchanged at t=1, half the angle at t=0.5,
  // and a rotation past 180 degrees keeps its hemisphere (w stays negative).
  {
    std::array<float, 4> scaled{};
    quaternionScale(quarterTurnZ, 1.0f, scaled);
    check("scale.t1.angle", 90.0, static_cast<double>(poseAngleDegrees(scaled)), 1.0e-3);
    quaternionScale(quarterTurnZ, 0.0f, scaled);
    check("scale.t0.angle", 0.0, static_cast<double>(poseAngleDegrees(scaled)), 1.0e-3);
    quaternionScale(quarterTurnZ, 0.5f, scaled);
    check("scale.t05.angle", 45.0, static_cast<double>(poseAngleDegrees(scaled)), 1.0e-3);
    const std::array<float, 4> pastHalf{{0.0f, 0.0f,
      std::sin(static_cast<float>(3.0 * kPoseMathPi / 4.0)),
      std::cos(static_cast<float>(3.0 * kPoseMathPi / 4.0))}};
    quaternionScale(pastHalf, 0.5f, scaled);
    // 270 degrees scaled by 0.5 is 135 degrees, and the angle stays continuous:
    // w comes back positive because cos(67.5 degrees) is positive. A |w|-based
    // implementation scales the folded 90 degrees instead and reports 45.
    check("scale.pastHalf.wPositive", 1.0, scaled[3] > 0.0f ? 1.0 : 0.0, 0.0);
    check("scale.pastHalf.angle", 135.0, static_cast<double>(poseAngleDegrees(scaled)), 1.0e-2);
  }

  // QuaternionSM / QuaternionMA: the two accumulate steps, component-wise.
  {
    const std::array<float, 4> p{{1.0f, 0.0f, 0.0f, 0.5f}};
    const std::array<float, 4> q{{0.0f, 1.0f, 0.0f, 0.25f}};
    std::array<float, 4> sum{};
    std::array<float, 4> accumulate{};
    quaternionSM(2.0f, p, q, sum);
    checkAxis("quatSM.xyz", std::array<float, 3>{{2.0f, 1.0f, 0.0f}},
      std::array<float, 3>{{sum[0], sum[1], sum[2]}}, 1.0e-6);
    check("quatSM.w", 1.25, static_cast<double>(sum[3]), 1.0e-6);
    quaternionMA(p, 2.0f, q, accumulate);
    checkAxis("quatMA.xyz", std::array<float, 3>{{1.0f, 2.0f, 0.0f}},
      std::array<float, 3>{{accumulate[0], accumulate[1], accumulate[2]}}, 1.0e-6);
    check("quatMA.w", 1.0, static_cast<double>(accumulate[3]), 1.0e-6);
  }

  // Normalize: a zero quaternion becomes identity instead of NaN.
  {
    std::array<float, 4> normalized{};
    const std::array<float, 4> zero{{0.0f, 0.0f, 0.0f, 0.0f}};
    const std::array<float, 4> longW{{0.0f, 0.0f, 0.0f, 3.0f}};
    quaternionNormalize(zero, normalized);
    check("normalize.zero.w", 1.0, static_cast<double>(normalized[3]), 0.0);
    quaternionNormalize(longW, normalized);
    check("normalize.unit.w", 1.0, static_cast<double>(normalized[3]), 1.0e-6);
    check("normalize.unit.length", 1.0,
      static_cast<double>(std::sqrt(normalized[0] * normalized[0] + normalized[1] * normalized[1]
        + normalized[2] * normalized[2] + normalized[3] * normalized[3])), 1.0e-6);
  }

  std::printf("pose-math-selftest failures=%d\n", failures);
  return failures == 0 ? 0 : 1;
}

int selfTest() {
  const bool poseMathOk = poseMathSelfTest() == 0;
  const auto directory = std::filesystem::temp_directory_path();
  const auto attachmentPath = directory / "tf2-model-pose-probe-attachment-invalid.mdl";
  const auto bodyPartPath = directory / "tf2-model-pose-probe-bodypart-invalid.mdl";
  const auto bonePath = directory / "tf2-model-pose-probe-bone-invalid.mdl";
  const auto sequencePath = directory / "tf2-model-pose-probe-sequence-invalid.mdl";
  std::vector<std::uint8_t> bytes(316, 0);
  writeAt<std::uint32_t>(bytes, 0, 0x54534449u);
  writeAt<std::uint32_t>(bytes, 4, 48u);
  writeAt<std::uint32_t>(bytes, 8, 1u);
  writeAt<std::uint32_t>(bytes, 76, 316u);
  // studiohdr_t words: 232/236 bodyparts, 240/244 attachments. These two
  // fixtures used to patch 240/244 for the *bodypart* table and 248/252 for the
  // *attachment* table, which is the pair the parser itself read -- so the
  // fixture agreed with the bug and stayed green while the attachment table
  // pointer was actually pointing into the node table. Patching the words the
  // parser is supposed to read is what makes this a test of the parser rather
  // than of the two mistakes cancelling out.
  writeAt<std::uint32_t>(bytes, 240, 1u);
  writeAt<std::uint32_t>(bytes, 244, 400u);
  { std::ofstream out(attachmentPath, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
  const auto attachmentInspection = tf2::native::ModelLoader::inspect(attachmentPath);
  const bool attachmentRejected = hasDiagnostic(attachmentInspection, "attachment table is outside");
  const bool attachmentPreflight = attachmentInspection.mdl.signatureValid
    && attachmentInspection.vvd.signatureValid;
  writeAt<std::uint32_t>(bytes, 240, 0u);
  writeAt<std::uint32_t>(bytes, 244, 0u);
  writeAt<std::uint32_t>(bytes, 232, 1u);
  writeAt<std::uint32_t>(bytes, 236, 400u);
  { std::ofstream out(bodyPartPath, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
  const auto bodyPartInspection = tf2::native::ModelLoader::inspect(bodyPartPath);
  const bool bodyPartRejected = hasDiagnostic(bodyPartInspection, "bodypart table is outside");
  const bool bodyPartPreflight = bodyPartInspection.mdl.signatureValid
    && bodyPartInspection.vvd.signatureValid;
  writeAt<std::uint32_t>(bytes, 232, 0u);
  writeAt<std::uint32_t>(bytes, 236, 0u);
  writeAt<std::uint32_t>(bytes, 156, 1u);
  writeAt<std::uint32_t>(bytes, 160, 400u);
  { std::ofstream out(bonePath, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
  const auto boneInspection = tf2::native::ModelLoader::inspect(bonePath);
  const bool boneRejected = hasDiagnostic(boneInspection, "bone table is outside");
  tf2::native::ModelMetadata mutatedMetadata;
  mutatedMetadata.boneCount = 1;
  mutatedMetadata.vertices.push_back(tf2::native::ModelVertex{});
  mutatedMetadata.vertices[0].boneCount = 1;
  mutatedMetadata.vertices[0].weights = {1.0f, 0.0f, 0.0f};
  mutatedMetadata.vertices[0].boneIndices = {1, 0, 0};
  mutatedMetadata.renderIndices.push_back(0);
  mutatedMetadata.indices.push_back(tf2::native::ModelIndexDescriptor{0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1});
  std::string mutationError;
  const bool bindPoseMutationRejected = !tf2::native::ModelLoader::buildBindPoseMesh(mutatedMetadata, 0, mutationError);
  tf2::native::ModelDrawVertex mutatedVertex{};
  mutatedVertex.boneCount = 1;
  mutatedVertex.weights = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
  mutatedVertex.boneIndices = {0, 0, 0};
  std::array<float, 3> mutatedPosition{};
  std::string mutatedSkinError;
  const bool cpuSkinWeightMutationRejected = !tf2::native::ModelLoader::cpuSkinVertexReference(
    mutatedMetadata, mutatedVertex, mutatedPosition, mutatedSkinError);
  writeAt<std::uint32_t>(bytes, 156, 0u);
  writeAt<std::uint32_t>(bytes, 160, 0u);
  writeAt<std::uint32_t>(bytes, 188, 1u);
  writeAt<std::uint32_t>(bytes, 192, 400u);
  { std::ofstream out(sequencePath, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
  const auto sequenceInspection = tf2::native::ModelLoader::inspect(sequencePath);
  const bool sequenceRejected = hasDiagnostic(sequenceInspection, "sequence table is outside");
  std::error_code ignored;
  std::filesystem::remove(attachmentPath, ignored);
  std::filesystem::remove(bodyPartPath, ignored);
  std::filesystem::remove(bonePath, ignored);
  std::filesystem::remove(sequencePath, ignored);
  std::cout << "{\"attachmentOutOfBoundsRejected\":" << (attachmentRejected ? "true" : "false")
    << ",\"bodyPartOutOfBoundsRejected\":" << (bodyPartRejected ? "true" : "false")
    << ",\"boneTableOutOfBoundsRejected\":" << (boneRejected ? "true" : "false")
    << ",\"bindPoseMutationRejected\":" << (bindPoseMutationRejected ? "true" : "false")
    << ",\"cpuSkinWeightMutationRejected\":" << (cpuSkinWeightMutationRejected ? "true" : "false")
    << ",\"sequenceTableOutOfBoundsRejected\":" << (sequenceRejected ? "true" : "false")
    << ",\"poseMathRejected\":" << (poseMathOk ? "false" : "true")
    << ",\"corruptPosePreflight\":" << ((!attachmentPreflight && !bodyPartPreflight) ? "false" : "true") << "}\n";
  return poseMathOk && attachmentRejected && bodyPartRejected && boneRejected
    && bindPoseMutationRejected && cpuSkinWeightMutationRejected && sequenceRejected
    && !attachmentPreflight && !bodyPartPreflight ? 0 : 1;
}
// T61.1 review 2, P1: the selector and the ranker must agree about ORDER.
//
// `chooseSequenceByNeedles` (the product's pick) walks the sequence table once,
// outer loop over sequences, so within a band the EARLIEST index wins.
// `rankSequenceCandidates` (the probe's fallback walk) exists so a caller can
// try poses in turn, and the first version nested the needle loop OUTSIDE the
// index: it put "the first sequence that matches needle 0" ahead of an earlier
// sequence that matches needle 1, so the probe could test -- and then report a
// pose for -- a sequence the product would never have chosen first.
//
// The tables below are synthetic on purpose. They are small enough to check by
// eye, and they are built so the two nestings DISAGREE: on real player tables
// the two orders happen to coincide, which is exactly why the defect survived
// a green gate. Each case names the rule it pins, and each rule is also the
// mechanism a pixel mutation targets (m8 = the mode argument, m9 = the
// leading-token preference), so a unit failure here says which rule broke
// before an 8-minute capture is spent finding out.
int helperSkinSelfTest() {
  using namespace tf2::native;
  AnimationBinding binding;
  binding.renderBones = binding.validBindBones = 2;
  const std::array<float, 12> identity{1,0,0,0, 0,1,0,0, 0,0,1,0};
  binding.poseToBone = {identity, identity};
  binding.poseToBone[1][3] = -1.0f;  // helper bind position is (1,0,0)
  binding.poseToBoneValid = {1, 1};
  binding.boneParent = {-1, 0};
  binding.animToModel = {0};  // only the parent has an animation channel
  binding.anims.loaded = true;
  binding.anims.bones.resize(1);
  binding.anims.animations.resize(1);
  binding.anims.animations[0].fps = 30.0f;
  binding.anims.animations[0].frameCount = 1;
  binding.anims.animations[0].animIndex = 200;
  binding.anims.sequences.resize(1);
  binding.anims.sequences[0].animDesc = 0;
  binding.anims.bytes.assign(204, 0);
  binding.anims.bytes[200] = 255;  // empty animation chain uses the bone's pose
  AnimationSampleRequest request;
  request.sequence = 0;
  const auto mapsPoint = [&](float expectedX, float expectedY) {
    const auto sample = buildAnimationSkinMatrices(&binding, request);
    if (sample.bindPose || sample.skinMatrices.size() != 2
        || sample.skinBones != 2 || sample.validBones != 2) return false;
    const auto& matrix = sample.skinMatrices[1];
    // The helper's bind-space vertex (1,0,0) must inherit its parent's pose.
    return std::fabs(matrix[0] + matrix[12] - expectedX) < 1.0e-5f
      && std::fabs(matrix[1] + matrix[13] - expectedY) < 1.0e-5f
      && std::fabs(matrix[2] + matrix[14]) < 1.0e-5f;
  };
  const bool bindControl = mapsPoint(1.0f, 0.0f);
  binding.anims.bones[0].position = {10.0f, 0.0f, 0.0f};
  const bool translation = mapsPoint(11.0f, 0.0f);
  const float halfSqrt = std::sqrt(0.5f);
  binding.anims.bones[0].rotation = {0.0f, 0.0f, halfSqrt, halfSqrt};
  const bool rotation = mapsPoint(10.0f, 1.0f);
  std::printf("helper-skin-selftest bindControl=%d translation=%d rotation=%d\n",
    bindControl ? 1 : 0, translation ? 1 : 0, rotation ? 1 : 0);
  return bindControl && translation && rotation ? 0 : 1;
}

int sequenceTransitionSelfTest() {
  using namespace tf2::native;
  AnimationBinding binding;
  binding.renderBones = binding.validBindBones = 1;
  binding.poseToBone = {{{1,0,0,0, 0,1,0,0, 0,0,1,0}}};
  binding.poseToBoneValid = {1};
  binding.boneParent = {-1};
  binding.animToModel = {0};
  constexpr std::int32_t count = 4;
  constexpr std::int32_t animTable = 408;
  constexpr std::int32_t seqTable = animTable + count * 100;
  constexpr std::int32_t cellTable = seqTable + count * 212;
  constexpr std::int32_t boneData = cellTable + count * 2;
  std::vector<std::uint8_t> bytes(boneData + count * 10);
  const auto put = [&bytes](std::size_t at, auto value) {
    std::memcpy(bytes.data() + at, &value, sizeof(value));
  };
  put(0, std::uint32_t{0x54534449});  // IDST
  put(4, std::uint32_t{48});
  put(76, static_cast<std::uint32_t>(bytes.size()));
  put(180, count);
  put(184, animTable);
  put(188, count);
  put(192, seqTable);
  const std::uint8_t halfPositions[] = {0, 0x49, 0x4d, 0x50};  // 0, 10, 20, 32
  for (std::int32_t i = 0; i < count; ++i) {
    const std::int32_t anim = animTable + i * 100;
    const std::int32_t sequence = seqTable + i * 212;
    const std::int32_t cell = cellTable + i * 2;
    const std::int32_t channel = boneData + i * 10;
    put(anim + 8, 30.0f);
    put(anim + 16, std::int32_t{1});
    put(anim + 56, channel - anim);
    put(sequence + 12, i == 3 ? kStudioSnapFlag : 0);
    put(sequence + 56, std::int32_t{1});
    put(sequence + 60, cell - sequence);
    put(sequence + 104, 0.2f);
    put(sequence + 108, 0.3f);
    put(cell, static_cast<std::int16_t>(i));
    bytes[channel + 1] = 0x01;  // STUDIO_ANIM_RAWPOS
    bytes[channel + 5] = halfPositions[i];
  }
  if (decodeAnimationModel(bytes.data(), bytes.size(), binding.anims) != AnimationStatus::Ok) {
    std::cout << binding.anims.reason << '\n';
    return 1;
  }
  binding.anims.bones.resize(1);
  AnimationSequenceTransition transition;
  const auto position = [&](std::int32_t sequence, double time, std::int32_t action = -1) {
    AnimationSampleRequest request;
    request.sequence = sequence;
    request.hasCycle = true;
    request.action.sequence = action;
    request.action.weight = 1.0f;
    const auto sample = buildAnimationSkinMatrices(&binding, request, &transition, time);
    return sample.bindPose ? -1.0f : sample.skinMatrices[0][12];
  };
  const float initial = position(0, 0.0);
  const float start = position(1, 0.01);
  const float quarter = position(1, 0.06);
  const float middle = position(1, 0.11);
  const float end = position(1, 0.211);
  const bool fades = initial == 0.0f && start == initial && quarter > start
    && middle > quarter && std::fabs(middle - 5.0f) < 0.001f && end == 10.0f;
  transition = {};
  position(0, 0.0);
  position(1, 0.01);
  const float firstFade = position(1, 0.11);
  const bool continuous = std::fabs(position(2, 0.11) - firstFade) < 0.001f;
  const bool snap = position(3, 0.12) == 32.0f && position(3, 0.13) == 32.0f;
  const bool rewind = position(1, 0.01) == 10.0f;
  transition = {};
  position(0, 0.0);
  const bool actionOnTop = position(1, 0.01, 3) == 32.0f
    && std::fabs(position(1, 0.11) - 5.0f) < 0.001f;

  transition = {};
  AnimationSampleRequest held;
  held.sequence = 0;
  held.hasCycle = true;
  held.weaponHandle = 2;
  held.blendLayerCount = 1;
  held.blendLayers[0] = {0, 0.0f, 1.0f};
  buildAnimationSkinMatrices(&binding, held, &transition, 0.0);
  held.weaponHandle = 3;
  held.blendLayers[0].sequence = 1;
  const auto switchStart = buildAnimationSkinMatrices(&binding, held, &transition, 0.01);
  const auto switchMiddle = buildAnimationSkinMatrices(&binding, held, &transition, 0.11);
  const auto switchEnd = buildAnimationSkinMatrices(&binding, held, &transition, 0.211);
  const bool weaponSwitch = switchStart.skinMatrices[0][12] == 0.0f
    && std::fabs(switchMiddle.skinMatrices[0][12] - 5.0f) < 0.001f
    && switchEnd.skinMatrices[0][12] == 10.0f;
  transition = {};
  held.blendLayers[0].sequence = 0;
  buildAnimationSkinMatrices(&binding, held, &transition, 0.0);
  held.blendLayers[0].sequence = 1;
  const auto layerStart = buildAnimationSkinMatrices(&binding, held, &transition, 0.01);
  const auto layerMiddle = buildAnimationSkinMatrices(&binding, held, &transition, 0.11);
  const bool layerSwitch = layerStart.skinMatrices[0][12] == 0.0f
    && std::fabs(layerMiddle.skinMatrices[0][12] - 5.0f) < 0.001f;
  std::printf("sequence-transition layerSwitch=%d\n", layerSwitch);

  // Animate the first clip's X translation over five frames.
  auto& model = binding.anims;
  model.bytes.resize(model.bytes.size() + 12);
  model.animations[0].frameCount = 5;
  model.bones[0].positionScale[0] = 1.0f;
  model.bytes[boneData + 1] = 0x04;  // STUDIO_ANIM_ANIMPOS
  const auto putChannel = [&](std::size_t offset, std::int16_t value) {
    std::memcpy(model.bytes.data() + boneData + offset, &value, sizeof(value));
  };
  putChannel(4, 6);
  putChannel(6, 0);
  putChannel(8, 0);
  model.bytes[boneData + 10] = 5;
  model.bytes[boneData + 11] = 5;
  for (std::int16_t frame = 0; frame < 5; ++frame) putChannel(12 + frame * 2, frame * 2);
  // The channel crosses other fixture records. Move them beyond the animated data.
  for (std::int32_t index = 1; index < count; ++index) {
    const auto oldChannel = boneData + index * 10;
    const auto newChannel = oldChannel + 12;
    std::memcpy(model.bytes.data() + newChannel, bytes.data() + oldChannel, 10);
    model.animations[index].animIndex += 12;
  }
  transition = {};
  AnimationSampleRequest outgoing;
  outgoing.sequence = 0;
  outgoing.hasCycle = true;
  outgoing.interpolateBaseCycle = true;
  outgoing.transitionCycleRate = 2.5f;
  outgoing.blendLayerCount = 1;
  outgoing.blendLayers[0] = {0, 0.0f, 1.0f};
  AnimationSampleRequest incoming;
  incoming.sequence = 1;
  incoming.hasCycle = true;
  buildAnimationSkinMatrices(&binding, outgoing, &transition, 0.0);
  buildAnimationSkinMatrices(&binding, incoming, &transition, 0.01);
  bool outgoingPhase = true;
  for (const double age : {0.0625, 0.125, 0.175}) {
    auto expectedOld = outgoing;
    expectedOld.cycle = expectedOld.blendLayers[0].cycle = static_cast<float>(age + 0.01) * 2.5f;
    const auto oldPose = buildAnimationSkinMatrices(&binding, expectedOld);
    const auto blended = buildAnimationSkinMatrices(&binding, incoming, &transition, 0.01 + age);
    if (oldPose.bindPose || blended.bindPose) {
      std::printf("outgoing bind pose old=%s current=%s\n",
        oldPose.reason.c_str(), blended.reason.c_str());
      outgoingPhase = false;
      break;
    }
    const float remaining = static_cast<float>(1.0 - age / 0.2);
    const float weight = remaining * remaining * (3.0f - 2.0f * remaining);
    const float expectedX = oldPose.skinMatrices[0][12] * weight + 10.0f * (1.0f - weight);
    std::printf("outgoing age=%.2f old=%.3f actual=%.3f expected=%.3f\n",
      age, oldPose.skinMatrices[0][12], blended.skinMatrices[0][12], expectedX);
    outgoingPhase &= std::fabs(blended.skinMatrices[0][12] - expectedX) < 0.001f;
  }
  incoming.action.sequence = 0;
  incoming.action.weight = 1.0f;
  incoming.action.cycle = 0.1f;
  incoming.action.interpolateCycle = true;
  const auto gesture = buildAnimationSkinMatrices(&binding, incoming);
  outgoing.blendLayerCount = 0;
  outgoing.cycle = 0.1f;
  outgoing.interpolateBaseCycle = true;
  const auto viewModel = buildAnimationSkinMatrices(&binding, outgoing);
  const bool smoothGesture = !gesture.bindPose && std::fabs(gesture.skinMatrices[0][12] - 1.0f) < 0.001f;
  const bool smoothViewModel = !viewModel.bindPose && std::fabs(viewModel.skinMatrices[0][12] - 1.0f) < 0.001f;
  model.sequences[1].flags |= kStudioDeltaFlag | kStudioPostFlag;
  incoming.jumpAction.sequence = 1;
  incoming.jumpAction.weight = 1.0f;
  incoming.action.weight = 0.5f;
  const auto jumpingAndAttacking = buildAnimationSkinMatrices(&binding, incoming);
  const bool jumpComposition = !jumpingAndAttacking.bindPose && jumpingAndAttacking.jumpActionApplied
    && jumpingAndAttacking.actionApplied
    && std::fabs(jumpingAndAttacking.skinMatrices[0][12] - 10.5f) < 0.001f;
  std::printf("jump-composition=%d\n", jumpComposition);
  std::printf("sequence-transition fades=%d interrupted=%d snap=%d rewind=%d actionOnTop=%d outgoingPhase=%d smoothGesture=%d smoothViewModel=%d weaponSwitch=%d\n",
    fades, continuous, snap, rewind, actionOnTop, outgoingPhase, smoothGesture, smoothViewModel, weaponSwitch);
  return fades && continuous && snap && rewind && actionOnTop && outgoingPhase
    && smoothGesture && smoothViewModel && weaponSwitch && layerSwitch && jumpComposition ? 0 : 1;
}

// T105-n17 Step 2/3: the grid sampler is arithmetic, so it can be pinned without a
// single game asset. A synthetic model states the two axes, the slot order and the
// cell order, and the checks below are exactly the rules the product depends on.
// The slot-swap case is the one a hardcoded column/row index passes on half the
// roster and fails on the other half, which is why real data alone cannot pin it.
int poseGridSelfTest() {
  using namespace tf2::native;
  AnimationModel skeleton;
  skeleton.loaded = true;
  skeleton.bones.resize(2);
  skeleton.bones[0].parent = -1;
  skeleton.bones[1].parent = 0;
  skeleton.animations.resize(16);
  for (auto& anim : skeleton.animations) {
    anim.fps = 30.0f;
    anim.frameCount = 2;
    anim.animIndex = 0;
  }
  const auto makeParam = [](const char* name, float start, float end) {
    AnimationPoseParam param;
    param.name = name;
    param.start = start;
    param.end = end;
    return param;
  };
  const auto makeGrid = [](std::array<std::int32_t, 2> groupSize,
                           std::array<std::int32_t, 2> slots,
                           std::array<float, 2> start,
                           std::array<float, 2> end,
                           std::vector<std::int16_t> cells) {
    AnimationBlendGrid grid;
    grid.valid = true;
    grid.groupSize = groupSize;
    grid.paramIndex = slots;
    grid.paramStart = start;
    grid.paramEnd = end;
    grid.cells = std::move(cells);
    return grid;
  };

  // A: 2x2 movement grid. Forward is move_x at slot 0, lateral move_y at slot 1.
  AnimationModel move;
  move.bones = skeleton.bones;
  move.animations = skeleton.animations;
  move.poseParameters = {makeParam("move_x", -45.0f, 45.0f), makeParam("move_y", -45.0f, 45.0f)};
  AnimationSequence moveSequence;
  moveSequence.label = "synthetic_move";
  moveSequence.grid = makeGrid({2, 2}, {0, 1}, {-45.0f, -45.0f}, {45.0f, 45.0f}, {0, 1, 2, 3});
  move.sequences = {moveSequence};
  AnimationPoseInput centred;
  centred.hasMove = true;
  centred.moveX = 0.0f;
  centred.moveY = 0.0f;
  PoseGridCoordinate centre;
  std::string reason;
  const bool centreOk = poseGridCoordinates(move, move.sequences[0], centred, centre, reason)
    && centre.index[0] == 0 && centre.index[1] == 0
    && std::fabs(centre.fraction[0] - 0.5f) < 1.0e-5f
    && std::fabs(centre.fraction[1] - 0.5f) < 1.0e-5f
    && std::fabs(centre.weight[0] - 0.25f) < 1.0e-5f
    && std::fabs(centre.weight[3] - 0.25f) < 1.0e-5f
    && centre.cell[0] == 0 && centre.cell[1] == 1 && centre.cell[2] == 2 && centre.cell[3] == 3
    && centre.role[0] == PoseGridAxisRole::MoveX && centre.role[1] == PoseGridAxisRole::MoveY;
  AnimationPoseInput farX = centred;
  farX.moveX = 100.0f;
  PoseGridCoordinate clamped;
  const bool clampOk = poseGridCoordinates(move, move.sequences[0], farX, clamped, reason)
    && clamped.clamped[0] && !clamped.clamped[1]
    && std::fabs(clamped.fraction[0] - 1.0f) < 1.0e-5f
    && clamped.weight[0] == 0.0f
    && std::fabs(clamped.weight[1] + clamped.weight[3] - 1.0f) < 1.0e-5f;

  // The same motion with the two slots swapped: the roles follow the pose
  // parameter NAME, not the slot index, so the reading must not move.
  AnimationModel swappedModel;
  swappedModel.bones = skeleton.bones;
  swappedModel.animations = skeleton.animations;
  swappedModel.poseParameters = {makeParam("move_y", -45.0f, 45.0f), makeParam("move_x", -45.0f, 45.0f)};
  AnimationSequence swappedSequence = moveSequence;
  swappedSequence.grid = makeGrid({2, 2}, {1, 0}, {-45.0f, -45.0f}, {45.0f, 45.0f}, {0, 1, 2, 3});
  swappedModel.sequences = {swappedSequence};
  AnimationPoseInput diagonal;
  diagonal.hasMove = true;
  diagonal.moveX = 10.0f;
  diagonal.moveY = 20.0f;
  PoseGridCoordinate direct;
  PoseGridCoordinate swapped;
  const bool directOk = poseGridCoordinates(move, move.sequences[0], diagonal, direct, reason);
  const bool swapOk = poseGridCoordinates(swappedModel, swappedModel.sequences[0], diagonal, swapped, reason);
  const bool swapTestOk = directOk && swapOk
    && direct.role[0] == PoseGridAxisRole::MoveX && swapped.role[0] == PoseGridAxisRole::MoveX
    && direct.role[1] == PoseGridAxisRole::MoveY && swapped.role[1] == PoseGridAxisRole::MoveY
    && direct.index[0] == swapped.index[0] && direct.index[1] == swapped.index[1]
    && std::fabs(direct.fraction[0] - swapped.fraction[0]) < 1.0e-6f
    && std::fabs(direct.fraction[1] - swapped.fraction[1]) < 1.0e-6f
    && direct.cell[0] == swapped.cell[0] && direct.cell[3] == swapped.cell[3];

  // B: 12-cell aim grid, 3 columns of body_yaw by 4 rows of body_pitch. The
  // centre cell is k = i1 * groupSize[0] + i0; Step 1 read it as 7 in real data.
  AnimationModel aim;
  aim.bones = skeleton.bones;
  aim.animations = skeleton.animations;
  aim.poseParameters = {makeParam("body_yaw", -45.0f, 45.0f), makeParam("body_pitch", -45.0f, 90.0f)};
  AnimationSequence aimSequence;
  aimSequence.label = "synthetic_aim";
  std::vector<std::int16_t> aimCells(12);
  for (std::size_t k = 0; k < aimCells.size(); ++k) aimCells[k] = static_cast<std::int16_t>(k);
  aimSequence.grid = makeGrid({3, 4}, {0, 1}, {-45.0f, -45.0f}, {45.0f, 90.0f}, aimCells);
  aim.sequences = {aimSequence};
  AnimationPoseInput middle;
  middle.hasAim = true;
  middle.aimYaw = 0.0f;
  middle.aimPitch = 45.0f;
  PoseGridCoordinate centreCell;
  const bool aimCentreOk = poseGridCoordinates(aim, aim.sequences[0], middle, centreCell, reason)
    && centreCell.index[0] == 1 && centreCell.index[1] == 2
    && centreCell.weight[0] == 1.0f && centreCell.cell[0] == 7;
  AnimationPoseInput corner;
  corner.hasAim = true;
  corner.aimYaw = 45.0f;
  corner.aimPitch = 90.0f;
  PoseGridCoordinate lastCell;
  const bool aimCornerOk = poseGridCoordinates(aim, aim.sequences[0], corner, lastCell, reason)
    && lastCell.weight[3] == 1.0f && lastCell.cell[3] == 11
    && std::fabs(lastCell.fraction[0] - 1.0f) < 1.0e-5f;

  // C: a grid axis this call cannot supply (the 17x1 r_handposes grid names
  // r_hand_grip) must be refused with a readable reason, not silently sampled
  // at its first cell.
  AnimationModel grip;
  grip.poseParameters = {makeParam("r_hand_grip", 0.0f, 16.0f)};
  AnimationSequence gripSequence;
  gripSequence.label = "synthetic_grip";
  gripSequence.grid = makeGrid({17, 1}, {0, -1}, {0.0f, 0.0f}, {16.0f, 0.0f},
    std::vector<std::int16_t>(17, 0));
  grip.sequences = {gripSequence};
  PoseGridCoordinate gripOut;
  std::string gripReason;
  const bool gripOk = !poseGridCoordinates(grip, grip.sequences[0], centred, gripOut, gripReason)
    && gripReason.find("cannot supply") != std::string::npos;

  // D: the per-bone gate. Bone 1 is absent from layer 1, so its value must be
  // layer 0 alone while bone 0 keeps the 50/50 mix.
  const auto makePose = [](const std::array<float, 3>& position) {
    AnimationLocalPose pose;
    pose.position = {position, position};
    pose.rotation = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    return pose;
  };
  std::vector<std::vector<std::uint8_t>> gates = {{1, 1}, {1, 0}};
  const std::vector<float> weights = {0.5f, 0.5f};
  AnimationLocalPose blended;
  std::size_t gatedBones = 0;
  std::size_t isolatedBones = 0;
  std::string blendReason;
  const bool gateOk = blendPoseLayers(
      {makePose({{1.0f, 0.0f, 0.0f}}), makePose({{0.0f, 1.0f, 0.0f}})},
      weights, &gates, blended, gatedBones, isolatedBones, blendReason)
    && std::fabs(blended.position[0][0] - 0.5f) < 1.0e-5f
    && std::fabs(blended.position[0][1] - 0.5f) < 1.0e-5f
    && std::fabs(blended.position[1][0] - 1.0f) < 1.0e-5f
    && std::fabs(blended.position[1][1]) < 1.0e-5f
    && gatedBones == 1 && isolatedBones == 0;
  AnimationWeightList table;
  table.readable = true;
  table.boneCount = 3;
  table.weights = {1.0f, 0.0f, 1.0f};
  const bool weightOk = poseWeightListGatesBone(table, 0)
    && !poseWeightListGatesBone(table, 1)
    && poseWeightListGatesBone(table, 2)
    && poseWeightListGatesBone(table, 3)
    && poseWeightListGatesBone(AnimationWeightList{}, 0);

  // E: a full sweep across the movement grid: exactly one valid cell set, four
  // non-negative weights that sum to 1, and no discontinuity in fraction.
  bool sweepOk = true;
  float previous = 0.0f;
  for (int step = 0; step <= 200 && sweepOk; ++step) {
    const float t = static_cast<float>(step) / 200.0f;
    AnimationPoseInput input;
    input.hasMove = true;
    input.moveX = -45.0f + 90.0f * t;
    input.moveY = 45.0f - 90.0f * t;
    PoseGridCoordinate coordinate;
    if (!poseGridCoordinates(move, move.sequences[0], input, coordinate, reason)) {
      sweepOk = false;
      break;
    }
    float sum = 0.0f;
    for (const float weight : coordinate.weight) {
      if (!(weight >= 0.0f)) sweepOk = false;
      sum += weight;
    }
    if (std::fabs(sum - 1.0f) > 1.0e-4f) sweepOk = false;
    if (coordinate.index[0] < 0 || coordinate.index[0] > 1
        || coordinate.index[1] < 0 || coordinate.index[1] > 1) sweepOk = false;
    if (step > 0 && std::fabs(coordinate.fraction[0] - previous) > 0.5f) sweepOk = false;
    previous = coordinate.fraction[0];
  }

  AnimationLocalPose base = makePose({{1.0f, 0.0f, 0.0f}});
  AnimationLocalPose delta = makePose({{2.0f, 4.0f, 0.0f}});
  const float halfTurn = 0.70710678118f;
  const float quarterTurn = 0.38268343236f;
  delta.rotation[0] = {0.0f, 0.0f, halfTurn, halfTurn};
  delta.rotation[1] = {0.0f, 0.0f, halfTurn, halfTurn};
  const std::vector<float> deltaWeights = {0.5f, 0.0f};
  const std::vector<std::uint8_t> deltaMask = {1, 1};
  const bool deltaApplyOk = applyAnimationDelta(base, delta, 1.0f, &deltaWeights,
      &deltaMask, false, reason)
    && std::fabs(base.position[0][0] - 2.0f) < 1.0e-5f
    && std::fabs(base.position[1][0] - 1.0f) < 1.0e-5f
    && std::fabs(base.rotation[0][2] - quarterTurn) < 1.0e-5f
    && std::fabs(base.rotation[1][2]) < 1.0e-5f;
  AnimationLocalPose preOrder = makePose({{0.0f, 0.0f, 0.0f}});
  AnimationLocalPose postOrder = preOrder;
  AnimationLocalPose aimDelta = makePose({{0.0f, 0.0f, 0.0f}});
  preOrder.rotation[0] = {halfTurn, 0.0f, 0.0f, halfTurn};
  postOrder.rotation[0] = preOrder.rotation[0];
  aimDelta.rotation[0] = {0.0f, halfTurn, 0.0f, halfTurn};
  const std::vector<std::uint8_t> oneBoneMask = {1};
  const bool preOrderOk = applyAnimationDelta(preOrder, aimDelta, 1.0f,
      nullptr, &oneBoneMask, false, reason);
  const bool postOrderOk = applyAnimationDelta(postOrder, aimDelta, 1.0f,
      nullptr, &oneBoneMask, true, reason);
  const bool postFlagOk = kStudioPostFlag == 0x0010 && (0x0080 & kStudioPostFlag) == 0;
  AnimationLocalPose overlayBase = makePose({{0.0f, 0.0f, 0.0f}});
  AnimationLocalPose overlay = makePose({{4.0f, 0.0f, 0.0f}});
  const std::vector<float> overlayWeights = {0.25f, 0.0f};
  const bool overlayApplyOk = applyAnimationOverlay(overlayBase, overlay, 1.0f,
      &overlayWeights, &deltaMask, reason)
    && std::fabs(overlayBase.position[0][0] - 1.0f) < 1.0e-5f
    && std::fabs(overlayBase.position[1][0]) < 1.0e-5f;

  AnimationModel playerSkeleton;
  playerSkeleton.bones.resize(6);
  const char* names[] = {"bip_pelvis", "bip_spine_0", "bip_hand_R", "bip_hip_L",
    "bip_foot_L", "weapon_bone"};
  const int parents[] = {-1, 0, 1, 0, 3, 2};
  for (std::size_t i = 0; i < playerSkeleton.bones.size(); ++i) {
    playerSkeleton.bones[i].name = names[i];
    playerSkeleton.bones[i].parent = parents[i];
  }
  std::vector<std::uint8_t> airMask{1, 1, 0, 1, 1, 1};
  maskPlayerUpperBodyAction(playerSkeleton, airMask);
  const bool airMaskOk = airMask == std::vector<std::uint8_t>{0, 1, 0, 0, 0, 1};
  const std::vector<std::string> airClips{"jump_start_PRIMARY", "a_jumpstart_MELEE",
    "jump_float_PRIMARY", "airwalk_MELEE", "jumpland_MELEE"};
  const auto meleeAir = choosePlayerAirSequences(airClips.size(), "melee",
    [&](std::size_t i) -> const std::string& { return airClips[i]; },
    [](std::size_t) { return 2; });
  const bool meleeAirOk = meleeAir.takeoff == 1 && meleeAir.airborne == 3 && meleeAir.landing == 4;
  std::printf("airborne-action-mask=%d\n", airMaskOk ? 1 : 0);
  std::printf("airborne-melee-family=%d\n", meleeAirOk ? 1 : 0);
  std::printf("posegrid-selftest centre=%d clamp=%d swap=%d aim12=%d grip=%d gate=%d weight=%d sweep=%d delta=%d overlay=%d postFlag=%d preOrder=%d postOrder=%d\n",
    centreOk ? 1 : 0, clampOk ? 1 : 0, swapTestOk ? 1 : 0,
    aimCentreOk && aimCornerOk ? 1 : 0, gripOk ? 1 : 0, gateOk ? 1 : 0,
    weightOk ? 1 : 0, sweepOk ? 1 : 0, deltaApplyOk ? 1 : 0, overlayApplyOk ? 1 : 0,
    postFlagOk ? 1 : 0, preOrderOk ? 1 : 0, postOrderOk ? 1 : 0);
  return centreOk && clampOk && swapTestOk && aimCentreOk && aimCornerOk && gripOk
    && gateOk && weightOk && sweepOk && deltaApplyOk && overlayApplyOk
    && postFlagOk && preOrderOk && postOrderOk && airMaskOk && meleeAirOk ? 0 : 1;
}

int matcherSelfTest() {
  using tf2::native::PlayerActionKind;
  const std::vector<std::string> swimClips{
    "AttackStand_PRIMARY", "AttackSwim_PRIMARY", "AttackSwim_PRIMARY_DEPLOYED",
    "AttackSwim_SECONDARY", "attackSwim_MELEE", "PRIMARY_swim_reload_start",
    "PRIMARY_swim_reload_loop", "PRIMARY_swim_reload_end", "ReloadSwim_SECONDARY",
    "Melee_Swim_Swing", "MELEE_ALLCLASS_swim_swing"};
  const auto swimLabel = [&](std::size_t i) -> const std::string& { return swimClips[i]; };
  const auto swimPick = [&](PlayerActionKind action, const std::string& family, bool deployed = false) {
    return tf2::native::choosePlayerSwimActionSequence(swimClips.size(), swimLabel,
      [](std::size_t) { return true; }, action, family, deployed);
  };
  if (swimPick(PlayerActionKind::AttackPrimary, "primary") != 1
      || swimPick(PlayerActionKind::AttackPrimary, "PRIMARY", true) != 2
      || swimPick(PlayerActionKind::AttackPrimary, "secondary", true) != 3
      || swimPick(PlayerActionKind::AttackMelee, "melee") != 4
      || swimPick(PlayerActionKind::AttackMelee, "melee_allclass") != 10
      || tf2::native::choosePlayerSwimActionSequence(swimClips.size(), swimLabel,
        [](std::size_t i) { return i != 4; }, PlayerActionKind::AttackMelee, "melee") != 9
      || swimPick(PlayerActionKind::ReloadStart, "primary") != 5
      || swimPick(PlayerActionKind::ReloadLoop, "primary") != 6
      || swimPick(PlayerActionKind::ReloadEnd, "primary") != 7
      || swimPick(PlayerActionKind::ReloadStart, "secondary") != 8
      || swimPick(PlayerActionKind::ReloadLoop, "secondary") != -1
      || swimPick(PlayerActionKind::AttackPrimary, "item2") != -1) {
    std::cerr << "swim gesture selection failed\n";
    return 1;
  }
  std::puts("swim gesture selection passed");
  const std::vector<std::string> medigunClips{"AttackStand_PRIMARY_Postfire",
    "AttackStand_SECONDARY_Prefire", "layer_AttackStand_SECONDARY_Postfire",
    "AttackCrouch_SECONDARY_Prefire", "AttackCrouch_SECONDARY_Postfire"};
  const auto medigunLabel = [&](std::size_t i) -> const std::string& { return medigunClips[i]; };
  const auto usable = [](std::size_t) { return true; };
  if (tf2::native::chooseMedigunGestureSequence(medigunClips.size(), medigunLabel, usable, false, false) != 1
      || tf2::native::chooseMedigunGestureSequence(medigunClips.size(), medigunLabel, usable, false, true) != 2
      || tf2::native::chooseMedigunGestureSequence(medigunClips.size(), medigunLabel, usable, true, false) != 3
      || tf2::native::chooseMedigunGestureSequence(medigunClips.size(), medigunLabel, usable, true, true) != 4
      || tf2::native::chooseMedigunGestureSequence(1, medigunLabel, usable, true, true) != -1) {
    std::cerr << "medigun gesture selection failed\n";
    return 1;
  }
  using tf2::native::SequenceMatchMode;
  const auto selectorFor = [](const std::vector<std::string>& labels,
                              const std::vector<std::int32_t>& frames,
                              SequenceMatchMode mode, std::string* chosen) {
    const auto labelAt = [&labels](std::size_t index) -> const std::string& {
      return labels[index];
    };
    const auto frameCountAt = [&frames](std::size_t index) -> std::int32_t {
      return frames[index];
    };
    return tf2::native::chooseSequenceByNeedles(labels.size(), labelAt, frameCountAt,
      tf2::native::kMovingNeedles, tf2::native::kMovingNeedleCount, mode, chosen);
  };
  const auto rankedFor = [](const std::vector<std::string>& labels, SequenceMatchMode mode) {
    const auto labelAt = [&labels](std::size_t index) -> const std::string& {
      return labels[index];
    };
    return tf2::native::rankSequenceCandidates(labels.size(), labelAt,
      tf2::native::kMovingNeedles, tf2::native::kMovingNeedleCount, mode);
  };

  // Case 1: the nesting. This table is built so the two nestings DISAGREE,
  // which is the only way the case can fail. Index 0 leads with `walk` and
  // index 3 leads with `run`, so a sequence-major ranker puts the EARLIER
  // sequence first -- 0 before 3 -- because the needle loop is inside the
  // index loop. A needle-major ranker walks `run` to exhaustion first and
  // returns 3 before 0. The selector is sequence-major, so it answers 0, and
  // the ranker's head must be that same 0: otherwise the probe would try, and
  // then report a pose for, a sequence the product never picks (review 2, P1).
  const std::vector<std::string> mixed = {
    "walk_SECONDARY",
    "layer_AttackStandMelee_runS_arms",
    "PRIMARY_airwalk_start",
    "run_SECONDARY",
    "layer_gesture_primary_help_runN_armL",
  };
  const std::vector<std::int32_t> frames = {2, 2, 2, 2, 2};
  const std::vector<std::size_t> ranked = rankedFor(mixed, SequenceMatchMode::WholeToken);
  const bool rankedIsSequenceMajor = ranked.size() == 4
    && ranked[0] == 0 && ranked[1] == 3 && ranked[2] == 1 && ranked[3] == 4;
  std::string chosenLabel;
  const std::int32_t chosen = selectorFor(mixed, frames, SequenceMatchMode::WholeToken, &chosenLabel);
  const bool selectorAgreesWithRankedHead = chosen == 0 && !ranked.empty()
    && ranked[0] == static_cast<std::size_t>(chosen);

  // Case 2: the whole-token boundary. `walk` must not match inside `airwalk`,
  // so in WholeToken mode the only candidate is the run cycle at index 1.
  const std::vector<std::string> airwalk = {"PRIMARY_airwalk_start", "run_SECONDARY"};
  const std::vector<std::int32_t> airwalkFrames = {2, 2};
  const std::int32_t wholeTokenPick = selectorFor(airwalk, airwalkFrames,
    SequenceMatchMode::WholeToken, &chosenLabel);
  const bool wholeTokenRejectsAirwalk = wholeTokenPick == 1;

  // Case 3: the same table in Substring mode picks the air-walk clip. This is
  // not a rule to preserve -- it is the defect m8 reintroduces at the call
  // site, asserted here so the unit test states the mechanism instead of
  // assuming it.
  const std::int32_t substringPick = selectorFor(airwalk, airwalkFrames,
    SequenceMatchMode::Substring, &chosenLabel);
  const bool substringModePicksAirwalk = substringPick == 0;

  // Case 4: the leading-token preference. Both labels carry the whole token
  // `run`; only index 1 carries it as its FIRST token, and that is the one the
  // product must animate. Without the preference (m9) the earlier index wins.
  const std::vector<std::string> leading = {
    "layer_AttackStandMelee_runS_arms", "run_SECONDARY"};
  const std::vector<std::int32_t> leadingFrames = {2, 2};
  const std::int32_t leadingPick = selectorFor(leading, leadingFrames,
    SequenceMatchMode::WholeToken, &chosenLabel);
  const bool leadingTokenBeatsArmLayer = leadingPick == 1;

  // Case 5: idle must select the generic stand cycle, not reload, attack,
  // taunt, or layer sequences that happen to contain an idle/stand token.
  const std::vector<std::string> idleTable = {
    "ReloadStand_PRIMARY", "AttackStand_PRIMARY", "taunt_highFiveStart_idle",
    "stand_PRIMARY"};
  const auto idleSelectorFor = [](const std::vector<std::string>& labels) -> std::int32_t {
    const auto labelAt = [&labels](std::size_t at) -> const std::string& {
      return labels[at];
    };
    const auto frameCountAt = [](std::size_t) -> std::int32_t { return 2; };
    std::string ignored;
    return tf2::native::chooseSequenceByNeedles(labels.size(), labelAt, frameCountAt,
      tf2::native::kIdleNeedles, tf2::native::kIdleNeedleCount,
      SequenceMatchMode::WholeToken, &ignored);
  };
  const std::int32_t idlePick = idleSelectorFor(idleTable);
  const bool genericIdleBeatsActions = idlePick == 3
    && tf2::native::sequenceLabelHasToken(idleTable[0], "stand");
  const bool oneShotReloadRejected = idleSelectorFor({"ReloadStand_PRIMARY", "stand_PRIMARY"}) == 1;

  const std::vector<std::string> actionLabels = {
    "AttackStand_PRIMARY", "ReloadStand_PRIMARY",
    "layer_reload_standing_arms_primary_start",
    "layer_reload_standing_arms_primary_loop",
    "layer_reload_standing_arms_primary_end"};
  const std::vector<std::int32_t> actionFrames = {12, 1, 8, 8, 8};
  const auto actionLabelAt = [&actionLabels](std::size_t index) -> const std::string& {
    return actionLabels[index];
  };
  const auto actionFrameAt = [&actionFrames](std::size_t index) -> std::int32_t {
    return actionFrames[index];
  };
  const auto actionUsableAt = [](std::size_t index) { return index != 1; };
  std::string actionLabel;
  const auto pickAction = [&](tf2::native::PlayerActionKind action) {
    return tf2::native::choosePlayerActionSequence(actionLabels.size(), actionLabelAt,
      actionFrameAt, action, actionUsableAt, &actionLabel);
  };
  const bool actionPicksOk = pickAction(tf2::native::PlayerActionKind::AttackPrimary) == 0
    && pickAction(tf2::native::PlayerActionKind::ReloadStart) == 2
    && pickAction(tf2::native::PlayerActionKind::ReloadLoop) == 3
    && pickAction(tf2::native::PlayerActionKind::ReloadEnd) == 4
    && tf2::native::kPlayerAnimEventAttackPrimary == 0
    && tf2::native::kPlayerAnimEventReload == 3
    && tf2::native::kPlayerAnimEventReloadLoop == 4
    && tf2::native::kPlayerAnimEventReloadEnd == 5;

  const std::vector<std::string> meleeLabels = {
    "AttackStand_PRIMARY", "MELEE_swing", "MELEE_crouch_swing",
    "layer_melee_swing", "layer_melee_swing_runS", "layer_melee_allclass_swing"};
  const std::vector<std::int32_t> meleeFrames = {34, 34, 34, 35, 35, 35};
  const auto meleeLabelAt = [&meleeLabels](std::size_t index) -> const std::string& {
    return meleeLabels[index];
  };
  const auto meleeFrameAt = [&meleeFrames](std::size_t index) -> std::int32_t {
    return meleeFrames[index];
  };
  std::string meleeLabel;
  const auto meleePick = [&](bool crouched, bool skipStaticClip = false) {
    const auto meleeActionUsableAt = [skipStaticClip](std::size_t index) {
      return !skipStaticClip || index != 1;
    };
    return tf2::native::choosePlayerActionSequence(meleeLabels.size(), meleeLabelAt,
      meleeFrameAt, tf2::native::PlayerActionKind::AttackMelee, meleeActionUsableAt,
      &meleeLabel, crouched);
  };
  const bool meleePicksOk = meleePick(false) == 1 && meleeLabel == "MELEE_swing"
    && meleePick(true) == 2 && meleeLabel == "MELEE_crouch_swing"
    && meleePick(false, true) == 3 && meleeLabel == "layer_melee_swing";

  const bool pass = rankedIsSequenceMajor && selectorAgreesWithRankedHead
    && wholeTokenRejectsAirwalk && substringModePicksAirwalk && leadingTokenBeatsArmLayer
    && genericIdleBeatsActions && oneShotReloadRejected && actionPicksOk && meleePicksOk;
  std::cout << "matchselftest ordered=" << (rankedIsSequenceMajor ? 1 : 0)
    << " head=" << (selectorAgreesWithRankedHead ? 1 : 0)
    << " boundary=" << (wholeTokenRejectsAirwalk ? 1 : 0)
    << " substringDefect=" << (substringModePicksAirwalk ? 1 : 0)
    << " leading=" << (leadingTokenBeatsArmLayer ? 1 : 0)
    << " genericIdle=" << (genericIdleBeatsActions ? 1 : 0)
    << " oneShot=" << (oneShotReloadRejected ? 1 : 0)
    << " actionPicks=" << (actionPicksOk ? 1 : 0)
    << " meleePicks=" << (meleePicksOk ? 1 : 0)
    << " ranked=";
  for (std::size_t index = 0; index < ranked.size(); ++index) {
    std::cout << (index == 0 ? "" : ",") << ranked[index];
  }
  std::cout << " chosen=" << chosen << " wholeTokenPick=" << wholeTokenPick
    << " substringPick=" << substringPick << " leadingPick=" << leadingPick << "\n";
  return pass ? 0 : 1;
}
// T61.1 review 2, P1: the id->colour mapping is a pure function with a hard
// ceiling, so it is tested as one. The product's refusal (exit 17) can only fire
// when more bodies are drawn than one red byte can name, and today the draw
// budget caps that at 96 -- so the refusal is unreachable from the scene and a
// scene-level test of it would be vacuous. What is testable, and what actually
// protects the reading, is that the ENCODER never maps two ids to one colour:
// that is asserted here, including the boundary at kEntityIdMax and the refusal
// past it.
int entityIdSelfTest() {
  using tf2::native::encodeEntityId;
  using tf2::native::kEntityIdMax;
  float color[4] = {-1.0f, -1.0f, -1.0f, -1.0f};

  // 1: id 1 is the smallest legal id and must round-trip to exactly 1/255.
  const bool oneAccepted = encodeEntityId(1, color)
    && color[0] == 1.0f / static_cast<float>(kEntityIdMax)
    && color[1] == 0.0f && color[2] == 0.0f && color[3] == 1.0f;

  // 2: the ceiling itself is legal and maps to exactly 1.0.
  const bool maxAccepted = encodeEntityId(kEntityIdMax, color) && color[0] == 1.0f;

  // 3: one past the ceiling is REFUSED and the colour is left untouched. A
  //    clamp would paint two bodies the same red, and the reader would decode
  //    one entity's pixels as the other's -- a reading that looks like a pass.
  float untouched[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
  const bool overRejected = !encodeEntityId(kEntityIdMax + 1, untouched)
    && untouched[0] == -1.0f && untouched[1] == -1.0f;

  // 4: id 0 and negatives are refused too; they are not 'the first body'.
  const bool zeroRejected = !encodeEntityId(0, untouched);
  const bool negativeRejected = !encodeEntityId(-3, untouched);

  // 5: the whole legal range is INJECTIVE once quantised to a byte. This is the
  //    property the diagnostic depends on: two ids, two colours, no exceptions.
  bool injective = true;
  std::vector<int> seen(static_cast<std::size_t>(kEntityIdMax) + 1, 0);
  for (int id = 1; id <= kEntityIdMax && injective; ++id) {
    float probe[4] = {};
    if (!encodeEntityId(id, probe)) { injective = false; break; }
    const int byte = static_cast<int>(probe[0] * 255.0f + 0.5f);
    if (byte < 1 || byte > kEntityIdMax || seen[static_cast<std::size_t>(byte)] != 0) {
      injective = false;
      break;
    }
    seen[static_cast<std::size_t>(byte)] = id;
  }

  const bool pass = oneAccepted && maxAccepted && overRejected && zeroRejected
    && negativeRejected && injective;
  std::cout << "entityidselftest one=" << (oneAccepted ? 1 : 0)
    << " max=" << (maxAccepted ? 1 : 0)
    << " over=" << (overRejected ? 1 : 0)
    << " zero=" << (zeroRejected ? 1 : 0)
    << " negative=" << (negativeRejected ? 1 : 0)
    << " injective=" << (injective ? 1 : 0)
    << " maxId=" << kEntityIdMax << "\n";
  return pass ? 0 : 1;
}

// ===========================================================================
// T61 -- THE PLAYER ANIMATION PROBE
//
// The product now drives a per-player animation clock from the demo's own
// ticks and the player's own speed. That chain has four links that can each
// be wrong on their own: the sequence table the product picks from, the pose
// the sampler returns for a cycle, the continuity of that pose from one tick
// to the next, and the clock arithmetic that produces the cycle. This mode
// prints one line per link so a gate can assert the product's own answers
// instead of a second implementation's.
//
// WHAT IS A READING AND WHAT IS A VERDICT. animtable/animpose/animcont/
// animrate/boundDiag are readings; the gate holds the thresholds. The mode
// exits non-zero only when a reading could not be produced at all (a missing
// model, a sequence that does not exist, a non-finite pose), because "the
// probe could not measure" must not look like "the measurement was bad".
// ===========================================================================

struct PlayerAnimationOptions {
  std::string tfRoot;
  std::string modelPath;
  std::string demoPath;
  std::vector<std::int32_t> ticks;
  std::int32_t sequence = -1;
  std::int32_t idleSequence = -1;
  std::int32_t movingSequence = -1;
  std::int32_t motionWindowStart = -1;
  std::int32_t motionWindowEnd = -1;
  bool dumpSequences = false;
  bool dumpBoneUsage = false;
  bool companionLoopTest = false;
};

int failPlayerAnimation(const std::string& reason, const std::string& detail) {
  std::cerr << "FAIL player-animation-test reason=" << reason;
  if (!detail.empty()) std::cerr << " detail=" << detail;
  std::cerr << "\n";
  return 2;
}

std::uint64_t poseChecksum(const std::vector<std::array<float, 16>>& matrices) {
  std::uint64_t hash = 1469598103934665603ull;
  for (const auto& matrix : matrices) {
    for (float value : matrix) {
      std::uint32_t bits = 0;
      if (value != 0.0f) std::memcpy(&bits, &value, sizeof(bits));
      hash ^= bits;
      hash *= 1099511628211ull;
    }
  }
  return hash;
}

float maxDeltaFromBind(const std::vector<std::array<float, 16>>& matrices) {
  float worst = 0.0f;
  for (const auto& matrix : matrices) {
    for (int column = 0; column < 4; ++column) {
      for (int row = 0; row < 4; ++row) {
        const float expected = row == column ? 1.0f : 0.0f;
        const float delta = std::fabs(matrix[column * 4 + row] - expected);
        if (delta > worst) worst = delta;
      }
    }
  }
  return worst;
}

float maxMatrixDelta(const std::vector<std::array<float, 16>>& first,
    const std::vector<std::array<float, 16>>& second) {
  float worst = 0.0f;
  for (std::size_t bone = 0; bone < first.size() && bone < second.size(); ++bone) {
    for (std::size_t element = 0; element < 16; ++element) {
      const float delta = std::fabs(first[bone][element] - second[bone][element]);
      if (delta > worst) worst = delta;
    }
  }
  return worst;
}

bool allFinite(const std::vector<std::array<float, 16>>& matrices) {
  for (const auto& matrix : matrices) {
    for (float value : matrix) if (!std::isfinite(value)) return false;
  }
  return true;
}

// The product's own selector, reached through the shared header. The probe must
// not carry a second copy of the candidate order: a review of the first draft of
// this change named that duplication (this file had the needle sweep at two
// places, each with its own needle list) and it is what would let the probe
// report a sequence the product would never play.
std::int32_t pickSequence(const tf2::native::AnimationModel& anims,
    const char* const* needles, std::size_t needleCount,
    tf2::native::SequenceMatchMode mode) {
  const auto labelAt = [&anims](std::size_t index) -> const std::string& {
    return anims.sequences[index].label;
  };
  const auto frameCountAt = [&anims](std::size_t index) -> std::int32_t {
    const std::int32_t descriptor = anims.sequences[index].animDesc;
    if (descriptor < 0 || static_cast<std::size_t>(descriptor) >= anims.animations.size()) {
      return 0;
    }
    return anims.animations[static_cast<std::size_t>(descriptor)].frameCount;
  };
  return tf2::native::chooseSequenceByNeedles(anims.sequences.size(), labelAt, frameCountAt,
    needles, needleCount, mode, nullptr);
}

std::int32_t animationFrameCount(const tf2::native::AnimationModel& anims, std::int32_t sequence) {
  if (sequence < 0 || static_cast<std::size_t>(sequence) >= anims.sequences.size()) return 0;
  const std::int32_t descriptor = anims.sequences[static_cast<std::size_t>(sequence)].animDesc;
  if (descriptor < 0 || static_cast<std::size_t>(descriptor) >= anims.animations.size()) return 0;
  return anims.animations[static_cast<std::size_t>(descriptor)].frameCount;
}

// T105-n17: the descriptor's fps. The idle cycle rate is derived from the
// clip's OWN duration (one section = one cycle, rate = fps / frameCount), so the
// probe has to read the same two numbers the product reads. 0 when unavailable.
float animationSequenceFps(const tf2::native::AnimationModel& anims, std::int32_t sequence) {
  if (sequence < 0 || static_cast<std::size_t>(sequence) >= anims.sequences.size()) return 0.0f;
  const std::int32_t descriptor = anims.sequences[static_cast<std::size_t>(sequence)].animDesc;
  if (descriptor < 0 || static_cast<std::size_t>(descriptor) >= anims.animations.size()) return 0.0f;
  return anims.animations[static_cast<std::size_t>(descriptor)].fps;
}

// A sequence the sampler actually moves through. The label-based pick can land
// on a single-frame aim pose (PRIMARY_aimmatrix_run carries frameCount=1), which
// is a valid sequence but cannot demonstrate a cycle: four quarter-cycle samples
// would all be the same frame. This walks candidates and keeps the first whose
// four quarter-cycle poses are pairwise different, preferring the product's own
// moving pick and then the walk/run family.
std::int32_t findAnimatingSequence(const tf2::native::AnimationBinding& binding,
    const tf2::native::AnimationModel& anims, std::int32_t preferred, std::string* label) {
  bool sawNonFinite = false;
  const auto quarterPosesDiffer = [&](std::int32_t sequence) {
    if (animationFrameCount(anims, sequence) < 4) return false;
    tf2::native::AnimationSampleRequest request;
    request.sequence = sequence;
    request.hasCycle = true;
    request.tickRate = 30.0f;
    std::vector<std::uint64_t> checksums;
    for (int quarter = 0; quarter < 4; ++quarter) {
      request.cycle = 0.25f * static_cast<float>(quarter);
      const tf2::native::AnimationSampleResult sample =
        tf2::native::buildAnimationSkinMatrices(&binding, request);
      if (sample.status != tf2::native::AnimationInputStatus::Ok || sample.bindPose
          || sample.skinMatrices.empty()) return false;
      if (!allFinite(sample.skinMatrices)) {
        sawNonFinite = true;
        return false;
      }
      checksums.push_back(poseChecksum(sample.skinMatrices));
    }
    for (std::size_t a = 0; a < checksums.size(); ++a) {
      for (std::size_t b = a + 1; b < checksums.size(); ++b) {
        if (checksums[a] == checksums[b]) return false;
      }
    }
    return true;
  };
  const auto trySequence = [&](std::int32_t sequence) {
    if (sequence < 0) return false;
    if (!quarterPosesDiffer(sequence)) return false;
    if (label != nullptr) *label = anims.sequences[static_cast<std::size_t>(sequence)].label;
    return true;
  };
  if (trySequence(preferred)) return preferred;
  // The same preference order the selector uses, from the same header: the
  // primary-token band first, then the whole-token band. This walk only exists
  // because this probe applies one more filter than the selector does -- a
  // candidate has to have four distinct quarter-cycle poses -- so it needs the
  // order, not just the winner.
  const auto labelAt = [&anims](std::size_t index) -> const std::string& {
    return anims.sequences[index].label;
  };
  for (const std::size_t index : tf2::native::rankSequenceCandidates(anims.sequences.size(),
      labelAt, tf2::native::kMovingNeedles, tf2::native::kMovingNeedleCount,
      tf2::native::SequenceMatchMode::WholeToken)) {
    if (trySequence(static_cast<std::int32_t>(index))) return static_cast<std::int32_t>(index);
  }
  for (std::size_t i = 0; i < anims.sequences.size(); ++i) {
    if (trySequence(static_cast<std::int32_t>(i))) return static_cast<std::int32_t>(i);
  }
  // -2 names the real cause: every candidate was rejected because a matrix
  // element was not finite, not because the poses were identical.
  return sawNonFinite ? -2 : -1;
}

// C needs a clip whose per-frame step is small compared with the skeleton, yet
// whose half-cycle swing is large enough that a cycle jumping by 0.5 (mutation
// m4) is unmistakably a jump. Both properties are measured, not estimated: a
// fast clip can move a matrix element by 72 units between two adjacent frames,
// and an average over a quarter cycle hides exactly that jump. Candidates are
// ranked by a sparse sweep of adjacent frame pairs and then validated on every
// frame pair the C sweep can land on (the first half of the clip).
std::int32_t findContinuitySequence(const tf2::native::AnimationBinding& binding,
    const tf2::native::AnimationModel& anims, float boundDiag, std::string* label,
    float* stepOut) {
  struct Candidate {
    std::int32_t sequence;
    std::string label;
    std::int32_t frames;
    float sparse;
    float half;
  };
  std::vector<Candidate> candidates;
  const auto sampleAt = [&](std::int32_t sequence, float cycle,
      std::vector<std::array<float, 16>>* out) {
    tf2::native::AnimationSampleRequest request;
    request.sequence = sequence;
    request.hasCycle = true;
    request.tickRate = 30.0f;
    request.cycle = cycle;
    const tf2::native::AnimationSampleResult sample =
      tf2::native::buildAnimationSkinMatrices(&binding, request);
    if (sample.status != tf2::native::AnimationInputStatus::Ok || sample.bindPose
        || sample.skinMatrices.empty() || !allFinite(sample.skinMatrices)) return false;
    *out = sample.skinMatrices;
    return true;
  };
  // A frame k is sampled at cycle (k + 0.5) / frames so floating point cannot
  // round the sample down onto frame k - 1.
  const auto frameCycle = [](std::int32_t frame, std::int32_t frames) {
    return (static_cast<float>(frame) + 0.5f) / static_cast<float>(frames);
  };
  for (std::size_t index = 0; index < anims.sequences.size(); ++index) {
    const std::int32_t sequence = static_cast<std::int32_t>(index);
    const std::int32_t frames = animationFrameCount(anims, sequence);
    if (frames < 8) continue;
    std::vector<std::array<float, 16>> zero, half;
    if (!sampleAt(sequence, 0.0f, &zero) || !sampleAt(sequence, 0.5f, &half)) continue;
    const float halfSwing = maxMatrixDelta(zero, half);
    if (!(halfSwing > boundDiag * 0.5f)) continue;
    const std::int32_t halfFrames = std::max<std::int32_t>(2, frames / 2);
    const std::int32_t stride = std::max<std::int32_t>(1, halfFrames / 12);
    float sparse = 0.0f;
    bool ok = true;
    for (std::int32_t frame = 0; frame + 1 < halfFrames && ok; frame += stride) {
      std::vector<std::array<float, 16>> a, b;
      if (!sampleAt(sequence, frameCycle(frame, frames), &a)
          || !sampleAt(sequence, frameCycle(frame + 1, frames), &b)) {
        ok = false;
        break;
      }
      sparse = std::max(sparse, maxMatrixDelta(a, b));
    }
    if (!ok) continue;
    candidates.push_back({sequence, anims.sequences[index].label, frames, sparse, halfSwing});
  }
  std::sort(candidates.begin(), candidates.end(),
    [](const Candidate& a, const Candidate& b) { return a.sparse < b.sparse; });
  for (std::size_t i = 0; i < candidates.size() && i < 5; ++i) {
    std::printf("contcand rank=%zu sequence=%d label=%s frames=%d sparseStep=%.6f halfSwing=%.6f\n",
      i, candidates[i].sequence, candidates[i].label.c_str(), candidates[i].frames,
      candidates[i].sparse, candidates[i].half);
  }
  // Validate with the exact sweep C runs. The sparse ranking can miss a single
  // frame jump, and the sampler's frame mapping is its own: only this sweep
  // measures the number the gate will assert on.
  // D-26: this probe deliberately keeps advanceAnimationClock as the
  // LEGACY-REFERENCE cursor. It tests pose continuity under an integral clock,
  // which is still the default (--tick-phase-pure OFF) product path; the
  // D-26 phase semantics are covered by phase-seek-check.sh, not here.
  const auto sweepMaxStep = [&](std::int32_t sequence, float* out) {
    tf2::native::AnimationClockState clock;
    tf2::native::AnimationSampleRequest request;
    request.sequence = sequence;
    request.hasCycle = true;
    request.tickRate = 60.0f;
    std::vector<std::array<float, 16>> previous;
    float worst = 0.0f;
    for (std::int32_t tick = 0; tick <= 60; ++tick) {
      const tf2::native::AnimationClockStep step =
        tf2::native::advanceAnimationClock(clock, tick, 60.0f, 125.0f);
      request.cycle = step.cycle;
      const tf2::native::AnimationSampleResult sample =
        tf2::native::buildAnimationSkinMatrices(&binding, request);
      if (sample.status != tf2::native::AnimationInputStatus::Ok || sample.bindPose
          || !allFinite(sample.skinMatrices)) return false;
      if (!previous.empty()) worst = std::max(worst, maxMatrixDelta(sample.skinMatrices, previous));
      previous = sample.skinMatrices;
    }
    *out = worst;
    return true;
  };
  const float limit = boundDiag * 0.25f;
  for (std::size_t i = 0; i < candidates.size() && i < 16; ++i) {
    float sweep = 0.0f;
    if (!sweepMaxStep(candidates[i].sequence, &sweep)) continue;
    if (!(sweep > 0.0f) || sweep > limit * 0.98f) continue;
    std::printf("contpick sequence=%d label=%s frames=%d sweepStep=%.6f limit=%.6f halfSwing=%.6f\n",
      candidates[i].sequence, candidates[i].label.c_str(), candidates[i].frames, sweep, limit,
      candidates[i].half);
    if (label != nullptr) *label = candidates[i].label;
    if (stepOut != nullptr) *stepOut = sweep;
    return candidates[i].sequence;
  }
  return -1;
}

std::string labelList(const tf2::native::AnimationModel& anims, std::size_t limit) {
  std::string out;
  const std::size_t count = std::min(limit, anims.sequences.size());
  for (std::size_t i = 0; i < count; ++i) {
    std::string label = anims.sequences[i].label;
    for (char& character : label) {
      if (character == '|' || std::isspace(static_cast<unsigned char>(character))) character = '_';
    }
    if (!out.empty()) out.push_back('|');
    out += label.empty() ? "-" : label;
  }
  if (anims.sequences.size() > count) out += "|...";
  return out;
}

// A deterministic tick script: half a second of a moving player, then half a
// second of a standing one. It is the shape the product sees -- speed from an
// origin delta -- without needing a recording, so the clock rule is asserted
// exactly and not through demo jitter.
void printSyntheticTicks() {
  tf2::native::AnimationClockState clock;
  std::size_t movingTicks = 0, movingAdvanced = 0, idleTicks = 0, idleAdvanced = 0;
  float maxMovingDelta = 0.0f, maxIdleDelta = 0.0f;
  for (std::int32_t tick = 0; tick <= 60; ++tick) {
    const float speed = tick <= 30 ? 300.0f : 0.0f;
    const auto step = tf2::native::advanceAnimationClock(clock, tick, 60.0f, speed);
    if (step.state == tf2::native::AnimationDriveState::Moving) {
      ++movingTicks;
      if (step.advanced) ++movingAdvanced;
      maxMovingDelta = std::max(maxMovingDelta, step.deltaCycle);
    } else {
      ++idleTicks;
      if (step.advanced) ++idleAdvanced;
      maxIdleDelta = std::max(maxIdleDelta, std::fabs(step.deltaCycle));
    }
    if (tick == 0 || tick == 10 || tick == 20 || tick == 30 || tick == 31
        || tick == 40 || tick == 50 || tick == 60) {
      std::printf("animtick mode=synthetic tick=%d speed=%.3f state=%s cycle=%.9f deltaCycle=%.9f advanced=%d\n",
        tick, speed, tf2::native::animationDriveStateName(step.state), step.cycle,
        step.deltaCycle, step.advanced ? 1 : 0);
    }
  }
  std::printf("animticks mode=synthetic ticks=61 movingTicks=%zu movingAdvanced=%zu idleTicks=%zu "
    "idleAdvanced=%zu maxMovingDelta=%.9f maxIdleDelta=%.9f\n",
    movingTicks, movingAdvanced, idleTicks, idleAdvanced, maxMovingDelta, maxIdleDelta);
}

// The same rule against a real recording: origins come from the entity history
// the product reads, speed is the distance between two consecutive sampled
// ticks times the tick rate, and one clock per player entity is advanced with
// it. A stale checkpoint repeats an origin, which reads as speed 0 and is a
// real idle tick -- the reading says how many of each were seen.
int printDemoTicks(const PlayerAnimationOptions& options) {
  using namespace tf2::native;
  if (options.motionWindowStart < 0 || options.motionWindowEnd <= options.motionWindowStart) {
    return failPlayerAnimation("motion-window-invalid", "expected --motion-window <first>,<last>");
  }
  DemoHeader header;
  if (!parseDemoHeaderFile(std::filesystem::path(options.demoPath), header)) {
    return failPlayerAnimation("demo-unreadable", options.demoPath);
  }
  DemoIndex index;
  if (!indexDemoFile(std::filesystem::path(options.demoPath), header, index)) {
    return failPlayerAnimation("demo-index-failed", options.demoPath);
  }
  DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  if (!scanKnownDemoMessages(std::filesystem::path(options.demoPath), index, summary)) {
    return failPlayerAnimation("demo-scan-failed", options.demoPath);
  }
  bool haveFirst = false;
  const std::int32_t firstTick = firstRecordedPacketTick(index, haveFirst);
  constexpr float kDemoTickRate = 66.6667f;

  const auto sampleOrigins = [&](std::int32_t relativeTick,
      std::unordered_map<std::uint16_t, std::array<float, 3>>& origins,
      std::unordered_map<std::uint16_t, float>& eyeYaws,
      std::int32_t& resolvedTick) -> bool {
    std::vector<EntityState> states;
    const auto resolution = resolveOverlaySnapshot(summary, firstTick + relativeTick, states);
    if (resolution.fidelity == OverlaySnapshotFidelity::Unavailable) return false;
    resolvedTick = resolution.resolvedTick;
    const auto samples = sampleOverlayEntities(states, summary.serverClassSchemas,
      summary.modelPrecache, OverlayEntityFilter::Players, nullptr, nullptr);
    for (const auto& sample : samples) {
      if (!sample.hasOrigin) continue;
      origins[sample.entityIndex] = {sample.origin[0], sample.origin[1], sample.origin[2]};
      // A11: m_angEyeAngles yaw is the eye side of the feet/aim comparison
      // ([S] multiplayer_animstate.cpp:1288, :1718). A row without angles still
      // contributes movement; it just cannot drive the yaw state machine.
      if (sample.hasAngles && std::isfinite(sample.angles[1])) {
        eyeYaws[sample.entityIndex] = sample.angles[1];
      }
    }
    return true;
  };

  std::unordered_map<std::uint16_t, std::array<float, 3>> previous;
  std::unordered_map<std::uint16_t, float> previousEyeYaws;
  std::int32_t previousResolved = 0;
  if (!sampleOrigins(options.motionWindowStart, previous, previousEyeYaws, previousResolved)) {
    return failPlayerAnimation("demo-window-unavailable",
      std::to_string(options.motionWindowStart));
  }
  std::unordered_map<std::uint16_t, AnimationClockState> clocks;
  std::size_t movingTicks = 0, movingAdvanced = 0, idleTicks = 0, idleAdvanced = 0;
  std::size_t transitions = 0, printed = 0, staleTicks = 0;
  float maxMovingDelta = 0.0f, maxIdleDelta = 0.0f;
  // A11: one feet-yaw state per entity, advanced once per resolved tick. The
  // counters are the readings the gate asserts on; the first lines name the
  // states so a failure says which one was missing.
  std::unordered_map<std::uint16_t, FootYawState> footStates;
  std::unordered_map<std::uint16_t, FootYawResult> footCache;
  std::size_t footMoving = 0, footStanding = 0, footClamped = 0, footNonZeroAim = 0;
  std::size_t footPrinted = 0, footRows = 0, eyeChangedRows = 0;
  float maxAbsAim = 0.0f, maxAbsPoseAim = 0.0f;
  bool footNonFinite = false;
  std::int32_t lastResolved = previousResolved;
  for (std::int32_t relative = options.motionWindowStart + 1;
       relative <= options.motionWindowEnd; ++relative) {
    std::unordered_map<std::uint16_t, std::array<float, 3>> current;
    std::unordered_map<std::uint16_t, float> currentEyeYaws;
    std::int32_t resolved = 0;
    if (!sampleOrigins(relative, current, currentEyeYaws, resolved)) continue;
    // The entity history answers most ticks from a retained checkpoint at or
    // before them (median gap ~822 ticks on bagel). A repeated answer is not a
    // tick the player stood still: it is the same snapshot read twice, so it
    // must not advance a clock and must not be counted as an idle tick.
    if (resolved == lastResolved) { ++staleTicks; continue; }
    lastResolved = resolved;
    for (const auto& [entity, origin] : current) {
      const auto previousIt = previous.find(entity);
      if (previousIt == previous.end()) continue;
      const float dx = origin[0] - previousIt->second[0];
      const float dy = origin[1] - previousIt->second[1];
      const float dz = origin[2] - previousIt->second[2];
      AnimationClockState& clock = clocks[entity];
      // The origins are separated by however many ticks the checkpoint
      // resolution skipped (median ~822), not by one tick, so the speed must
      // divide by that span: the product wiring does the same with
      // elapsedTicks from consecutive scene ticks.
      const float spanTicks = clock.hasPrevious
        ? static_cast<float>(resolved - clock.lastTick) : 1.0f;
      const float speed = std::sqrt(dx * dx + dy * dy + dz * dz) * kDemoTickRate
        / (spanTicks > 0.0f ? spanTicks : 1.0f);
      // A clock's first observation is a baseline: it advances nothing by
      // definition, so it is counted in the summary but never printed. Every
      // printed line therefore has a previous tick, and a printed Moving line
      // that did not advance (or an Idle line that did) is a real defect.
      const bool hadPrevious = clock.hasPrevious;
      const auto step = advanceAnimationClock(clock, resolved, kDemoTickRate, speed);
      ++transitions;
      if (step.state == AnimationDriveState::Moving) {
        ++movingTicks;
        if (step.advanced) ++movingAdvanced;
        maxMovingDelta = std::max(maxMovingDelta, step.deltaCycle);
      } else {
        ++idleTicks;
        if (step.advanced) ++idleAdvanced;
        maxIdleDelta = std::max(maxIdleDelta, std::fabs(step.deltaCycle));
      }
      if (printed < 8 && hadPrevious) {
        std::printf("animtick mode=demo tick=%d entity=%u speed=%.3f state=%s cycle=%.9f "
          "deltaCycle=%.9f advanced=%d\n", resolved, static_cast<unsigned>(entity), speed,
          animationDriveStateName(step.state), step.cycle, step.deltaCycle, step.advanced ? 1 : 0);
        ++printed;
      }
      // A11: the foot-orientation state machine on the SAME origin delta the
      // product uses. m_angEyeAngles is the eye side; the feet lag it only when
      // the body is not moving ([S] multiplayer_animstate.cpp:1662-1722).
      const auto eyeIt = currentEyeYaws.find(entity);
      if (eyeIt != currentEyeYaws.end()) {
        FootYawResult& cachedFoot = footCache[entity];
        const FootYawResult foot = advanceFootYaw(footStates[entity], resolved,
          kDemoTickRate, eyeIt->second, 0.0f, speed > 1.0f, false, &cachedFoot);
        ++footRows;
        const auto previousEye = previousEyeYaws.find(entity);
        if (previousEye != previousEyeYaws.end()
            && std::fabs(previousEye->second - eyeIt->second) > 1.0e-4f) {
          ++eyeChangedRows;
        }
        if (!std::isfinite(foot.currentFeetYaw) || !std::isfinite(foot.aimYaw)
            || !std::isfinite(foot.poseAimYaw)) {
          footNonFinite = true;
        }
        maxAbsAim = (std::max)(maxAbsAim, std::fabs(foot.aimYaw));
        maxAbsPoseAim = (std::max)(maxAbsPoseAim, std::fabs(foot.poseAimYaw));
        if (foot.phase == FootYawPhase::Moving) ++footMoving;
        else ++footStanding;
        if (foot.clamped) ++footClamped;
        if (std::fabs(foot.aimYaw) > 1.0e-3f) ++footNonZeroAim;
        if (footPrinted < 12) {
          std::printf("animfoot tick=%d entity=%u eye=%.3f feet=%.3f goal=%.3f aim=%.3f "
            "poseBodyYaw=%.3f phase=%s moving=%d clamped=%d\n",
            resolved, static_cast<unsigned>(entity), static_cast<double>(eyeIt->second),
            static_cast<double>(foot.currentFeetYaw), static_cast<double>(foot.goalFeetYaw),
            static_cast<double>(foot.aimYaw), static_cast<double>(foot.poseAimYaw),
            footYawPhaseName(foot.phase), speed > 1.0f ? 1 : 0, foot.clamped ? 1 : 0);
          ++footPrinted;
        }
      }
    }
    previous.swap(current);
    previousEyeYaws.swap(currentEyeYaws);
  }
  std::printf("animticks mode=demo window=%d,%d transitions=%zu entities=%zu movingTicks=%zu "
    "movingAdvanced=%zu idleTicks=%zu idleAdvanced=%zu staleTicks=%zu "
    "maxMovingDelta=%.9f maxIdleDelta=%.9f\n",
    options.motionWindowStart, options.motionWindowEnd, transitions, clocks.size(), movingTicks,
    movingAdvanced, idleTicks, idleAdvanced, staleTicks, maxMovingDelta, maxIdleDelta);
  // A11 readings. nonzeroAim > 0 is the reading B-1 needs: the old product pinned
  // pose.aimYaw at 0 in every default configuration, which this counter would
  // have reported as zero over a window that contains standing turns.
  std::printf("animfoots mode=demo window=%d,%d rows=%zu entities=%zu moving=%zu "
    "standing=%zu clamped=%zu nonzeroAim=%zu eyeChanges=%zu maxAbsAim=%.3f maxAbsPoseAim=%.3f "
    "nonFinite=%d printed=%zu\n",
    options.motionWindowStart, options.motionWindowEnd, footRows, footStates.size(),
    footMoving, footStanding, footClamped, footNonZeroAim, eyeChangedRows,
    static_cast<double>(maxAbsAim),
    static_cast<double>(maxAbsPoseAim), footNonFinite ? 1 : 0, footPrinted);
  if (transitions == 0) return failPlayerAnimation("demo-no-players", options.demoPath);
  if (movingTicks == 0) return failPlayerAnimation("demo-no-motion", options.demoPath);
  if (footRows == 0) return failPlayerAnimation("foot-no-rows", options.demoPath);
  if (footNonFinite) return failPlayerAnimation("foot-non-finite", options.demoPath);
  if (footMoving == 0) return failPlayerAnimation("foot-no-moving-state", options.demoPath);
  if (footStanding == 0) return failPlayerAnimation("foot-no-standing-state", options.demoPath);
  // footNonZeroAim is printed, not failed: this probe resolves entity-history
  // CHECKPOINTS, and a player eye yaw that changes between them is invisible
  // here (measured eyeChanges=0 on a window where the raw props turn 359.648 ->
  // 31.320). The per-tick product trace is where zero aim is asserted.
  return 0;
}

// Measurement, not an event-number assumption: this mode prints every cached
// CTEPlayerAnimEvent value before the runtime maps one to attack or flinch.
// The demo parser retains at most 16384 events; the summary says how many were
// observed, so a reader cannot mistake this window for the whole recording.
//
// Tick domains (D1): a temp entity inherits the svc_TickMsg network tick, i.e.
// absolute server space; a game event carries the entry tick of the cmd=2 packet
// that delivered it, i.e. playback space. The playback origin of a recording is
// its first cmd=2 entry tick and the server tick beside it is firstDataNetTick,
// so the offset is read per demo (never hard-coded). Both spaces are printed on
// every sample. Comparisons that do not convert are kept only as crossDomain*
// counters so the earlier cross-space coincidence stays visible instead of
// being deleted.
//
// The identity counters are derived, not protocol: player_death carries both the
// victim's userid and the victim's entindex, so that pair is the only
// userid->entindex map this tree can build without a userinfo decoder. Any
// hit/miss below therefore leans on that derivation.
int playerAnimationEventCensus(int argc, char** argv) {
  using namespace tf2::native;
  std::string demoPath;
  long followWindow = 5;
  long sampleLimit = 32;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--player-animation-event-census") continue;
    if (argument == "--demo" && i + 1 < argc) demoPath = argv[++i];
    else if (argument == "--follow-window" && i + 1 < argc) {
      followWindow = std::strtol(argv[++i], nullptr, 10);
    } else if (argument == "--sample-limit" && i + 1 < argc) {
      sampleLimit = std::strtol(argv[++i], nullptr, 10);
    } else return failPlayerAnimation("event-census-argument", argument);
  }
  if (demoPath.empty()) return failPlayerAnimation("demo-missing-argument", "");
  if (followWindow < 0 || followWindow > 200) {
    return failPlayerAnimation("event-census-window", std::to_string(followWindow));
  }
  if (sampleLimit < 0 || sampleLimit > 200000) {
    return failPlayerAnimation("event-census-sample-limit", std::to_string(sampleLimit));
  }
  DemoHeader header;
  if (!parseDemoHeaderFile(std::filesystem::path(demoPath), header)) {
    return failPlayerAnimation("demo-unreadable", demoPath);
  }
  DemoIndex index;
  if (!indexDemoFile(std::filesystem::path(demoPath), header, index)) {
    return failPlayerAnimation("demo-index-failed", demoPath);
  }
  DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  if (!scanKnownDemoMessages(std::filesystem::path(demoPath), index, summary)) {
    return failPlayerAnimation("demo-scan-failed", demoPath);
  }
  bool haveFirstRecorded = false;
  const std::int32_t firstRecorded = firstRecordedPacketTick(index, haveFirstRecorded);
  const std::int32_t serverOrigin = summary.firstDataNetTick;
  const bool haveTickDomain = haveFirstRecorded && serverOrigin >= 0;
  const std::int32_t serverMinusPlayback = haveTickDomain ? serverOrigin - firstRecorded : 0;
  std::printf("animEventTickDomain firstDataNetTick=%d firstRecordedPacketTick=%d "
    "hasFirstRecorded=%d hasFirstDataNetTick=%d serverMinusPlayback=%d\n",
    serverOrigin, firstRecorded, haveFirstRecorded ? 1 : 0, serverOrigin >= 0 ? 1 : 0,
    serverMinusPlayback);

  // D1b: the constant offset (firstDataNetTick - firstRecordedPacketTick) is a
  // reading, not a law. Where packets are dropped or the server tick is held the
  // playback tick of a packet is NOT serverTick - offset. The summary already
  // keeps the authoritative table packetServerTicks[row] = server tick in force
  // at playback row, and own[row] marks a row that really carried a packet, so
  // invert that table. The inverse is unique when no two recorded packets share
  // a server tick (serverTickStalls == 0).
  std::map<std::int32_t, std::int32_t> playbackByServerTick;
  std::size_t tickTableRows = 0, tickTableOwn = 0, tickTableAmbiguous = 0;
  for (std::size_t row = 0; row < summary.packetServerTicks.size(); ++row) {
    ++tickTableRows;
    if (row >= summary.packetServerTickOwn.size() || summary.packetServerTickOwn[row] == 0) continue;
    ++tickTableOwn;
    const std::int32_t serverTick = summary.packetServerTicks[row];
    if (serverTick < 0) continue;
    const auto inserted = playbackByServerTick.emplace(serverTick, static_cast<std::int32_t>(row));
    if (!inserted.second) ++tickTableAmbiguous;
  }

  struct AnimSample {
    std::int32_t serverTick;
    std::int32_t playbackTick;
    std::int32_t exactPlaybackTick;
    bool exactTickMapped;
    std::int64_t player;
    std::uint32_t entity;
    std::uint32_t handleIndex;
    std::uint32_t serial;
  };
  std::map<std::int64_t, std::vector<AnimSample>> samplesByValue;
  std::size_t printed = 0;
  std::size_t exactMapped = 0, exactUnmapped = 0, derivedMismatch = 0;
  std::int64_t derivedDiffSum = 0;
  std::int32_t derivedDiffMax = 0;
  std::size_t handleNonNegative = 0, idxInRange = 0, idxZero = 0;
  std::size_t serialConflicts = 0;
  std::map<std::uint32_t, std::uint32_t> serialByEntity;
  std::map<std::uint32_t, std::size_t> entityTotals;
  for (const auto& event : summary.tempEntityEvents) {
    if (event.className != "CTEPlayerAnimEvent" || !event.hasPlayer || !event.hasEvent) continue;
    const std::uint32_t entity = static_cast<std::uint32_t>(
      static_cast<std::uint32_t>(event.player) & 0x7ffu);
    const std::uint64_t raw = event.player >= 0
      ? static_cast<std::uint64_t>(event.player) : 0;
    const std::uint32_t handleIndex = static_cast<std::uint32_t>(raw % 2048u);
    const std::uint32_t serial = static_cast<std::uint32_t>(raw / 2048u);
    const std::int32_t playbackTick = event.tick - serverMinusPlayback;
    const auto exactIt = playbackByServerTick.find(event.tick);
    const bool exactTickMapped = exactIt != playbackByServerTick.end();
    // packetServerTicks[i] is the server tick of the packet recorded at entry
    // tick firstDataEntryTick + i (native/include/demo_header.h:553-554). The row
    // is NOT the entry tick: on these demos firstDataEntryTick is 1, so the row is
    // one behind, and returning the row shifted every sample by exactly one tick
    // (recon4: derivedDiffMean=1.00 on snakewater/upward, exactHurt 4.6%). The
    // game event stream is in entry-tick space, so convert back explicitly.
    const std::int32_t exactPlaybackTick = exactTickMapped
      ? exactIt->second + summary.firstDataEntryTick : -1;
    if (exactTickMapped) {
      ++exactMapped;
      const std::int32_t diff = exactPlaybackTick - playbackTick;
      if (diff != 0) ++derivedMismatch;
      const std::int32_t magnitude = diff < 0 ? -diff : diff;
      derivedDiffSum += magnitude;
      if (magnitude > derivedDiffMax) derivedDiffMax = magnitude;
    } else {
      ++exactUnmapped;
    }
    if (event.player >= 0) {
      ++handleNonNegative;
      const auto inserted = serialByEntity.emplace(entity, serial);
      if (!inserted.second && inserted.first->second != serial) ++serialConflicts;
    }
    if (entity >= 1 && entity <= 2047) ++idxInRange;
    if (entity == 0) ++idxZero;
    ++entityTotals[entity];
    samplesByValue[event.event].push_back({event.tick, playbackTick, exactPlaybackTick,
      exactTickMapped, event.player, entity, handleIndex, serial});
    if (printed < static_cast<std::size_t>(sampleLimit)) {
      std::printf("animEventSample event=%lld serverTick=%d playbackTick=%d "
        "exactPlaybackTick=%d exactMapped=%d player=%lld "
        "entity=%llu handleIndex=%llu serial=%llu\n",
        static_cast<long long>(event.event), event.tick, playbackTick, exactPlaybackTick,
        exactTickMapped ? 1 : 0, static_cast<long long>(event.player),
        static_cast<unsigned long long>(entity),
        static_cast<unsigned long long>(handleIndex),
        static_cast<unsigned long long>(serial));
      ++printed;
    }
  }
  std::printf("animEventTickMap samples=%zu mapped=%zu unmapped=%zu tableRows=%zu tableOwn=%zu "
    "tableAmbiguous=%zu derivedMismatch=%zu derivedDiffMean=%.2f derivedDiffMax=%d "
    "serverTickHeld=%zu serverTickGaps=%zu serverTickStalls=%zu firstOwnNetTick=%d firstDataEntryTick=%d\n",
    exactMapped + exactUnmapped, exactMapped, exactUnmapped, tickTableRows, tickTableOwn,
    tickTableAmbiguous, derivedMismatch,
    exactMapped > 0 ? static_cast<double>(derivedDiffSum) / static_cast<double>(exactMapped) : 0.0,
    derivedDiffMax, summary.serverTickHeldCount, summary.serverTickGaps,
    summary.serverTickStalls, summary.firstDataPacketOwnNetTick, summary.firstDataEntryTick);

  std::size_t total = 0;
  for (const auto& [event, count] : samplesByValue) {
    total += count.size();
    std::printf("animEvent event=%lld count=%zu\n", static_cast<long long>(event), count.size());
  }

  // Correlation, not an enum guess. Every value above is still just a number;
  // the game event stream is the server's own record of what happened, so a
  // value can be tied to that record instead of to a header this tree does not
  // carry. The comparison uses the converted ticks only (see D1 note above).
  std::map<std::string, std::size_t> gameCounts;
  std::map<std::int32_t, std::size_t> deathAtPlaybackTick;
  std::map<std::int32_t, std::size_t> hurtAtPlaybackTick;
  std::map<std::int32_t, std::size_t> deathAtServerTick;
  std::map<std::int32_t, std::size_t> hurtAtServerTick;
  std::map<std::int32_t, std::vector<std::size_t>> eventsByTick;
  std::map<std::string, std::size_t> deathUserids;
  std::map<std::string, std::uint32_t> entindexByUserid;
  std::size_t identityPairs = 0, identityConflicts = 0;
  const auto fieldOf = [](const DemoGameEvent& event, const char* key, std::string& value) -> bool {
    for (const auto& field : event.fields) {
      if (field.first == key) { value = field.second; return true; }
    }
    return false;
  };
  const auto fieldUint = [&fieldOf](const DemoGameEvent& event, const char* key,
                                    std::uint32_t& value) -> bool {
    std::string text;
    if (!fieldOf(event, key, text) || text.empty()) return false;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0') return false;
    value = static_cast<std::uint32_t>(parsed);
    return true;
  };
  std::int32_t minGameTick = 0, maxGameTick = 0;
  bool haveGameTick = false;
  std::size_t deathSamples = 0, hurtSamples = 0;
  for (std::size_t i = 0; i < summary.gameEvents.size(); ++i) {
    const auto& event = summary.gameEvents[i];
    ++gameCounts[event.name];
    eventsByTick[event.tick].push_back(i);
    if (!haveGameTick || event.tick < minGameTick) minGameTick = event.tick;
    if (!haveGameTick || event.tick > maxGameTick) maxGameTick = event.tick;
    haveGameTick = true;
    if (event.name == "player_death") {
      ++deathAtPlaybackTick[event.tick];
      ++deathAtServerTick[event.tick + serverMinusPlayback];
      std::string victim, victimEntindex;
      if (fieldOf(event, "userid", victim)) ++deathUserids[victim];
      if (fieldOf(event, "userid", victim) && fieldOf(event, "victim_entindex", victimEntindex)) {
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(victimEntindex.c_str(), &end, 10);
        if (end != nullptr && *end == '\0') {
          const auto inserted = entindexByUserid.emplace(victim, static_cast<std::uint32_t>(parsed));
          if (!inserted.second && inserted.first->second != static_cast<std::uint32_t>(parsed)) {
            ++identityConflicts;
          } else if (inserted.second) {
            ++identityPairs;
          }
        }
      }
      if (deathSamples < 6) {
        ++deathSamples;
        std::printf("gameSample name=player_death tick=%d", event.tick);
        for (const auto& field : event.fields) {
          std::printf(" %s=%s", field.first.c_str(), field.second.c_str());
        }
        std::printf("\n");
      }
    } else if (event.name == "player_hurt") {
      ++hurtAtPlaybackTick[event.tick];
      ++hurtAtServerTick[event.tick + serverMinusPlayback];
      if (hurtSamples < 6) {
        ++hurtSamples;
        std::printf("gameSample name=player_hurt tick=%d", event.tick);
        for (const auto& field : event.fields) {
          std::printf(" %s=%s", field.first.c_str(), field.second.c_str());
        }
        std::printf("\n");
      }
    }
  }
  for (const auto& [name, count] : gameCounts) {
    std::printf("gameEvent name=%s count=%zu\n", name.c_str(), count);
  }
  std::printf("gameEventDeathUserids distinct=%zu\n", deathUserids.size());
  for (const auto& [userid, count] : deathUserids) {
    std::printf("gameEventDeathUserid userid=%s count=%zu\n", userid.c_str(), count);
  }
  const std::int32_t gameTickSpan = haveGameTick ? (maxGameTick - minGameTick + 1) : 1;
  for (const auto& [name, count] : gameCounts) {
    const double perTick = gameTickSpan > 0
      ? static_cast<double>(count) / static_cast<double>(gameTickSpan) : 0.0;
    std::printf("gameEventBaseline name=%s count=%zu tickMin=%d tickMax=%d perTick=%.5f\n",
      name.c_str(), count, minGameTick, maxGameTick, perTick);
  }

  std::size_t hurtTotal = 0, deathTotal = 0, hurtVictimHit = 0, hurtAttackerHit = 0;
  std::size_t hurtUnmapped = 0, deathEntindexHit = 0, deathEntindexMiss = 0;
  const double baselineHurt = gameTickSpan > 0
    ? static_cast<double>(gameCounts["player_hurt"]) / static_cast<double>(gameTickSpan) : 0.0;
  const double baselineDeath = gameTickSpan > 0
    ? static_cast<double>(gameCounts["player_death"]) / static_cast<double>(gameTickSpan) : 0.0;
  for (const auto& [value, samples] : samplesByValue) {
    std::size_t exactDeath = 0, nearDeath = 0, exactHurt = 0, nearHurt = 0;
    std::size_t crossDeath = 0, crossHurt = 0, valueIdxInRange = 0;
    std::size_t valueHurt = 0, valueDeath = 0, valueHurtVictim = 0, valueHurtAttacker = 0;
    std::size_t valueHurtUnmapped = 0, valueDeathHit = 0, valueDeathMiss = 0;
    std::map<std::uint32_t, std::size_t> entities;
    std::map<std::string, std::size_t> followNames;
    std::map<std::string, std::size_t> hurtWeapons;
    std::map<std::string, std::size_t> deathWeapons;
    for (const auto& sample : samples) {
      const std::int32_t tick = sample.playbackTick;
      const bool deathExact = deathAtPlaybackTick.count(tick) != 0;
      const bool hurtExact = hurtAtPlaybackTick.count(tick) != 0;
      if (deathExact) ++exactDeath;
      if (hurtExact) ++exactHurt;
      if (deathAtPlaybackTick.count(tick - 1) || deathAtPlaybackTick.count(tick + 1)) ++nearDeath;
      if (hurtAtPlaybackTick.count(tick - 1) || hurtAtPlaybackTick.count(tick + 1)) ++nearHurt;
      if (deathAtServerTick.count(sample.serverTick)) ++crossDeath;
      if (hurtAtServerTick.count(sample.serverTick)) ++crossHurt;
      if (sample.entity >= 1 && sample.entity <= 2047) ++valueIdxInRange;
      ++entities[sample.entity];
      for (std::int32_t follow = tick; follow <= tick + static_cast<std::int32_t>(followWindow);
           ++follow) {
        const auto found = eventsByTick.find(follow);
        if (found == eventsByTick.end()) continue;
        for (const std::size_t eventIndex : found->second) {
          const auto& event = summary.gameEvents[eventIndex];
          ++followNames[event.name];
          if (event.name == "player_hurt") {
            ++valueHurt;
            ++hurtTotal;
            std::string victim, attacker;
            const bool hasVictim = fieldOf(event, "userid", victim);
            // Read for the entindex lookup below; only the victim's presence is a
            // reading of its own (N23: this result had no use).
            fieldOf(event, "attacker", attacker);
            const auto victimIt = hasVictim ? entindexByUserid.find(victim) : entindexByUserid.end();
            const auto attackerIt = entindexByUserid.find(attacker);
            if (victimIt != entindexByUserid.end() && victimIt->second == sample.entity) {
              ++valueHurtVictim;
              ++hurtVictimHit;
            }
            if (attackerIt != entindexByUserid.end() && attackerIt->second == sample.entity) {
              ++valueHurtAttacker;
              ++hurtAttackerHit;
            }
            if (victimIt == entindexByUserid.end() && attackerIt == entindexByUserid.end()) {
              ++valueHurtUnmapped;
              ++hurtUnmapped;
            }
            std::string weapon;
            if (fieldOf(event, "weaponid", weapon)) ++hurtWeapons[weapon];
          } else if (event.name == "player_death") {
            ++valueDeath;
            ++deathTotal;
            std::uint32_t victimEntindex = 0;
            if (fieldUint(event, "victim_entindex", victimEntindex)) {
              if (victimEntindex == sample.entity) {
                ++valueDeathHit;
                ++deathEntindexHit;
              } else {
                ++valueDeathMiss;
                ++deathEntindexMiss;
              }
            }
            std::string weapon;
            if (fieldOf(event, "weapon", weapon)) ++deathWeapons[weapon];
          }
        }
      }
    }
    // Same comparison again, but on exactPlaybackTick (D1b). This is the only
    // version whose tick is the packet's own playback row instead of a constant
    // offset; on demos where the offset table slides, derived and exact disagree
    // and only this one can be read as a same-instant comparison.
    std::size_t valueExactMapped = 0, valueExactHurt = 0, valueExactDeath = 0;
    std::size_t valueExactVictim = 0, valueExactAttacker = 0;
    for (const auto& sample : samples) {
      if (!sample.exactTickMapped) continue;
      ++valueExactMapped;
      const std::int32_t tick = sample.exactPlaybackTick;
      if (deathAtPlaybackTick.count(tick) != 0) ++valueExactDeath;
      if (hurtAtPlaybackTick.count(tick) != 0) ++valueExactHurt;
      for (std::int32_t follow = tick; follow <= tick + static_cast<std::int32_t>(followWindow);
           ++follow) {
        const auto found = eventsByTick.find(follow);
        if (found == eventsByTick.end()) continue;
        for (const std::size_t eventIndex : found->second) {
          const auto& event = summary.gameEvents[eventIndex];
          if (event.name != "player_hurt") continue;
          std::string victim, attacker;
          const auto victimIt = fieldOf(event, "userid", victim)
            ? entindexByUserid.find(victim) : entindexByUserid.end();
          const auto attackerIt = fieldOf(event, "attacker", attacker)
            ? entindexByUserid.find(attacker) : entindexByUserid.end();
          if (victimIt != entindexByUserid.end() && victimIt->second == sample.entity) {
            ++valueExactVictim;
          }
          if (attackerIt != entindexByUserid.end() && attackerIt->second == sample.entity) {
            ++valueExactAttacker;
          }
        }
      }
    }
    std::printf("animEventExactFollow event=%lld n=%zu mapped=%zu exactHurt=%zu exactDeath=%zu "
      "hurtVictimHit=%zu hurtAttackerHit=%zu\n",
      static_cast<long long>(value), samples.size(), valueExactMapped, valueExactHurt,
      valueExactDeath, valueExactVictim, valueExactAttacker);
    std::printf("animEventCorr event=%lld n=%zu distinctEntities=%zu idxInRange=%zu "
      "exactDeath=%zu nearDeath=%zu exactHurt=%zu nearHurt=%zu crossDomainExactDeath=%zu "
      "crossDomainExactHurt=%zu\n",
      static_cast<long long>(value), samples.size(), entities.size(), valueIdxInRange,
      exactDeath, nearDeath, exactHurt, nearHurt, crossDeath, crossHurt);
    std::printf("animEventFollow event=%lld window=%ld hurt=%zu death=%zu hurtVictimHit=%zu "
      "hurtAttackerHit=%zu hurtUnmapped=%zu deathEntindexHit=%zu deathEntindexMiss=%zu\n",
      static_cast<long long>(value), followWindow, valueHurt, valueDeath, valueHurtVictim,
      valueHurtAttacker, valueHurtUnmapped, valueDeathHit, valueDeathMiss);
    const double windowTicks = static_cast<double>(samples.size())
      * static_cast<double>(followWindow + 1);
    const double hurtPerTick = windowTicks > 0
      ? static_cast<double>(valueHurt) / windowTicks : 0.0;
    const double deathPerTick = windowTicks > 0
      ? static_cast<double>(valueDeath) / windowTicks : 0.0;
    std::printf("animEventFollowRate event=%lld windowTicks=%.0f hurtPerTick=%.5f "
      "baselineHurtPerTick=%.5f deathPerTick=%.5f baselineDeathPerTick=%.5f\n",
      static_cast<long long>(value), windowTicks, hurtPerTick, baselineHurt,
      deathPerTick, baselineDeath);
    std::vector<std::pair<std::size_t, std::string>> orderedNames;
    for (const auto& [name, count] : followNames) orderedNames.push_back({count, name});
    std::sort(orderedNames.begin(), orderedNames.end(),
      [](const auto& left, const auto& right) { return left.first > right.first; });
    std::size_t printedNames = 0;
    for (const auto& [count, name] : orderedNames) {
      if (name != "player_hurt" && name != "player_death" && printedNames >= 8) continue;
      std::printf("animEventFollowName event=%lld name=%s count=%zu\n",
        static_cast<long long>(value), name.c_str(), count);
      ++printedNames;
    }
    std::vector<std::pair<std::size_t, std::string>> orderedHurtWeapons;
    for (const auto& [weapon, count] : hurtWeapons) orderedHurtWeapons.push_back({count, weapon});
    std::sort(orderedHurtWeapons.begin(), orderedHurtWeapons.end(),
      [](const auto& left, const auto& right) { return left.first > right.first; });
    for (std::size_t i = 0; i < orderedHurtWeapons.size() && i < 8; ++i) {
      std::printf("animEventFollowHurtWeapon event=%lld weaponid=%s count=%zu\n",
        static_cast<long long>(value), orderedHurtWeapons[i].second.c_str(),
        orderedHurtWeapons[i].first);
    }
    std::vector<std::pair<std::size_t, std::string>> orderedDeathWeapons;
    for (const auto& [weapon, count] : deathWeapons) orderedDeathWeapons.push_back({count, weapon});
    std::sort(orderedDeathWeapons.begin(), orderedDeathWeapons.end(),
      [](const auto& left, const auto& right) { return left.first > right.first; });
    for (std::size_t i = 0; i < orderedDeathWeapons.size() && i < 6; ++i) {
      std::printf("animEventFollowDeathWeapon event=%lld weapon=%s count=%zu\n",
        static_cast<long long>(value), orderedDeathWeapons[i].second.c_str(),
        orderedDeathWeapons[i].first);
    }
  }
  std::printf("animEventIdentity n=%zu handleNonNegative=%zu idxInRange=%zu idxZero=%zu "
    "serialConflicts=%zu distinctEntities=%zu deathEntindexHit=%zu deathEntindexMiss=%zu\n",
    total, handleNonNegative, idxInRange, idxZero, serialConflicts, entityTotals.size(),
    deathEntindexHit, deathEntindexMiss);
  std::printf("animEventCensus decoded=%zu cached=%zu cap=16384 parsedEvents=%lld fieldHits=%lld "
    "serverMinusPlayback=%d followWindow=%ld identityUserids=%zu identityConflicts=%zu\n",
    total, summary.tempEntityEvents.size(),
    static_cast<long long>(summary.tempPlayerAnimEventCount),
    static_cast<long long>(summary.tempPlayerAnimEventFieldHits),
    serverMinusPlayback, followWindow, identityPairs, identityConflicts);
  return 0;
}

// Compare the merged table with the included model's own descriptors, keeping
// their different sequence index spaces separate. Test past the first cycle:
// quarter-cycle samples alone cannot distinguish wrapping from clamping.
int companionLoopTest(const tf2::native::AssetRoot& root,
    const tf2::native::AnimationBinding& binding) {
  using namespace tf2::native;
  if (!binding.separateAnimSource) return failPlayerAnimation("no-companion", binding.modelPath);
  AnimationBindingCache sourceCache;
  sourceCache.reset(&root);
  AnimationInputStatus status;
  std::string reason;
  const auto* source = sourceCache.resolve(binding.animPath, status, reason);
  if (!source || source->separateAnimSource) return failPlayerAnimation("source-unavailable", reason);
  std::size_t compared = 0, mismatches = 0;
  bool sampled[2] = {false, false};
  bool killed[2] = {false, false};
  AnimationModel mutant = binding.anims;
  for (std::size_t i = 0; i < binding.anims.sequences.size(); ++i) {
    const auto& merged = binding.anims.sequences[i];
    if (merged.animDesc < 0) continue;
    const auto found = std::find_if(source->anims.sequences.begin(), source->anims.sequences.end(),
      [&](const AnimationSequence& sequence) { return sequence.label == merged.label; });
    if (found == source->anims.sequences.end()) { ++mismatches; continue; }
    ++compared;
    if (merged.looping != found->looping || (merged.flags & 1) != (found->flags & 1)) {
      ++mismatches;
      std::printf("companion-loop mismatch label=%s mergedFlags=%d sourceFlags=%d\n",
        merged.label.c_str(), merged.flags, found->flags);
    }
    const int kind = found->looping ? 1 : 0;
    if (sampled[kind] || found->animDesc < 0
        || static_cast<std::size_t>(found->animDesc) >= source->anims.animations.size()) continue;
    const auto& desc = source->anims.animations[static_cast<std::size_t>(found->animDesc)];
    if (desc.frameCount <= 4 || desc.frameCount > 100000 || !(desc.fps > 0.0f)) continue;
    const auto sourceIndex = static_cast<std::int32_t>(found - source->anims.sequences.begin());
    const int tick = desc.frameCount + 3;
    const auto expected = sampleAnimation(source->anims, sourceIndex, tick, desc.fps);
    const auto actual = sampleAnimation(binding.anims, static_cast<std::int32_t>(i), tick, desc.fps);
    if (expected.status != AnimationStatus::Ok) continue;
    sampled[kind] = true;
    if (actual.status != AnimationStatus::Ok || actual.frame != expected.frame) ++mismatches;
    mutant.sequences[i].looping = !found->looping;
    const auto negative = sampleAnimation(mutant, static_cast<std::int32_t>(i), tick, desc.fps);
    killed[kind] = negative.status == AnimationStatus::Ok && negative.frame != expected.frame;
    mutant.sequences[i].looping = merged.looping;
    std::printf("companion-loop sample label=%s looping=%d tick=%d expected=%d actual=%d "
      "mutated=%d killed=%d\n", merged.label.c_str(), found->looping ? 1 : 0,
      tick, expected.frame, actual.frame, negative.frame, killed[kind] ? 1 : 0);
  }
  const bool pass = compared > 0 && mismatches == 0 && sampled[0] && sampled[1] && killed[0] && killed[1];
  std::printf("COMPANION-LOOP=%s compared=%zu mismatches=%zu loopSample=%d clampSample=%d "
    "loopMutation=%d clampMutation=%d\n", pass ? "PASS" : "FAIL", compared, mismatches,
    sampled[1] ? 1 : 0, sampled[0] ? 1 : 0, killed[1] ? 1 : 0, killed[0] ? 1 : 0);
  return pass ? 0 : 1;
}

int playerAnimationTest(int argc, char** argv) {
  using namespace tf2::native;
  PlayerAnimationOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    const auto next = [&](const char* what) -> const char* {
      if (i + 1 >= argc) { std::cerr << "missing value for " << what << "\n"; return nullptr; }
      return argv[++i];
    };
    if (argument == "--player-animation-test") continue;
    else if (argument == "--tf-root") { const char* v = next("--tf-root"); if (!v) return 2; options.tfRoot = v; }
    else if (argument == "--model") { const char* v = next("--model"); if (!v) return 2; options.modelPath = v; }
    else if (argument == "--demo") { const char* v = next("--demo"); if (!v) return 2; options.demoPath = v; }
    else if (argument == "--sequence") { const char* v = next("--sequence"); if (!v) return 2; options.sequence = std::atoi(v); }
    else if (argument == "--idle-sequence") { const char* v = next("--idle-sequence"); if (!v) return 2; options.idleSequence = std::atoi(v); }
    else if (argument == "--dump-sequences") { options.dumpSequences = true; }
    else if (argument == "--dump-bone-usage") { options.dumpBoneUsage = true; }
    else if (argument == "--companion-loop-test") { options.companionLoopTest = true; }
    else if (argument == "--moving-sequence") { const char* v = next("--moving-sequence"); if (!v) return 2; options.movingSequence = std::atoi(v); }
    else if (argument == "--ticks") {
      const char* v = next("--ticks"); if (!v) return 2;
      std::string list = v; std::size_t start = 0;
      while (start <= list.size()) {
        const std::size_t comma = list.find(',', start);
        const std::string piece = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!piece.empty()) options.ticks.push_back(std::atoi(piece.c_str()));
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    }
    else if (argument == "--motion-window") {
      const char* v = next("--motion-window"); if (!v) return 2;
      std::string list = v;
      const std::size_t comma = list.find(',');
      if (comma == std::string::npos) return failPlayerAnimation("motion-window-invalid", list);
      options.motionWindowStart = std::atoi(list.substr(0, comma).c_str());
      options.motionWindowEnd = std::atoi(list.substr(comma + 1).c_str());
    }
    else return failPlayerAnimation("unknown-argument", argument);
  }
  if (options.tfRoot.empty()) return failPlayerAnimation("tf-root-missing", "");
  if (options.modelPath.empty()) return failPlayerAnimation("model-missing-argument", "");

  const AssetRoot root = AssetRoot::fromPath(std::filesystem::u8path(options.tfRoot));
  if (!root.valid()) return failPlayerAnimation("tf-root-invalid", options.tfRoot);
  AnimationBindingCache cache;
  cache.reset(&root);
  AnimationInputStatus status = AnimationInputStatus::ModelMissing;
  std::string reason;
  const AnimationBinding* binding = cache.resolve(options.modelPath, status, reason);
  if (binding == nullptr) {
    const std::string name = animationInputStatusName(status);
    if (status == AnimationInputStatus::ModelMissing) {
      return failPlayerAnimation("model-missing", options.modelPath);
    }
    if (status == AnimationInputStatus::ModelHasNoAnimation) {
      return failPlayerAnimation("model-has-no-animation", options.modelPath + " " + reason);
    }
    return failPlayerAnimation("binding-" + name, reason);
  }
  if (options.companionLoopTest) return companionLoopTest(root, *binding);
  const auto& anims = binding->anims;
  if (options.dumpBoneUsage) {
    const auto asset = ModelLoader::resolveAsset(root, options.modelPath);
    ModelInspection inspection;
    bool inspected = false;
    for (const auto& archivePath : asset.vpkArchives) {
      const auto* archive = root.archives().find(archivePath);
      if (archive == nullptr || !archive->contains(options.modelPath)) continue;
      inspection = ModelLoader::inspectVpk(*archive, options.modelPath);
      inspected = true;
      break;
    }
    if (!inspected) inspection = ModelLoader::inspect(asset.resources);
    std::string meshError;
    if (!inspection.metadata.valid
        || !ModelLoader::buildBindPoseMeshLod0(inspection.metadata, meshError)) {
      return failPlayerAnimation("bone-usage-mesh", meshError);
    }
    const auto& mesh = inspection.metadata;
    std::vector<std::size_t> weightedUses(mesh.bones.size(), 0);
    std::vector<bool> mapped(mesh.bones.size(), false);
    for (const auto index : binding->animToModel) {
      if (index >= 0 && static_cast<std::size_t>(index) < mapped.size()) mapped[index] = true;
    }
    std::size_t unmappedVertices = 0;
    for (const auto& vertex : mesh.bindPoseVertices) {
      bool unmapped = false;
      for (std::size_t slot = 0; slot < vertex.boneIndices.size(); ++slot) {
        if (!std::isfinite(vertex.weights[slot]) || vertex.weights[slot] < 0.0f) {
          return failPlayerAnimation("bone-usage-weight", "non-finite or negative weight");
        }
        if (vertex.weights[slot] == 0.0f) continue;
        const auto index = vertex.boneIndices[slot];
        if (index >= weightedUses.size()) {
          return failPlayerAnimation("bone-usage-index", std::to_string(index));
        }
        ++weightedUses[index];
        if (!mapped[index]) unmapped = true;
      }
      if (unmapped) ++unmappedVertices;
    }
    for (std::size_t index = 0; index < mesh.bones.size(); ++index) {
      std::printf("bone-usage index=%zu name=%s mapped=%d weightedUses=%zu\n",
        index, mesh.bones[index].name.c_str(), mapped[index] ? 1 : 0, weightedUses[index]);
    }
    std::printf("bone-usage-summary model=%s bones=%zu vertices=%zu unmappedVertices=%zu\n",
      options.modelPath.c_str(), mesh.bones.size(), mesh.bindPoseVertices.size(), unmappedVertices);
  }
  if (anims.sequences.size() < 2) {
    return failPlayerAnimation("sequence-table-too-small", std::to_string(anims.sequences.size()));
  }

  const auto validateSequence = [&](std::int32_t sequence, const char* what) -> int {
    if (sequence < 0) return 0;
    if (static_cast<std::size_t>(sequence) >= anims.sequences.size()) {
      return failPlayerAnimation("sequence-out-of-range",
        std::string(what) + "=" + std::to_string(sequence) + " sequences=" + std::to_string(anims.sequences.size()));
    }
    return 0;
  };
  if (const int rc = validateSequence(options.sequence, "--sequence")) return rc;
  if (const int rc = validateSequence(options.idleSequence, "--idle-sequence")) return rc;
  if (const int rc = validateSequence(options.movingSequence, "--moving-sequence")) return rc;

  std::int32_t idleSequence = options.idleSequence;
  if (idleSequence < 0) idleSequence = pickSequence(anims, tf2::native::kIdleNeedles,
    tf2::native::kIdleNeedleCount, tf2::native::SequenceMatchMode::WholeToken);
  std::int32_t movingSequence = options.movingSequence;
  if (movingSequence < 0) movingSequence = pickSequence(anims, tf2::native::kMovingNeedles,
    tf2::native::kMovingNeedleCount, tf2::native::SequenceMatchMode::WholeToken);
  if (idleSequence < 0 || movingSequence < 0) {
    return failPlayerAnimation("sequence-picker-missing",
      "idle=" + std::to_string(idleSequence) + " moving=" + std::to_string(movingSequence));
  }
  const auto labelAt = [&anims](std::size_t index) -> const std::string& {
    return anims.sequences[index].label;
  };
  const auto frameCountAt = [&anims](std::size_t index) -> std::int32_t {
    return animationFrameCount(anims, static_cast<std::int32_t>(index));
  };
  const auto usableActionAt = [&anims](std::size_t index) {
    const auto& sequence = anims.sequences[index];
    if (sequence.weights.readable && sequence.weights.sum <= 0.0f) return false;
    if (sequence.animDesc < 0) return false;
    AnimationChannelCensus channels;
    return censusAnimationChannels(anims, sequence.animDesc, channels)
      && channels.ok && channels.animatedBones > 0;
  };
  std::string attackLabel, reloadStartLabel, reloadLoopLabel, reloadEndLabel;
  const std::int32_t attackSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::AttackPrimary, usableActionAt, &attackLabel);
  const std::int32_t reloadStartSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadStart, usableActionAt, &reloadStartLabel);
  const std::int32_t reloadLoopSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadLoop, usableActionAt, &reloadLoopLabel);
  const std::int32_t reloadEndSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadEnd, usableActionAt, &reloadEndLabel);
  std::printf("animactions model=%s attack=%d:%s reloadStart=%d:%s reloadLoop=%d:%s reloadEnd=%d:%s\n",
    options.modelPath.c_str(), attackSequence, attackLabel.empty() ? "-" : attackLabel.c_str(),
    reloadStartSequence, reloadStartLabel.empty() ? "-" : reloadStartLabel.c_str(),
    reloadLoopSequence, reloadLoopLabel.empty() ? "-" : reloadLoopLabel.c_str(),
    reloadEndSequence, reloadEndLabel.empty() ? "-" : reloadEndLabel.c_str());
  for (const bool moving : {false, true}) {
    std::string aimLabel;
    const std::int32_t aimSequence = chooseAimMatrixSequence(anims.sequences.size(),
      labelAt, frameCountAt, moving, &aimLabel);
    if (aimSequence < 0) continue;
    const auto& sequence = anims.sequences[static_cast<std::size_t>(aimSequence)];
    std::size_t deltaCells = 0;
    for (const auto cell : sequence.grid.cells) {
      if (cell >= 0 && static_cast<std::size_t>(cell) < anims.animations.size()
          && (anims.animations[static_cast<std::size_t>(cell)].flags & kStudioDeltaFlag) != 0) ++deltaCells;
    }
    const std::int32_t firstCell = sequence.grid.cells.empty() ? -1 : sequence.grid.cells.front();
    const std::int32_t firstCellFlags = firstCell >= 0
      && static_cast<std::size_t>(firstCell) < anims.animations.size()
      ? anims.animations[static_cast<std::size_t>(firstCell)].flags : -1;
    std::printf("animaim model=%s state=%s sequence=%d label=%s flags=0x%X animDesc=%d animFlags=0x%X firstCell=%d firstFlags=0x%X delta=%d gridValid=%d cells=%zu grid=%d,%d axis0=%s:%.3f..%.3f axis1=%s:%.3f..%.3f deltaCells=%zu weights=%d\n",
      options.modelPath.c_str(), moving ? "moving" : "idle", aimSequence, aimLabel.c_str(),
      static_cast<unsigned>(sequence.flags), sequence.animDesc,
      sequence.animDesc >= 0 && static_cast<std::size_t>(sequence.animDesc) < anims.animations.size()
        ? static_cast<unsigned>(anims.animations[static_cast<std::size_t>(sequence.animDesc)].flags) : 0,
      firstCell, static_cast<unsigned>(firstCellFlags),
      sequence.animDesc >= 0 && static_cast<std::size_t>(sequence.animDesc) < anims.animations.size()
        && (anims.animations[static_cast<std::size_t>(sequence.animDesc)].flags & kStudioDeltaFlag) != 0 ? 1 : 0,
      sequence.grid.valid ? 1 : 0, sequence.grid.cells.size(), sequence.grid.groupSize[0],
      sequence.grid.groupSize[1],
      sequence.grid.paramIndex[0] >= 0 && static_cast<std::size_t>(sequence.grid.paramIndex[0]) < anims.poseParameters.size()
        ? anims.poseParameters[static_cast<std::size_t>(sequence.grid.paramIndex[0])].name.c_str() : "-",
      static_cast<double>(sequence.grid.paramStart[0]), static_cast<double>(sequence.grid.paramEnd[0]),
      sequence.grid.paramIndex[1] >= 0 && static_cast<std::size_t>(sequence.grid.paramIndex[1]) < anims.poseParameters.size()
        ? anims.poseParameters[static_cast<std::size_t>(sequence.grid.paramIndex[1])].name.c_str() : "-",
      static_cast<double>(sequence.grid.paramStart[1]), static_cast<double>(sequence.grid.paramEnd[1]),
      deltaCells, sequence.weights.readable ? 1 : 0);
    if (sequence.weights.readable) {
      std::printf("animaimweights model=%s state=%s", options.modelPath.c_str(), moving ? "moving" : "idle");
      for (std::size_t bone = 0; bone < sequence.weights.weights.size() && bone < anims.bones.size(); ++bone) {
        if (sequence.weights.weights[bone] > 0.0f) {
          std::printf(" %zu:%s=%.3f", bone, anims.bones[bone].name.c_str(),
            static_cast<double>(sequence.weights.weights[bone]));
        }
      }
      std::printf("\n");
    }
  }
  std::int32_t poseSequence = options.sequence;
  std::string poseLabel;
  if (poseSequence < 0) {
    poseSequence = findAnimatingSequence(*binding, anims, movingSequence, &poseLabel);
    if (poseSequence == -2) {
      return failPlayerAnimation("non-finite-pose",
        "skin matrices contain a non-finite element");
    }
    if (poseSequence < 0) {
      return failPlayerAnimation("no-animating-sequence",
        "no sequence with four distinct quarter-cycle poses");
    }
  } else {
    poseLabel = anims.sequences[static_cast<std::size_t>(poseSequence)].label;
  }

  // The skeleton's bind radius, composed in model space. boundDiag is the
  // diameter of that sphere plus one unit: a pose that leaves it is not a pose
  // this model can make, and a per-tick step that leaves a quarter of it is a
  // jump rather than an animation.
  std::vector<std::int32_t> parents;
  std::vector<std::array<float, 3>> bindPositions;
  std::vector<std::array<float, 4>> bindRotations;
  for (const auto& bone : anims.bones) {
    parents.push_back(bone.parent);
    bindPositions.push_back(bone.position);
    bindRotations.push_back(bone.rotation);
  }
  std::vector<std::array<float, 3>> bindModelPositions;
  std::string composeReason;
  const bool composed = composeLocalToModel(parents, bindPositions, bindRotations,
    bindModelPositions, composeReason);
  float bindRadius = 0.0f;
  for (const auto& position : bindModelPositions) {
    const float length = std::sqrt(position[0] * position[0] + position[1] * position[1]
      + position[2] * position[2]);
    if (std::isfinite(length) && length > bindRadius) bindRadius = length;
  }
  const float boundDiag = 2.0f * bindRadius + 1.0f;

  std::printf("animtable model=%s animSource=%s separate=%d bones=%zu bindBones=%zu "
    "validBindBones=%zu sequences=%zu idleSeq=%d idleLabel=%s movingSeq=%d movingLabel=%s "
    "poseSeq=%d poseLabel=%s poseFrames=%d labels=%s\n",
    options.modelPath.c_str(), binding->animPath.c_str(), binding->separateAnimSource ? 1 : 0,
    binding->renderBones, binding->poseToBone.size(), binding->validBindBones,
    anims.sequences.size(), idleSequence, anims.sequences[static_cast<std::size_t>(idleSequence)].label.c_str(),
    movingSequence, anims.sequences[static_cast<std::size_t>(movingSequence)].label.c_str(),
    poseSequence, poseLabel.c_str(), animationFrameCount(anims, poseSequence),
    labelList(anims, 24).c_str());
  if (options.dumpSequences) {
    for (std::size_t index = 0; index < anims.sequences.size(); ++index) {
      const auto& sequence = anims.sequences[index];
      std::printf("seq index=%zu label=%s frames=%d activity=%d flags=%d animDesc=%d blends=%d\n",
        index, sequence.label.c_str(), animationFrameCount(anims, static_cast<std::int32_t>(index)),
        sequence.activity, sequence.flags, sequence.animDesc, sequence.blendCount);
      if (sequence.grid.valid && (sequence.label.find("aimmatrix") != std::string::npos
          || sequence.label.find("run_PRIMARY") != std::string::npos)) {
        std::printf("animgrid sequence=%zu label=%s cells=", index, sequence.label.c_str());
        for (std::size_t cell = 0; cell < sequence.grid.cells.size(); ++cell) {
          const std::int32_t desc = sequence.grid.cells[cell];
          if (cell != 0) std::printf(",");
          if (desc >= 0 && static_cast<std::size_t>(desc) < anims.animations.size()) {
            const auto& animation = anims.animations[static_cast<std::size_t>(desc)];
            std::printf("%d/0x%X/%s", desc, static_cast<unsigned>(animation.flags), animation.name.c_str());
          } else {
            std::printf("%d/invalid", desc);
          }
        }
        std::printf("\n");
      }
    }
  }
  std::printf("boundDiag bindRadius=%.6f boundDiag=%.6f bones=%zu composed=%d reason=%s\n",
    bindRadius, boundDiag, anims.bones.size(), composed ? 1 : 0,
    composed ? "-" : composeReason.c_str());
  if (!composed || !(boundDiag > 1.0f) || !std::isfinite(boundDiag)) {
    std::cerr << "FAIL player-animation-test reason=bind-skeleton-unusable\n";
    return 1;
  }

  std::string continuityLabel;
  float continuityEstimate = 0.0f;
  const std::int32_t continuitySequence = findContinuitySequence(
    *binding, anims, boundDiag, &continuityLabel, &continuityEstimate);
  if (continuitySequence < 0) {
    return failPlayerAnimation("no-continuity-sequence",
      "no clip with a half-cycle swing above half the bound and a per-frame step below a quarter");
  }
  std::printf("animcontseq sequence=%d label=%s frames=%d sweepStep=%.6f\n",
    continuitySequence, continuityLabel.c_str(), animationFrameCount(anims, continuitySequence),
    continuityEstimate);

  // B: four positions in one cycle. The gate asserts the checksums differ --
  // a sampler that ignores the cycle returns the same pose four times.
  AnimationSampleRequest poseRequest;
  poseRequest.sequence = poseSequence;
  poseRequest.hasCycle = true;
  poseRequest.tickRate = 30.0f;
  bool posesUsable = true;
  // The four poses are produced by the same clock the product runs, not by a
  // literal cycle: quarter-second steps at 250 units/s (1 cycle/s) put the
  // cycle at 0, .25, .5, .75. A clock whose deltaCycle is zero (mutation m1)
  // collapses all four poses into one, which is the defect B exists to catch.
  AnimationClockState poseClock;
  for (int poseIndex = 0; poseIndex < 4; ++poseIndex) {
    const AnimationClockStep poseStep =
      advanceAnimationClock(poseClock, poseIndex * 15, 60.0f, 250.0f);
    poseRequest.cycle = poseStep.cycle;
    const AnimationSampleResult sample = buildAnimationSkinMatrices(binding, poseRequest);
    if (sample.status != AnimationInputStatus::Ok || sample.bindPose || sample.skinMatrices.empty()) {
      std::printf("animpose cycle=%.4f status=%s reason=%s usable=0\n", poseStep.cycle,
        animationInputStatusName(sample.status), sample.reason.c_str());
      posesUsable = false;
      continue;
    }
    const bool finite = allFinite(sample.skinMatrices);
    std::printf("animpose cycle=%.4f sequence=%d label=%s frame=%d/%d localFrame=%d sectionFrames=%d "
      "bones=%zu checksum=%016llx maxDelta=%.6f finite=%d\n",
      poseStep.cycle, poseSequence, sample.sequenceLabel.c_str(), sample.frame, sample.frameCount,
      sample.localFrame, sample.sectionFrames, sample.skinMatrices.size(),
      static_cast<unsigned long long>(poseChecksum(sample.skinMatrices)),
      maxDeltaFromBind(sample.skinMatrices), finite ? 1 : 0);
    if (!finite) posesUsable = false;
  }
  if (!posesUsable) {
    std::cerr << "FAIL player-animation-test reason=pose-unusable\n";
    return 1;
  }

  // C: continuity. 60 steps of one sixtieth of a second at 125 units/s (half a
  // cycle per second, so the run does not wrap inside the window), and the
  // largest per-element change between two consecutive poses. The clip is the
  // scanned continuity clip, not the pose clip: the bound is a claim about the
  // sampler's step, and a clip that moves 72 units in one frame would fail it
  // for being a fast clip rather than for being a jump.
  {
    AnimationClockState clock;
    AnimationSampleRequest request;
    request.sequence = continuitySequence;
    request.hasCycle = true;
    request.tickRate = 60.0f;
    std::vector<std::array<float, 16>> previous;
    float maxStepDelta = 0.0f;
    std::size_t worstBone = 0, worstElement = 0;
    std::int32_t worstTick = -1;
    bool usable = true;
    for (std::int32_t tick = 0; tick <= 60; ++tick) {
      const AnimationClockStep step = advanceAnimationClock(clock, tick, 60.0f, 125.0f);
      request.cycle = step.cycle;
      const AnimationSampleResult sample = buildAnimationSkinMatrices(binding, request);
      if (sample.status != AnimationInputStatus::Ok || sample.bindPose) { usable = false; break; }
      if (!allFinite(sample.skinMatrices)) { usable = false; break; }
      if (!previous.empty()) {
        for (std::size_t bone = 0; bone < sample.skinMatrices.size() && bone < previous.size(); ++bone) {
          for (std::size_t element = 0; element < 16; ++element) {
            const float delta = std::fabs(sample.skinMatrices[bone][element] - previous[bone][element]);
            if (delta > maxStepDelta) {
              maxStepDelta = delta;
              worstBone = bone;
              worstElement = element;
              worstTick = tick;
            }
          }
        }
      }
      previous = sample.skinMatrices;
    }
    std::printf("animcont sequence=%d steps=60 tickRate=60.000 speed=125.000 rate=%.6f "
      "finalCycle=%.9f maxStepDelta=%.6f worstBone=%zu worstElement=%zu worstTick=%d usable=%d\n",
      continuitySequence, animationRateForSpeed(125.0f), clock.cycle, maxStepDelta,
      worstBone, worstElement, worstTick, usable ? 1 : 0);
    if (!usable) { std::cerr << "FAIL player-animation-test reason=continuity-unusable\n"; return 1; }
  }

  // D: one second of ticks at rest and at run speed. The moving delta must be
  // the rate times the second; the idle delta must be the IDLE RATE times the
  // second, and that rate is derived from the idle clip's own duration (T105:
  // one section = one cycle, rate = fps / frameCount). A hardcoded 45-frame
  // literal here would pass on scout and lie about every other table.
  {
    const auto runOneSecond = [](float speed, const AnimationClockConfig& config) {
      AnimationClockState clock;
      float delta = 0.0f;
      for (std::int32_t tick = 0; tick <= 60; ++tick) {
        delta += advanceAnimationClock(clock, tick, 60.0f, speed, config).deltaCycle;
      }
      return delta;
    };
    const std::int32_t idleFrames = animationFrameCount(anims, idleSequence);
    const float idleFps = animationSequenceFps(anims, idleSequence);
    const float cycleRate = animationCycleRate(idleFrames, idleFps);
    const float idleRate = cycleRate;
    const float movingRate = animationRateForSpeed(250.0f);
    // T105: idleRate lives on the CONFIG, because it is the caller's job to
    // resolve the idle clip's duration (the clock cannot know which sequence a
    // body is idle in). Passing it here is what the product now does; without
    // it the clock's idleRate default of 0 still means "frozen".
    AnimationClockConfig idleConfig;
    idleConfig.idleRate = cycleRate;
    const float idleDelta = runOneSecond(0.0f, idleConfig);
    const float movingDelta = runOneSecond(250.0f, AnimationClockConfig{});
    // The expectation is derived from the CONFIG CONTRACT, not from the
    // function under test: strideUnits=250 and speed=250 give exactly 1.0
    // cycles/s inside [minMovingRate=0.05, maxMovingRate=3.0]. Deriving it from
    // animationRateForSpeed() would make D unfalsifiable -- a rate mutation
    // would move the expectation with it (T61 mutation m3 depends on this).
    const float expectedMoving = 250.0f / 250.0f;
    std::printf("animrate idleRate=%.6f movingRate=%.6f idleOneSecond=%.9f movingOneSecond=%.9f "
      "expected=%.9f cycleRate=%.6f idleFrames=%d idleFps=%.6f\n",
      idleRate, movingRate, idleDelta, movingDelta, expectedMoving, cycleRate, idleFrames, idleFps);
  }


  // G: the clock over CONSECUTIVE ticks, which is the reading a single trace
  // frame cannot give. At rest the cursor must advance on every tick after the
  // baseline by idleRate/tickRate (idleRate resolved from the idle clip's own
  // duration, exactly as the product resolves it); at run speed by rate/tickRate.
  // The same tick sequence is printed twice per run and the gate also compares a
  // second probe run: a clock driven by wall time, or an idle rate invented
  // somewhere other than the clip's duration, cannot reproduce these lines.
  {
    const auto stepFiveTicks = [](float speed, const AnimationClockConfig& config) {
      AnimationClockState clock;
      for (std::int32_t tick = 0; tick <= 4; ++tick) {
        const AnimationClockStep step = advanceAnimationClock(clock, tick, 60.0f, speed, config);
        std::printf("animclock speed=%.3f tick=%d rate=%.6f cycle=%.9f delta=%.9f advanced=%d state=%s\n",
          static_cast<double>(speed), static_cast<int>(tick), static_cast<double>(step.rate),
          static_cast<double>(clock.cycle), static_cast<double>(step.deltaCycle),
          step.advanced ? 1 : 0, animationDriveStateName(step.state));
      }
    };
    AnimationClockConfig idleClockConfig;
    idleClockConfig.idleRate = animationCycleRate(animationFrameCount(anims, idleSequence),
      animationSequenceFps(anims, idleSequence));
    stepFiveTicks(0.0f, idleClockConfig);
    stepFiveTicks(250.0f, AnimationClockConfig{});
  }

  // F: the blend functions the product now runs, at the speeds a demo actually
  // produces. Printed so a gate can assert the weights SUM TO ONE and that the
  // same speed yields the same weights -- the sampler's own trace line is the
  // per-tick evidence, this is the function-level one.
  {
    const float speeds[] = {0.0f, 75.0f, 150.0f, 250.0f, 500.0f};
    for (const float speed : speeds) {
      const tf2::native::LocomotionWeights weights = tf2::native::locomotionBlendWeights(speed);
      std::printf("animblend speed=%.3f idle=%.6f walk=%.6f run=%.6f sum=%.6f\n",
        static_cast<double>(speed), static_cast<double>(weights.idle),
        static_cast<double>(weights.walk), static_cast<double>(weights.run),
        static_cast<double>(weights.idle + weights.walk + weights.run));
    }
    const float yawPairs[][2] = {{0.0f, 0.0f}, {30.0f, 0.0f}, {60.0f, 0.0f}, {90.0f, 0.0f},
      {180.0f, 0.0f}, {175.0f, -175.0f}};
    for (const auto& pair : yawPairs) {
      const float weight = tf2::native::aimLayerWeightDegrees(pair[0], pair[1]);
      const bool capped = weight > tf2::native::kAimLayerWeightCap;
      std::printf("animblend aim viewYaw=%.3f bodyYaw=%.3f weight=%.6f capped=%d cap=%.3f\n",
        static_cast<double>(pair[0]), static_cast<double>(pair[1]),
        static_cast<double>(weight), capped ? 1 : 0,
        static_cast<double>(tf2::native::kAimLayerWeightCap));
    }
    // Same input twice: the weights must be bit-identical, not merely close.
    const tf2::native::LocomotionWeights again = tf2::native::locomotionBlendWeights(250.0f);
    const tf2::native::LocomotionWeights first = tf2::native::locomotionBlendWeights(250.0f);
    const bool identical = again.idle == first.idle && again.walk == first.walk
      && again.run == first.run;
    std::printf("animblend stable=%.6f,%.6f,%.6f twice=%d\n",
      static_cast<double>(again.idle), static_cast<double>(again.walk),
      static_cast<double>(again.run), identical ? 1 : 0);
  }

  // E: the tick script (and, when a recording is given, the same rule against
  // real consecutive-tick origins).
  printSyntheticTicks();
  if (!options.demoPath.empty()) {
    const int rc = printDemoTicks(options);
    if (rc != 0) return rc;
  }
  return 0;
}

}

// 2026-11-22 (WORKPLAN P3): --lod-report --tf-root <tf> --model <a.mdl>[,<b.mdl>...]
// What each model's files say about its levels of detail, before any renderer
// work depends on them: the VVD's LOD count and per-LOD vertex counts, the VTX
// mesh entries per LOD with their strip-group vertex totals, and the fixup runs
// per LOD. Read-only; the product draws LOD0 only and nothing here changes that.
// One `lod-model` line per model plus one `lod-level` line per LOD, then a
// verdict: LOD-REPORT=PASS when every model resolved and its VVD vertex counts
// are non-increasing with the LOD (coarser never has more), FAIL otherwise.
int lodReport(int argc, char** argv) {
  std::string tfRoot;
  std::string modelList;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--tf-root" && i + 1 < argc) tfRoot = argv[++i];
    else if (argument == "--model" && i + 1 < argc) modelList = argv[++i];
  }
  if (tfRoot.empty() || modelList.empty()) {
    std::cerr << "usage: model_pose_probe --lod-report --tf-root <tf> --model <a.mdl>[,<b.mdl>...]\n";
    return 2;
  }
  const tf2::native::AssetRoot root = tf2::native::AssetRoot::fromPath(std::filesystem::u8path(tfRoot));
  if (!root.valid()) {
    std::cout << "LOD-REPORT=FAIL reason=tf-root-invalid root=" << tfRoot << "\n";
    return 1;
  }
  std::vector<std::string> models;
  std::size_t start = 0;
  while (start <= modelList.size()) {
    const std::size_t comma = modelList.find(',', start);
    const std::string item = modelList.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!item.empty()) models.push_back(item);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  int failures = 0;
  for (const std::string& modelPath : models) {
    const auto asset = tf2::native::ModelLoader::resolveAsset(root, modelPath);
    tf2::native::ModelInspection inspection;
    bool inspected = false;
    for (const auto& archivePath : asset.vpkArchives) {
      const auto* archive = root.archives().find(archivePath);
      if (archive == nullptr || !archive->contains(modelPath)) continue;
      inspection = tf2::native::ModelLoader::inspectVpk(*archive, modelPath);
      inspected = true;
      break;
    }
    if (!inspected) inspection = tf2::native::ModelLoader::inspect(asset.resources);
    const auto& meta = inspection.metadata;
    if (!meta.valid) {
      std::cout << "lod-model model=" << modelPath << " valid=0\n";
      ++failures;
      continue;
    }
    // Per LOD: VTX mesh entries and the vertex ids they reference, and the VVD
    // fixup runs. Indexed by the LOD number each record carries.
    std::map<std::uint32_t, std::size_t> vtxMeshes;
    std::map<std::uint32_t, std::size_t> vtxVertexRefs;
    for (const auto& entry : meta.vtxLodOids) {
      ++vtxMeshes[entry.lod];
      vtxVertexRefs[entry.lod] += entry.oids.size();
    }
    std::map<std::uint32_t, std::size_t> fixupRuns;
    std::map<std::uint32_t, std::size_t> fixupVertices;
    for (const auto& fixup : meta.vvdFixups) {
      ++fixupRuns[fixup.lod];
      fixupVertices[fixup.lod] += fixup.numVertices;
    }
    bool monotone = true;
    for (std::size_t lod = 1; lod < meta.vvdLodVertexCounts.size(); ++lod) {
      if (meta.vvdLodVertexCounts[lod] > meta.vvdLodVertexCounts[lod - 1]) monotone = false;
    }
    for (const auto& diagnostic : meta.diagnostics) {
      if (diagnostic.rfind("render indices ", 0) == 0) {
        std::cout << "lod-vertex-mapping model=" << modelPath << " " << diagnostic << '\n';
      }
    }
    std::cout << "lod-model model=" << modelPath << " valid=1"
              << " vvdLods=" << meta.vvdLodCount
              << " vvdCounts=" << meta.vvdLodVertexCounts.size()
              << " vtxLods=" << vtxMeshes.size()
              << " fixups=" << meta.vvdFixups.size()
              << " monotone=" << (monotone ? 1 : 0) << "\n";
    for (std::size_t lod = 0; lod < meta.vvdLodVertexCounts.size(); ++lod) {
      const auto key = static_cast<std::uint32_t>(lod);
      std::cout << "lod-level model=" << modelPath << " lod=" << lod
                << " vvdVertices=" << meta.vvdLodVertexCounts[lod]
                << " vtxMeshes=" << (vtxMeshes.count(key) ? vtxMeshes[key] : 0)
                << " vtxVertexRefs=" << (vtxVertexRefs.count(key) ? vtxVertexRefs[key] : 0)
                << " fixupRuns=" << (fixupRuns.count(key) ? fixupRuns[key] : 0)
                << " fixupVertices=" << (fixupVertices.count(key) ? fixupVertices[key] : 0) << "\n";
    }
    if (!monotone || meta.vvdLodVertexCounts.empty()) ++failures;
  }
  std::cout << "LOD-REPORT=" << (failures == 0 ? "PASS" : "FAIL")
            << " models=" << models.size() << " failures=" << failures << "\n";
  return failures == 0 ? 0 : 1;
}

// T108 A2: the seven-configuration bisect, at one tick, on one model.
//
// Each row adds one stage of the layering path in the order the product applies
// it, so the first row that inverts names the stage that inverted. The rows are
// also the acceptance measurement: delta-only samples a delta animdesc on its
// own, where a decoder that reads STUDIO_DELTA the way Source does leaves every
// bone it does not animate at identity, root included, and translation at zero.
//
// T108: the root clamp and the animdesc-OR fallback this table used to A/B are
// gone (manager ruling m07132), so each row has a single reading now.
struct DeltaMatrixOptions {
  std::string tfRoot;
  std::string modelPath;
  int tick = 64161;
  float tickRate = 30.0f;
  bool dumpBones = false;
};

int animationDeltaMatrixTest(int argc, char** argv) {
  using namespace tf2::native;
  DeltaMatrixOptions options;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    const auto nextValue = [&i, argc, argv](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "model_pose_probe: %s needs a value\n", name);
        return nullptr;
      }
      return argv[++i];
    };
    if (argument == "--animation-delta-matrix") continue;
    if (argument == "--tf-root") {
      const char* const value = nextValue("--tf-root");
      if (value == nullptr) return 2;
      options.tfRoot = value;
    } else if (argument == "--model") {
      const char* const value = nextValue("--model");
      if (value == nullptr) return 2;
      options.modelPath = value;
    } else if (argument == "--tick") {
      const char* const value = nextValue("--tick");
      if (value == nullptr) return 2;
      options.tick = std::atoi(value);
    } else if (argument == "--tick-rate") {
      const char* const value = nextValue("--tick-rate");
      if (value == nullptr) return 2;
      options.tickRate = static_cast<float>(std::atof(value));
    } else if (argument == "--dump-bones") {
      options.dumpBones = true;
    } else {
      std::fprintf(stderr, "model_pose_probe: unknown --animation-delta-matrix argument %s\n",
        argument.c_str());
      return 2;
    }
  }
  if (options.tfRoot.empty()) return failPlayerAnimation("tf-root-missing", "");
  if (options.modelPath.empty()) return failPlayerAnimation("model-missing-argument", "");
  if (options.tick < 0) return failPlayerAnimation("tick-invalid", std::to_string(options.tick));
  if (!(options.tickRate > 0.0f) || !std::isfinite(options.tickRate)) {
    return failPlayerAnimation("tick-rate-invalid", std::to_string(options.tickRate));
  }
  const AssetRoot root = AssetRoot::fromPath(std::filesystem::u8path(options.tfRoot));
  if (!root.valid()) return failPlayerAnimation("tf-root-invalid", options.tfRoot);
  AnimationBindingCache cache;
  cache.reset(&root);
  AnimationInputStatus status = AnimationInputStatus::ModelMissing;
  std::string reason;
  const AnimationBinding* const binding = cache.resolve(options.modelPath, status, reason);
  if (binding == nullptr) return failPlayerAnimation("model-missing", options.modelPath);
  if (!binding->anims.loaded) {
    return failPlayerAnimation("model-has-no-animation", options.modelPath + " " + reason);
  }
  const AnimationModel& anims = binding->anims;

  std::printf("deltamatrix model=%s tick=%d tickRate=%.3f animdescs=%zu sequences=%zu bones=%zu\n",
    options.modelPath.c_str(), options.tick,
    static_cast<double>(options.tickRate), anims.animations.size(), anims.sequences.size(),
    anims.bones.size());

  // Which STUDIO_* bits this file actually uses. It is the evidence that a flag is
  // what it is claimed to be: the aim cells carry channels while several of them
  // are flagged 0x0008, and a cell that animates cannot be an "all zeros" anim.
  std::array<std::size_t, 32> flagCounts{};
  for (const auto& animation : anims.animations) {
    const std::uint32_t flags = static_cast<std::uint32_t>(animation.flags);
    for (std::size_t bit = 0; bit < flagCounts.size(); ++bit) {
      if ((flags & (1u << bit)) != 0u) ++flagCounts[bit];
    }
  }
  std::printf("deltaflags animdescs=%zu", anims.animations.size());
  for (std::size_t bit = 0; bit < flagCounts.size(); ++bit) {
    if (flagCounts[bit] == 0) continue;
    std::printf(" 0x%04x:%zu", static_cast<unsigned>(1u << bit), flagCounts[bit]);
  }
  std::printf("\n");

  const auto labelAt = [&anims](std::size_t index) -> const std::string& {
    return anims.sequences[index].label;
  };
  const auto frameCountAt = [&anims](std::size_t index) -> std::int32_t {
    return animationFrameCount(anims, static_cast<std::int32_t>(index));
  };
  const auto usableActionAt = [&anims](std::size_t index) {
    const auto& sequence = anims.sequences[index];
    if (sequence.weights.readable && sequence.weights.sum <= 0.0f) return false;
    if (sequence.animDesc < 0) return false;
    AnimationChannelCensus channels;
    return censusAnimationChannels(anims, sequence.animDesc, channels)
      && channels.ok && channels.animatedBones > 0;
  };
  const std::int32_t baseSequence = pickSequence(anims, kIdleNeedles, kIdleNeedleCount,
    SequenceMatchMode::WholeToken);
  std::string aimLabel;
  std::string attackLabel;
  const std::int32_t aimSequence = chooseAimMatrixSequence(anims.sequences.size(), labelAt,
    frameCountAt, false, &aimLabel);
  const std::int32_t attackSequence = choosePlayerActionSequence(anims.sequences.size(), labelAt,
    frameCountAt, PlayerActionKind::AttackPrimary, usableActionAt, &attackLabel);
  if (baseSequence < 0 || aimSequence < 0) {
    return failPlayerAnimation("deltamatrix-sequences", "base=" + std::to_string(baseSequence)
      + " aim=" + std::to_string(aimSequence));
  }

  const auto printSequence = [&anims](const char* role, std::int32_t sequence) {
    if (sequence < 0) {
      std::printf("deltasequence role=%s seq=-1\n", role);
      return;
    }
    const auto& entry = anims.sequences[static_cast<std::size_t>(sequence)];
    std::uint32_t flags = 0;
    if (entry.animDesc >= 0 && static_cast<std::size_t>(entry.animDesc) < anims.animations.size()) {
      flags = static_cast<std::uint32_t>(anims.animations[static_cast<std::size_t>(entry.animDesc)].flags);
    }
    std::printf("deltasequence role=%s seq=%d label=%s frames=%d animdesc=%d flags=0x%04x delta=%d\n",
      role, sequence, entry.label.c_str(), animationFrameCount(anims, sequence), entry.animDesc,
      static_cast<unsigned>(flags), (flags & 0x0004u) != 0u ? 1 : 0);
  };
  printSequence("base", baseSequence);
  printSequence("aim", aimSequence);
  printSequence("action", attackSequence);

  // The reference frame every row is measured against.
  std::vector<std::int32_t> boneParents;
  std::vector<std::array<float, 3>> bindPositions;
  std::vector<std::array<float, 4>> bindRotations;
  boneParents.reserve(anims.bones.size());
  bindPositions.reserve(anims.bones.size());
  bindRotations.reserve(anims.bones.size());
  for (const auto& bone : anims.bones) {
    boneParents.push_back(bone.parent);
    bindPositions.push_back(bone.position);
    bindRotations.push_back(bone.rotation);
  }
  std::vector<std::array<float, 12>> bindMatrices;
  std::string bindReason;
  if (!composeLocalToModelMatrices(boneParents, bindPositions, bindRotations, bindMatrices,
      bindReason)) {
    return failPlayerAnimation("deltamatrix-bind-compose", bindReason);
  }

  std::int32_t rootBone = -1;
  for (std::size_t index = 0; index < boneParents.size(); ++index) {
    if (boneParents[index] < 0) {
      rootBone = static_cast<std::int32_t>(index);
      break;
    }
  }
  const auto lowerBoneName = [&anims](std::size_t index) {
    std::string name = anims.bones[index].name;
    for (char& character : name) {
      character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return name;
  };
  const auto findBoneNamed = [&anims, &lowerBoneName](const char* first,
      const char* second) -> std::int32_t {
    for (std::size_t index = 0; index < anims.bones.size(); ++index) {
      const std::string name = lowerBoneName(index);
      if (name.find(first) != std::string::npos) return static_cast<std::int32_t>(index);
      if (second != nullptr && name.find(second) != std::string::npos) {
        return static_cast<std::int32_t>(index);
      }
    }
    return -1;
  };
  const std::int32_t pelvisBone = findBoneNamed("pelvis", "hip");
  const std::int32_t headBone = findBoneNamed("head", nullptr);

  // T108/A1b: which frame stands the pose up? Measured, not assumed. A skinned
  // instance's rows are now the pure placement frame (the skin matrix already maps
  // Y-up bind space into the space the bones compose in), while the raw bind-pose
  // path keeps the historical Y-up -> Z-up permutation. The identity world map
  // makes both variants pure rotations and rows row 2 is the world-z row, so its
  // dot with pelvis->head, over that vector's length, is "how vertical".
  EntityModelWorldMap identityWorld;
  const float identityOrigin[3] = {0.0f, 0.0f, 0.0f};
  const float identityAngles[3] = {0.0f, 0.0f, 0.0f};
  EntityModelInstanceRows placementRows;
  EntityModelInstanceRows permutedRows;
  if (!buildEntityModelInstanceRows(identityOrigin, identityAngles, true, identityWorld, placementRows, true)
      || !buildEntityModelInstanceRows(identityOrigin, identityAngles, true, identityWorld, permutedRows, false)) {
    return failPlayerAnimation("deltamatrix-rows", "identity world rows refused");
  }
  const auto stanceUp = [](const EntityModelInstanceRows& rows, const std::array<float, 3>& low,
      const std::array<float, 3>& high) {
    const std::array<float, 3> delta{{high[0] - low[0], high[1] - low[1], high[2] - low[2]}};
    const float length = poseVectorLength(delta);
    if (!(length > 1.0e-6f)) return 0.0f;
    float up = 0.0f;
    for (int column = 0; column < 3; ++column) up += rows.positionRows[2 * 4 + column] * delta[column];
    return up / length;
  };
  const bool haveStanceBones = pelvisBone >= 0 && headBone >= 0;
  const double bindStancePlacement = haveStanceBones
    ? static_cast<double>(stanceUp(placementRows,
        poseTranslation(bindMatrices[static_cast<std::size_t>(pelvisBone)]),
        poseTranslation(bindMatrices[static_cast<std::size_t>(headBone)]))) : 0.0;
  const double bindStancePermuted = haveStanceBones
    ? static_cast<double>(stanceUp(permutedRows,
        poseTranslation(bindMatrices[static_cast<std::size_t>(pelvisBone)]),
        poseTranslation(bindMatrices[static_cast<std::size_t>(headBone)]))) : 0.0;
  std::printf("deltastance name=bind placementOnly=%7.4f permuted=%7.4f pelvisBone=%d headBone=%d\n",
    bindStancePlacement, bindStancePermuted, pelvisBone, headBone);
  double minPoseStancePlacement = 1.0;
  double maxPoseStancePermutedAbs = 0.0;

  struct DeltaConfig {
    const char* name;
    std::int32_t sequence;
    std::int32_t layer;
    bool poseGrid;
    bool action;
    float aimYaw;
    float aimPitch;
  };
  const std::array<DeltaConfig, 7> configs{{
    {"no-layers", baseSequence, -1, false, false, 0.0f, 0.0f},
    {"base-layer", baseSequence, baseSequence, false, false, 0.0f, 0.0f},
    {"neutral-aim", baseSequence, aimSequence, true, false, 0.0f, 0.0f},
    {"yaw-only", baseSequence, aimSequence, true, false, 45.0f, 0.0f},
    {"pitch-only", baseSequence, aimSequence, true, false, 0.0f, 45.0f},
    {"plus-overlay", baseSequence, aimSequence, true, true, 0.0f, 0.0f},
    {"delta-only", aimSequence, -1, true, false, 0.0f, 0.0f},
  }};

  float deltaOnlyAngle = -1.0f;
  float deltaOnlyPos = -1.0f;
  float neutralAimRootBind = -1.0f;
  // The useful root reading is how far a layered row's root moved from the
  // unlayered base root. Comparing against the BIND rotation stopped meaning
  // anything once the root clamp was removed: the animated base pose itself is
  // ~90 degrees from the bind pose now (it is the rotation that puts the posed
  // skeleton in Z-up model space). A delta layer that hands the root the bind
  // rotation -- the F3/H1 failure -- shows up here as a large rootVsBase.
  std::array<float, 4> baseRootRotation{{0.0f, 0.0f, 0.0f, 1.0f}};
  bool haveBaseRoot = false;
  float yawRootVsBase = -1.0f;
  float yawTorsoDot = -2.0f;
  for (const auto& config : configs) {
    AnimationSampleRequest request;
    request.sequence = config.sequence;
    request.hasCycle = false;
    request.tick = options.tick;
    request.tickRate = options.tickRate;
    request.blendMode = config.poseGrid ? AnimationBlendMode::PoseGrid
      : AnimationBlendMode::Legacy;
    request.pose.hasAim = true;
    request.pose.aimYaw = config.aimYaw;
    request.pose.aimPitch = config.aimPitch;
    request.poseBoneMask = true;
    if (config.layer >= 0) {
      request.blendLayerCount = 1;
      request.blendLayers[0].sequence = config.layer;
      request.blendLayers[0].cycle = 0.0f;
      request.blendLayers[0].weight = 1.0f;
    }
    if (config.action) {
      request.action.sequence = attackSequence;
      request.action.cycle = 0.0f;
      request.action.weight = attackSequence >= 0 ? 1.0f : 0.0f;
    }
    const AnimationSampleResult result = buildAnimationSkinMatrices(binding, request);
    if (result.status != AnimationInputStatus::Ok
        || result.localPose.rotation.size() != anims.bones.size()) {
      std::printf("deltacfg name=%-12s status=%s reason=%s\n", config.name,
        animationInputStatusName(result.status), result.reason.c_str());
      continue;
    }

    float maxAngle = 0.0f;
    float maxPos = 0.0f;
    std::size_t maxAngleBone = 0;
    for (std::size_t index = 0; index < anims.bones.size(); ++index) {
      const float angle = poseAngleDegrees(result.localPose.rotation[index]);
      if (angle > maxAngle) {
        maxAngle = angle;
        maxAngleBone = index;
      }
      const float length = poseVectorLength(result.localPose.position[index]);
      if (length > maxPos) maxPos = length;
    }
    const std::array<float, 4> rootRotation = rootBone >= 0
      ? result.localPose.rotation[static_cast<std::size_t>(rootBone)]
      : std::array<float, 4>{{0.0f, 0.0f, 0.0f, 1.0f}};
    const float rootAngle = rootBone >= 0
      ? poseAngleDegrees(rootRotation) : 0.0f;
    const float rootBindAngle = rootBone >= 0
      ? poseAngleBetweenDegrees(rootRotation, anims.bones[static_cast<std::size_t>(rootBone)].rotation)
      : 0.0f;
    const float rootPos = rootBone >= 0
      ? poseVectorLength(result.localPose.position[static_cast<std::size_t>(rootBone)]) : 0.0f;

    double torsoDot = 1.0;
    double heightRatio = 1.0;
    std::vector<std::array<float, 12>> posedMatrices;
    std::string poseReason;
    if (pelvisBone >= 0 && headBone >= 0 && composeLocalToModelMatrices(boneParents,
        result.localPose.position, result.localPose.rotation, posedMatrices, poseReason)) {
      const std::array<float, 3> posedPelvis = poseTranslation(posedMatrices[static_cast<std::size_t>(pelvisBone)]);
      const std::array<float, 3> posedHead = poseTranslation(posedMatrices[static_cast<std::size_t>(headBone)]);
      const std::array<float, 3> bindPelvis = poseTranslation(bindMatrices[static_cast<std::size_t>(pelvisBone)]);
      const std::array<float, 3> bindHead = poseTranslation(bindMatrices[static_cast<std::size_t>(headBone)]);
      const std::array<float, 3> posedUp{{posedHead[0] - posedPelvis[0],
        posedHead[1] - posedPelvis[1], posedHead[2] - posedPelvis[2]}};
      const std::array<float, 3> bindUp{{bindHead[0] - bindPelvis[0],
        bindHead[1] - bindPelvis[1], bindHead[2] - bindPelvis[2]}};
      const float posedLength = poseVectorLength(posedUp);
      const float bindLength = poseVectorLength(bindUp);
      if (posedLength > 1.0e-6f && bindLength > 1.0e-6f) {
        torsoDot = static_cast<double>((posedUp[0] * bindUp[0] + posedUp[1] * bindUp[1]
          + posedUp[2] * bindUp[2]) / (posedLength * bindLength));
        heightRatio = static_cast<double>(posedLength / bindLength);
      }
    }
    double stancePlacement = 0.0;
    double stancePermuted = 0.0;
    if (haveStanceBones && !posedMatrices.empty()) {
      stancePlacement = static_cast<double>(stanceUp(placementRows,
        poseTranslation(posedMatrices[static_cast<std::size_t>(pelvisBone)]),
        poseTranslation(posedMatrices[static_cast<std::size_t>(headBone)])));
      stancePermuted = static_cast<double>(stanceUp(permutedRows,
        poseTranslation(posedMatrices[static_cast<std::size_t>(pelvisBone)]),
        poseTranslation(posedMatrices[static_cast<std::size_t>(headBone)])));
      // The delta-only row is the identity pose: pelvis and head coincide, so it
      // has no stance to measure. Every other row carries a full body pose.
      if (std::strcmp(config.name, "delta-only") != 0
          && std::fabs(stancePlacement) < minPoseStancePlacement) {
        minPoseStancePlacement = std::fabs(stancePlacement);
      }
      if (std::fabs(stancePermuted) > maxPoseStancePermutedAbs) {
        maxPoseStancePermutedAbs = std::fabs(stancePermuted);
      }
    }

    std::printf("deltacfg name=%-12s status=%s grid=%d/%zu rootAngleDeg=%8.3f rootBindAngleDeg=%8.3f rootPosLen=%8.4f maxBoneAngleDeg=%8.3f maxBone=%zu:%s maxBonePosLen=%8.4f torsoDot=%7.4f heightRatio=%7.4f stancePlacement=%7.4f stancePermuted=%7.4f rootQuat=(%7.4f,%7.4f,%7.4f,%7.4f)\n",
      config.name, animationInputStatusName(result.status), result.poseGridApplied ? 1 : 0,
      result.poseGridLayers, static_cast<double>(rootAngle), static_cast<double>(rootBindAngle),
      static_cast<double>(rootPos), static_cast<double>(maxAngle), maxAngleBone,
      anims.bones[maxAngleBone].name.c_str(), static_cast<double>(maxPos), torsoDot, heightRatio,
      stancePlacement, stancePermuted,
      static_cast<double>(rootRotation[0]), static_cast<double>(rootRotation[1]),
      static_cast<double>(rootRotation[2]), static_cast<double>(rootRotation[3]));

    if (options.dumpBones && std::strcmp(config.name, "delta-only") == 0) {
      for (std::size_t index = 0; index < anims.bones.size(); ++index) {
        std::printf("deltabone index=%zu name=%s angleDeg=%.3f posLen=%.4f\n", index,
          anims.bones[index].name.c_str(),
          static_cast<double>(poseAngleDegrees(result.localPose.rotation[index])),
          static_cast<double>(poseVectorLength(result.localPose.position[index])));
      }
    }

    if (std::strcmp(config.name, "delta-only") == 0) {
      deltaOnlyAngle = maxAngle;
      deltaOnlyPos = maxPos;
    }
    const float rootVsBase = haveBaseRoot
      ? poseAngleBetweenDegrees(rootRotation, baseRootRotation) : 0.0f;
    if (std::strcmp(config.name, "no-layers") == 0) {
      baseRootRotation = rootRotation;
      haveBaseRoot = true;
    }
    if (std::strcmp(config.name, "neutral-aim") == 0) neutralAimRootBind = rootBindAngle;
    if (std::strcmp(config.name, "yaw-only") == 0) {
      yawRootVsBase = rootVsBase;
      yawTorsoDot = static_cast<float>(torsoDot);
    }
  }

  // Three acceptance readings.
  // 1. A delta pose on its own is the identity pose: every bone under 2 degrees
  //    and half a unit from it, root included. That is the H1/F3 contract.
  // 2. A 45-degree aim-yaw delta layer must keep the root near the base pose's
  //    root. A root clamp would hand the root the bind rotation a second time;
  //    with a ~175-degree bind rotation that reads as a root far from the base
  //    root. torsoDot (posed body axis vs the BIND body axis) is printed for
  //    context only: since the root clamp is gone the posed skeleton composes in
  //    Z-up model space while the bind skeleton is Y-up, so that dot is near zero
  //    by construction and cannot judge uprightness -- the stance reading does.
  //    Neutral aim is printed for context: it moves no grid cell.
  // 3. The pose must stand up in the frame the renderer actually uses. Since
  //    A1b that frame is the pure placement rows for a skinned instance; the
  //    Y-up -> Z-up permutation stays on the raw bind-pose path. A negative or
  //    near-zero placementOnly reading means the body is lying down, and the
  //    permutation reading says whether the historical frame would have stood it
  //    (it is the bind-path frame, so it must also be vertical there).
  const bool deltaPoseIdentity = deltaOnlyAngle >= 0.0f && deltaOnlyPos >= 0.0f
    && deltaOnlyAngle < 2.0f && deltaOnlyPos < 0.5f;
  const bool yawKeepsRoot = yawRootVsBase >= 0.0f && yawRootVsBase < 30.0f;
  const bool stanceUsesPlacement = haveStanceBones && minPoseStancePlacement > 0.5
    && std::fabs(bindStancePlacement) < 0.5 && std::fabs(bindStancePermuted) > 0.5;
  const bool pass = deltaPoseIdentity && yawKeepsRoot && stanceUsesPlacement;
  std::printf("deltamatrix-summary deltaOnlyMaxBoneAngleDeg=%.3f deltaOnlyMaxBonePosLen=%.4f neutralAimRootBindAngleDeg=%.3f yawRootVsBaseDeg=%.3f yawTorsoDot=%.4f poseStancePlacementMin=%.4f poseStancePermutedMax=%.4f bindStancePlacement=%.4f bindStancePermuted=%.4f stanceOk=%d rootOk=%d pass=%d\n",
    static_cast<double>(deltaOnlyAngle), static_cast<double>(deltaOnlyPos),
    static_cast<double>(neutralAimRootBind), static_cast<double>(yawRootVsBase),
    static_cast<double>(yawTorsoDot), minPoseStancePlacement, maxPoseStancePermutedAbs,
    bindStancePlacement, bindStancePermuted, stanceUsesPlacement ? 1 : 0,
    yawKeepsRoot ? 1 : 0, pass ? 1 : 0);
  return pass ? 0 : 1;
}

// A12: replay a real recording through the pure gesture layer. The demo's
// CTEPlayerAnimEvent temp entities are the same wire events the product's
// client path receives ([S] game/server/tf/tf_player.cpp:385-401,
// game/client/tf/c_tf_player.cpp:562-594); this mode feeds them to the state
// machine in animation_gesture.h tick by tick and prints the slot contents and
// lifecycle, the six FLINCH_* mappings, and the drops (no clip, blocked
// flinch). The clip durations come from the same model table and the same
// matchers the product uses, so "started" here means the body really has the
// clip.
int gestureReplay(int argc, char** argv) {
  using namespace tf2::native;
  std::string tfRoot;
  std::string modelPath;
  std::string demoPath;
  long entityFilter = -1;
  double tickRate = 66.6667;  // the demo tick rate used by the other probe modes
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    const auto next = [&](const char* what) -> const char* {
      if (i + 1 >= argc) { std::cerr << "missing value for " << what << "\n"; return nullptr; }
      return argv[++i];
    };
    if (argument == "--gesture-replay") continue;
    else if (argument == "--tf-root") { const char* v = next("--tf-root"); if (!v) return 2; tfRoot = v; }
    else if (argument == "--model") { const char* v = next("--model"); if (!v) return 2; modelPath = v; }
    else if (argument == "--demo") { const char* v = next("--demo"); if (!v) return 2; demoPath = v; }
    else if (argument == "--entity") { const char* v = next("--entity"); if (!v) return 2; entityFilter = std::strtol(v, nullptr, 10); }
    else if (argument == "--tick-rate") { const char* v = next("--tick-rate"); if (!v) return 2; tickRate = std::atof(v); }
    else return failPlayerAnimation("gesture-replay-argument", argument);
  }
  if (tfRoot.empty()) return failPlayerAnimation("tf-root-missing", "");
  if (modelPath.empty()) return failPlayerAnimation("model-missing-argument", "");
  if (demoPath.empty()) return failPlayerAnimation("demo-missing-argument", "");
  if (!(tickRate > 0.0) || !std::isfinite(tickRate)) {
    return failPlayerAnimation("tick-rate-invalid", std::to_string(tickRate));
  }

  const AssetRoot root = AssetRoot::fromPath(std::filesystem::u8path(tfRoot));
  if (!root.valid()) return failPlayerAnimation("tf-root-invalid", tfRoot);
  AnimationBindingCache cache;
  cache.reset(&root);
  AnimationInputStatus status = AnimationInputStatus::ModelMissing;
  std::string reason;
  const AnimationBinding* binding = cache.resolve(modelPath, status, reason);
  if (binding == nullptr) {
    return failPlayerAnimation("binding-" + std::string(animationInputStatusName(status)), reason);
  }
  const AnimationModel& anims = binding->anims;

  DemoHeader header;
  if (!parseDemoHeaderFile(std::filesystem::path(demoPath), header)) {
    return failPlayerAnimation("demo-unreadable", demoPath);
  }
  DemoIndex index;
  if (!indexDemoFile(std::filesystem::path(demoPath), header, index)) {
    return failPlayerAnimation("demo-index-failed", demoPath);
  }
  DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  if (!scanKnownDemoMessages(std::filesystem::path(demoPath), index, summary)) {
    return failPlayerAnimation("demo-scan-failed", demoPath);
  }

  struct GestureDemoEvent {
    std::int32_t tick = 0;
    std::int32_t value = 0;
  };
  std::map<std::int32_t, std::vector<GestureDemoEvent>> eventsByEntity;
  for (const auto& event : summary.tempEntityEvents) {
    if (event.className != "CTEPlayerAnimEvent" || !event.hasPlayer || !event.hasEvent) continue;
    const std::int32_t entity = static_cast<std::int32_t>(
      static_cast<std::uint32_t>(event.player) & 0x7ffu);
    if (entity == 0 || entity == 0x7ff) continue;
    eventsByEntity[entity].push_back({event.tick, static_cast<std::int32_t>(event.event)});
  }
  std::int32_t targetEntity = static_cast<std::int32_t>(entityFilter);
  // 0 (the gate's default) means "no explicit pick": entity 0 is never a
  // player, so the busiest body is the useful reading.
  if (entityFilter <= 0) {
    std::size_t best = 0;
    for (const auto& entry : eventsByEntity) {
      if (entry.second.size() > best) { best = entry.second.size(); targetEntity = entry.first; }
    }
  }
  const auto targetIt = eventsByEntity.find(targetEntity);
  if (targetIt == eventsByEntity.end() || targetIt->second.empty()) {
    return failPlayerAnimation("gesture-events-missing",
      "entity=" + std::to_string(targetEntity));
  }
  std::vector<GestureDemoEvent> events = targetIt->second;
  std::stable_sort(events.begin(), events.end(),
    [](const GestureDemoEvent& left, const GestureDemoEvent& right) {
      return left.tick < right.tick;
    });

  const auto labelAt = [&anims](std::size_t index) -> const std::string& {
    return anims.sequences[index].label;
  };
  const auto frameCountAt = [&anims](std::size_t index) -> std::int32_t {
    return animationFrameCount(anims, static_cast<std::int32_t>(index));
  };
  const auto usableActionAt = [&anims](std::size_t index) {
    const auto& sequence = anims.sequences[index];
    if (sequence.weights.readable && sequence.weights.sum <= 0.0f) return false;
    if (sequence.animDesc < 0) return false;
    AnimationChannelCensus channels;
    return censusAnimationChannels(anims, sequence.animDesc, channels)
      && channels.ok && channels.animatedBones > 0;
  };
  std::string attackLabel, reloadStartLabel, reloadLoopLabel, reloadEndLabel, flinchLabel;
  const std::int32_t attackSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::AttackPrimary, usableActionAt, &attackLabel);
  const std::int32_t reloadStartSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadStart, usableActionAt, &reloadStartLabel);
  const std::int32_t reloadLoopSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadLoop, usableActionAt, &reloadLoopLabel);
  const std::int32_t reloadEndSequence = choosePlayerActionSequence(anims.sequences.size(),
    labelAt, frameCountAt, PlayerActionKind::ReloadEnd, usableActionAt, &reloadEndLabel);
  std::int32_t flinchFrameCount = 0;
  const std::int32_t flinchSequence = chooseFlinchSequence(anims.sequences.size(),
    labelAt, frameCountAt, &flinchLabel, &flinchFrameCount);

  const auto durationTicksFor = [&anims, tickRate](std::int32_t sequence) -> std::int32_t {
    if (sequence < 0 || static_cast<std::size_t>(sequence) >= anims.sequences.size()) return -1;
    const auto& entry = anims.sequences[static_cast<std::size_t>(sequence)];
    if (entry.animDesc < 0
        || static_cast<std::size_t>(entry.animDesc) >= anims.animations.size()) return -1;
    const auto& anim = anims.animations[static_cast<std::size_t>(entry.animDesc)];
    if (!(anim.fps > 0.0f) || anim.frameCount <= 0) return -1;
    const double ticks = static_cast<double>(anim.frameCount) / anim.fps * tickRate;
    if (!(ticks > 0.0)) return -1;
    return static_cast<std::int32_t>(std::max(1.0, std::ceil(ticks)));
  };

  const auto clipFor = [&](GestureActivity activity, GestureStance stance) -> GestureClipInfo {
    GestureClipInfo info;
    std::int32_t sequence = -1;
    if (activity == GestureActivity::AttackPrimary) {
      sequence = attackSequence;
    } else if (activity == GestureActivity::Reload) {
      sequence = reloadStartSequence;
    } else if (activity == GestureActivity::ReloadLoop) {
      sequence = reloadLoopSequence;
    } else if (activity == GestureActivity::ReloadEnd) {
      sequence = reloadEndSequence;
    } else if (activity >= GestureActivity::FlinchChest
        && activity <= GestureActivity::FlinchRightLeg) {
      sequence = flinchSequence;
    }
    (void)stance;
    (void)flinchFrameCount;
    info.sequence = sequence;
    info.durationTicks = durationTicksFor(sequence);
    // The nine class tables expose one "flinch" sequence, not one per region.
    // Every region therefore resolves to that clip here; the six region
    // ACTIVITY mappings are what the mapping lines below prove. The chest
    // fallback path is exercised by the self-test.
    info.flinchRegionAvailable = flinchSequence >= 0;
    info.flinchChestSequence = flinchSequence;
    info.flinchChestDurationTicks = durationTicksFor(flinchSequence);
    return info;
  };

  std::printf("gesture-replay entity=%d events=%zu model=%s tickRate=%.3f "
    "attack=%d:%s reloadStart=%d:%s reloadLoop=%d:%s reloadEnd=%d:%s flinch=%d:%s\n",
    static_cast<int>(targetEntity), events.size(), modelPath.c_str(), tickRate,
    attackSequence, attackLabel.empty() ? "-" : attackLabel.c_str(),
    reloadStartSequence, reloadStartLabel.empty() ? "-" : reloadStartLabel.c_str(),
    reloadLoopSequence, reloadLoopLabel.empty() ? "-" : reloadLoopLabel.c_str(),
    reloadEndSequence, reloadEndLabel.empty() ? "-" : reloadEndLabel.c_str(),
    flinchSequence, flinchLabel.empty() ? "-" : flinchLabel.c_str());

  // The six FLINCH_* mappings are printed from the table itself, whether or
  // not this recording contains one, so the probe carries the mapping evidence
  // and the recording only adds the observed counts.
  const std::int32_t flinchEvents[] = {kAnimEventFlinchChest, kAnimEventFlinchHead,
    kAnimEventFlinchLeftArm, kAnimEventFlinchRightArm, kAnimEventFlinchLeftLeg,
    kAnimEventFlinchRightLeg};
  std::map<std::int32_t, std::size_t> flinchObserved;
  for (const std::int32_t value : flinchEvents) {
    const GestureIntent intent = gestureIntentForEvent(value, GestureContext{});
    std::printf("gesture-flinch-map event=%d name=%s slot=%s activity=%s "
      "source=multiplayer_animstate.cpp:312-329\n",
      static_cast<int>(value), gestureEventName(value), gestureSlotName(intent.slot),
      gestureActivityName(intent.activity));
  }
  for (const GestureDemoEvent& event : events) {
    if (gestureEventIsFlinch(event.value)) ++flinchObserved[event.value];
  }

  // Pass 1: discover which events start a slot, so the lifecycle lines can be
  // placed at the start, the middle and the end of each one-shot. This is a
  // pure replay on a copy; nothing here is printed.
  GestureContext context;
  GestureLayerState discover;
  std::vector<std::int32_t> checkTicks;
  std::size_t startedCount = 0, restartedCount = 0, replacedCount = 0;
  std::size_t blockedCount = 0, noClipCount = 0, ignoredCount = 0;
  for (const GestureDemoEvent& event : events) {
    const GestureIntent intent = gestureIntentForEvent(event.value, context);
    const GestureClipInfo info = clipFor(intent.activity, intent.stance);
    const GestureEventOutcome outcome = applyGestureEvent(discover, event.tick,
      event.value, context, info);
    if (outcome.started) ++startedCount;
    if (outcome.restarted) ++restartedCount;
    if (outcome.replaced) ++replacedCount;
    if (outcome.flinchBlocked) ++blockedCount;
    if (std::string(outcome.reason) == "no-clip") ++noClipCount;
    if (!outcome.accepted && !outcome.flinchBlocked
        && std::string(outcome.reason) != "no-clip") ++ignoredCount;
    checkTicks.push_back(event.tick);
  }
  for (const auto& slot : discover.slots) {
    if (slot.starts == 0) continue;
    checkTicks.push_back(slot.startTick);
    if (slot.durationTicks > 0) {
      checkTicks.push_back(slot.startTick + slot.durationTicks / 2);
      checkTicks.push_back(slot.startTick + slot.durationTicks);
    }
  }
  std::sort(checkTicks.begin(), checkTicks.end());
  checkTicks.erase(std::unique(checkTicks.begin(), checkTicks.end()), checkTicks.end());

  // Pass 2: replay again in tick order, applying each event at its tick and
  // printing only when a slot's active/activity/cycle state changes.
  GestureLayerState state;
  std::array<GestureSlotReading, kGestureSlotCount> previous{};
  std::array<bool, kGestureSlotCount> havePrevious{};
  std::size_t eventIndex = 0;
  std::size_t slotLines = 0;
  std::size_t finishLines = 0;
  for (const std::int32_t tick : checkTicks) {
    while (eventIndex < events.size() && events[eventIndex].tick <= tick) {
      const GestureDemoEvent& event = events[eventIndex];
      const GestureIntent intent = gestureIntentForEvent(event.value, context);
      const GestureClipInfo info = clipFor(intent.activity, intent.stance);
      const GestureEventOutcome outcome = applyGestureEvent(state, event.tick,
        event.value, context, info);
      std::printf("gesture-event tick=%d value=%d name=%s route=%s slot=%s "
        "activity=%s accepted=%d result=%s reason=%s\n",
        static_cast<int>(event.tick), static_cast<int>(event.value),
        gestureEventName(event.value), gestureRouteName(outcome.route),
        gestureSlotName(outcome.slot), gestureActivityName(outcome.activity),
        outcome.accepted ? 1 : 0,
        outcome.flinchBlocked ? "blocked"
          : (outcome.restarted ? "restart" : (outcome.replaced ? "replace"
            : (outcome.started ? "start" : "drop"))),
        outcome.reason);
      ++eventIndex;
    }
    const GestureFrame frame = advanceGestureLayer(state, tick);
    for (std::size_t slotIndex = 0; slotIndex < kGestureSlotCount; ++slotIndex) {
      const GestureSlotReading& reading = frame.slots[slotIndex];
      const bool changed = !havePrevious[slotIndex]
        || previous[slotIndex].active != reading.active
        || previous[slotIndex].activity != reading.activity
        || std::fabs(previous[slotIndex].cycle - reading.cycle) > 1.0e-6f;
      if (!changed) continue;
      // advanceGestureLayer retires a finished one-shot before it builds the
      // reading, so "finished" is a TRANSITION (was active, now inactive), not
      // a flag on the new reading. Report that transition as state=finish.
      const bool becameInactive = havePrevious[slotIndex]
        && previous[slotIndex].active && !reading.active;
      if (becameInactive) ++finishLines;
      // A finished one-shot was retired before the reading was built, so the
      // line reports the transition: the clip it was playing, and cycle 1.0
      // (the old state's own end) rather than the retired reading's zero.
      const GestureSlotReading& shown = becameInactive ? previous[slotIndex] : reading;
      const float shownCycle = becameInactive ? 1.0f : reading.cycle;
      std::printf("gesture-slot tick=%d slot=%s state=%s activity=%s "
        "sequence=%d cycle=%.3f startTick=%d duration=%d autoKill=%d top=%s active=%zu\n",
        static_cast<int>(tick), gestureSlotName(static_cast<GestureSlot>(slotIndex)),
        becameInactive ? "finish" : (reading.active ? "active" : "idle"),
        gestureActivityName(shown.activity), static_cast<int>(shown.sequence),
        static_cast<double>(shownCycle), static_cast<int>(shown.startTick),
        static_cast<int>(shown.durationTicks), shown.autoKill ? 1 : 0,
        gestureSlotName(frame.top), frame.activeSlots);
      previous[slotIndex] = reading;
      havePrevious[slotIndex] = true;
      ++slotLines;
    }
  }
  // Advance past the last event so the final autokill slots retire and the
  // finish lines are emitted even when they land after the last event.
  if (!checkTicks.empty()) {
    const std::int32_t finalTick = checkTicks.back() + 1;
    const GestureFrame frame = advanceGestureLayer(state, finalTick);
    for (std::size_t slotIndex = 0; slotIndex < kGestureSlotCount; ++slotIndex) {
      const GestureSlotReading& reading = frame.slots[slotIndex];
      if (previous[slotIndex].active && !reading.active) {
        std::printf("gesture-slot tick=%d slot=%s state=finish activity=%s "
          "sequence=%d cycle=%.3f startTick=%d duration=%d autoKill=%d top=%s active=%zu\n",
          static_cast<int>(finalTick), gestureSlotName(static_cast<GestureSlot>(slotIndex)),
          gestureActivityName(previous[slotIndex].activity),
          static_cast<int>(previous[slotIndex].sequence),
          static_cast<double>(previous[slotIndex].cycle),
          static_cast<int>(previous[slotIndex].startTick),
          static_cast<int>(previous[slotIndex].durationTicks),
          previous[slotIndex].autoKill ? 1 : 0,
          gestureSlotName(frame.top), frame.activeSlots);
        ++finishLines;
      }
    }
  }

  std::printf("gesturesum entity=%d events=%zu started=%zu restarted=%zu replaced=%zu "
    "blocked=%zu noClip=%zu ignored=%zu slotLines=%zu finishLines=%zu "
    "flinchObserved=%zu chest=%zu head=%zu leftarm=%zu rightarm=%zu leftleg=%zu rightleg=%zu\n",
    static_cast<int>(targetEntity), events.size(), startedCount, restartedCount,
    replacedCount, blockedCount, noClipCount, ignoredCount, slotLines, finishLines,
    flinchObserved[kAnimEventFlinchChest] + flinchObserved[kAnimEventFlinchHead]
      + flinchObserved[kAnimEventFlinchLeftArm] + flinchObserved[kAnimEventFlinchRightArm]
      + flinchObserved[kAnimEventFlinchLeftLeg] + flinchObserved[kAnimEventFlinchRightLeg],
    flinchObserved[kAnimEventFlinchChest], flinchObserved[kAnimEventFlinchHead],
    flinchObserved[kAnimEventFlinchLeftArm], flinchObserved[kAnimEventFlinchRightArm],
    flinchObserved[kAnimEventFlinchLeftLeg], flinchObserved[kAnimEventFlinchRightLeg]);
  return 0;
}

// --windup-census answers ONE question the windup work depends on: does this
// demo actually carry the minigun spin-up, in both forms it can take?
//
// The animation event is a moment. The server dispatches
// PLAYERANIMEVENT_ATTACK_PRE once from WindUp() ([S] tf_weapon_minigun.cpp:276;
// the wire value is 23, native/include/animation_gesture.h:101), so a census
// can list the exact ticks it fired on.
//
// The state is a property. m_iWeaponState == AC_STATE_STARTFIRING (1) persists
// for the whole spin-up ([S] tf_weapon_minigun.h:27-35; networked per
// tf_weapon_minigun.cpp:51), but a consumer can only read it from a checkpoint
// the entity query resolves, and those are archived and thinned
// (native/include/demo_header.h:403-410). This mode therefore prints both the
// event rows and every archived/live checkpoint row that holds state 1, each
// with the tick range it stays visible for, so a capture can be aimed at a tick
// where the consumer really sees the windup.
//
// The mode is opt-in: without --windup-census the probe prints exactly what it
// printed before.
int windupCensus(int argc, char** argv) {
  using namespace tf2::native;
  std::string demoPath;
  long printLimit = 40;
  bool diag = false;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--windup-census") continue;
    if (argument == "--windup-diag") { diag = true; continue; }
    if (argument == "--demo" && i + 1 < argc) { demoPath = argv[++i]; continue; }
    if (argument == "--windup-limit" && i + 1 < argc) {
      printLimit = std::strtol(argv[++i], nullptr, 10);
      continue;
    }
    return failPlayerAnimation("windup-census-argument", argument);
  }
  if (demoPath.empty()) return failPlayerAnimation("demo-missing-argument", "");
  if (printLimit < 0 || printLimit > 200000) {
    return failPlayerAnimation("windup-census-limit", std::to_string(printLimit));
  }
  const std::size_t limit = static_cast<std::size_t>(printLimit);

  DemoHeader header;
  if (!parseDemoHeaderFile(std::filesystem::path(demoPath), header)) {
    return failPlayerAnimation("demo-unreadable", demoPath);
  }
  DemoIndex index;
  if (!indexDemoFile(std::filesystem::path(demoPath), header, index)) {
    return failPlayerAnimation("demo-index-failed", demoPath);
  }
  DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  if (!scanKnownDemoMessages(std::filesystem::path(demoPath), index, summary)) {
    return failPlayerAnimation("demo-scan-failed", demoPath);
  }

  const std::size_t classCount = summary.serverClassNames.size();
  // A scan that does not replay the signon stream leaves serverClassNames empty
  // (readClassInfo in native/src/demo_header_net.cpp:757-780 only fills it for
  // the packets it sees). The server class table is still present as the parsed
  // schemas, so the id resolves the same way the tick audit resolves it
  // (native/src/demo_tick_audit.cpp:111-121).
  const auto className = [&summary, classCount](std::int32_t classId) -> const char* {
    if (classId < 0) return "";
    const auto index = static_cast<std::size_t>(classId);
    if (index < classCount && !summary.serverClassNames[index].empty()) {
      return summary.serverClassNames[index].c_str();
    }
    for (const auto& schema : summary.serverClassSchemas) {
      if (schema.id == classId) return schema.name.c_str();
    }
    return "";
  };
  // Property names arrive bare or DataTable-qualified ("DT_TFMinigun.m_..."), so
  // the match is exact-or-dot-suffix, the same rule readInt uses
  // (native/src/gameplay_effects.cpp:19-39).
  const auto propertyInt = [](const EntityState& state, const char* key, std::int64_t& out) -> bool {
    const std::size_t keyLength = std::strlen(key);
    for (const auto& entry : state.properties) {
      const std::string& name = entry.first;
      bool matches = name.size() == keyLength && name.compare(0, keyLength, key) == 0;
      if (!matches && name.size() > keyLength + 1) {
        matches = name.compare(name.size() - keyLength, keyLength, key) == 0
          && name[name.size() - keyLength - 1] == '.';
      }
      if (!matches) continue;
      const EntityPropertyValue& value = entry.second;
      if (value.type == SendPropType::Int) { out = value.intValue; return true; }
      if (value.type == SendPropType::Float && std::isfinite(value.x)) {
        out = static_cast<std::int64_t>(value.x);
        return true;
      }
      return false;
    }
    return false;
  };
  // m_vecOrigin and m_angEyeAngles are Vector props in a demo snapshot.
  const auto propertyVec3 = [](const EntityState& state, const char* key,
      float (&out)[3]) -> bool {
    const std::size_t keyLength = std::strlen(key);
    for (const auto& entry : state.properties) {
      const std::string& name = entry.first;
      bool matches = name.size() == keyLength && name.compare(0, keyLength, key) == 0;
      if (!matches && name.size() > keyLength + 1) {
        matches = name.compare(name.size() - keyLength, keyLength, key) == 0
          && name[name.size() - keyLength - 1] == '.';
      }
      if (!matches) continue;
      const EntityPropertyValue& value = entry.second;
      if (value.type != SendPropType::Vector && value.type != SendPropType::VectorXY) {
        return false;
      }
      out[0] = value.x;
      out[1] = value.y;
      out[2] = value.type == SendPropType::Vector ? value.z : 0.0f;
      return true;
    }
    return false;
  };

  // 1) the event form: PLAYERANIMEVENT_ATTACK_PRE (23) rows.
  std::map<std::int32_t, std::size_t> attackPreByEntity;
  std::size_t attackPreRows = 0, attackPrePrinted = 0;
  for (const auto& event : summary.tempEntityEvents) {
    if (event.className != "CTEPlayerAnimEvent" || !event.hasPlayer || !event.hasEvent) continue;
    if (event.event != 23) continue;
    const std::int32_t entity = static_cast<std::int32_t>(
      static_cast<std::uint32_t>(event.player) & 0x7ffu);
    if (entity == 0 || entity == 0x7ff) continue;
    ++attackPreRows;
    ++attackPreByEntity[entity];
    if (attackPrePrinted < limit) {
      std::printf("windup-event23 tick=%d entity=%d\n", event.tick, entity);
      ++attackPrePrinted;
    }
  }

  // 2) the state form: every checkpoint the query can resolve, in tick order.
  struct CensusCheckpoint {
    std::int32_t tick = 0;
    const std::vector<EntityState>* states = nullptr;
  };
  std::vector<CensusCheckpoint> checkpoints;
  checkpoints.reserve(summary.entityHistoryArchive.size()
    + summary.entityHistoryCheckpoints.size());
  for (const auto& checkpoint : summary.entityHistoryArchive) {
    checkpoints.push_back({checkpoint.tick, &checkpoint.states});
  }
  const std::size_t archiveRows = checkpoints.size();
  for (const auto& checkpoint : summary.entityHistoryCheckpoints) {
    checkpoints.push_back({checkpoint.tick, &checkpoint.states});
  }
  std::stable_sort(checkpoints.begin(), checkpoints.end(),
    [](const CensusCheckpoint& left, const CensusCheckpoint& right) {
      return left.tick < right.tick;
    });
  std::vector<CensusCheckpoint> rows;
  rows.reserve(checkpoints.size());
  for (const auto& checkpoint : checkpoints) {
    if (!rows.empty() && rows.back().tick == checkpoint.tick) continue;
    rows.push_back(checkpoint);
  }

  std::map<std::int64_t, std::size_t> stateCounts;
  std::vector<std::int64_t> windingOwners;
  std::size_t minigunRows = 0, minigunCheckpoints = 0, windingRows = 0, windingPrinted = 0;
  std::int32_t firstCheckpoint = -1, lastCheckpoint = -1;
  for (std::size_t row = 0; row < rows.size(); ++row) {
    const CensusCheckpoint& checkpoint = rows[row];
    if (firstCheckpoint < 0) firstCheckpoint = checkpoint.tick;
    lastCheckpoint = checkpoint.tick;
    bool foundMinigun = false;
    const std::int32_t windowEnd = row + 1 < rows.size() ? rows[row + 1].tick : checkpoint.tick;
    for (std::size_t slot = 0; slot < checkpoint.states->size(); ++slot) {
      const EntityState& state = (*checkpoint.states)[slot];
      if (std::strcmp(className(state.classId), "CTFMinigun") != 0) continue;
      std::int64_t weaponState = 0;
      if (!propertyInt(state, "m_iWeaponState", weaponState)) continue;
      foundMinigun = true;
      ++minigunRows;
      ++stateCounts[weaponState];
      if (weaponState != 1) continue;
      ++windingRows;
      std::int64_t handle = 0;
      std::int64_t owner = -1;
      if (propertyInt(state, "m_hOwnerEntity", handle) || propertyInt(state, "m_hOwner", handle)) {
        owner = static_cast<std::int32_t>(static_cast<std::uint32_t>(handle) & 0x7ffu);
      }
      if (owner >= 0) {
        bool known = false;
        for (const std::int64_t existing : windingOwners) {
          if (existing == owner) { known = true; break; }
        }
        if (!known) windingOwners.push_back(owner);
      }
      // The owner's origin and eye yaw, so a product capture can aim a free
      // camera at the body. A checkpoint's states vector is indexed by entity,
      // the same indexing the product's snapshot uses.
      float origin[3]{};
      float eyeYaw = 0.0f;
      bool hasOrigin = false, hasEyeYaw = false;
      if (owner >= 0 && static_cast<std::size_t>(owner) < checkpoint.states->size()) {
        const EntityState& ownerState =
          (*checkpoint.states)[static_cast<std::size_t>(owner)];
        if (std::strcmp(className(ownerState.classId), "CTFPlayer") == 0) {
          hasOrigin = propertyVec3(ownerState, "m_vecOrigin", origin);
          float eye[3]{};
          if (propertyVec3(ownerState, "m_angEyeAngles", eye)) {
            eyeYaw = eye[1];
            hasEyeYaw = true;
          }
        }
      }
      if (windingPrinted < limit) {
        std::printf("windup-window checkpoint=%d until=%d entity=%zu owner=%lld state=1 "
          "origin=%.1f,%.1f,%.1f yaw=%.1f hasOrigin=%d hasYaw=%d\n",
          checkpoint.tick, windowEnd, slot, static_cast<long long>(owner),
          origin[0], origin[1], origin[2], eyeYaw,
          hasOrigin ? 1 : 0, hasEyeYaw ? 1 : 0);
        ++windingPrinted;
      }
    }
    if (foundMinigun) ++minigunCheckpoints;
  }

  std::size_t matchedOwners = 0;
  for (const auto& entry : attackPreByEntity) {
    for (const std::int64_t owner : windingOwners) {
      if (owner == static_cast<std::int64_t>(entry.first)) { ++matchedOwners; break; }
    }
  }
  if (diag) {
    std::printf("windup-diag classCount=%zu schemas=%zu rows=%zu\n",
      classCount, summary.serverClassSchemas.size(), rows.size());
    for (std::size_t diagIndex = 0; diagIndex < classCount && diagIndex < 8; ++diagIndex) {
      std::printf("windup-diag-name index=%zu name=%s\n", diagIndex,
        summary.serverClassNames[diagIndex].c_str());
    }
    std::size_t emptySchemaNames = 0;
    for (std::size_t schemaIndex = 0; schemaIndex < summary.serverClassSchemas.size(); ++schemaIndex) {
      const auto& schema = summary.serverClassSchemas[schemaIndex];
      if (schema.name.empty()) ++emptySchemaNames;
      if (schemaIndex < 5) {
        std::printf("windup-diag-schema head=%zu id=%u name=%s table=%s\n", schemaIndex,
          static_cast<unsigned>(schema.id), schema.name.c_str(), schema.dataTable.c_str());
      }
      if (schema.id == 234) {
        std::printf("windup-diag-schema-minigun id=%u name=%s table=%s\n",
          static_cast<unsigned>(schema.id), schema.name.c_str(), schema.dataTable.c_str());
      }
      const std::string& name = schema.name;
      if (name.find("Minigun") == std::string::npos && name.find("Weapon") == std::string::npos
          && name.find("Player") == std::string::npos) continue;
      std::printf("windup-diag-class id=%u name=%s table=%s\n", schema.id,
        name.c_str(), schema.dataTable.c_str());
    }
    std::printf("windup-diag-classinfo classCount=%zu dataTableServerClassCount=%zu "
      "classCreateOnClient=%d emptySchemaNames=%zu\n",
      classCount, summary.dataTableServerClassCount,
      summary.classCreateOnClient ? 1 : 0, emptySchemaNames);
    std::map<std::string, std::size_t> nameHistogram;
    std::size_t stateRows = 0, emptyRows = 0, weaponPropRows = 0, weaponPropPrinted = 0;
    std::size_t classIdsSeen = 0;
    for (const auto& row : rows) {
      ++stateRows;
      if (row.states->empty()) { ++emptyRows; continue; }
      for (std::size_t slot = 0; slot < row.states->size(); ++slot) {
        const EntityState& state = (*row.states)[slot];
        if (state.classId < 0) continue;
        ++classIdsSeen;
        ++nameHistogram[className(state.classId)];
        bool weaponProp = false;
        for (const auto& entry : state.properties) {
          const std::string& key = entry.first;
          if (key.size() >= 14 && key.compare(key.size() - 14, 14, "m_iWeaponState") == 0) {
            weaponProp = true;
            break;
          }
        }
        if (!weaponProp) continue;
        ++weaponPropRows;
        if (weaponPropPrinted < 12) {
          std::int64_t weaponState = -1;
          propertyInt(state, "m_iWeaponState", weaponState);
          std::printf("windup-diag-weaponprop tick=%d slot=%zu classId=%d name=%s state=%lld\n",
            row.tick, slot, state.classId, className(state.classId),
            static_cast<long long>(weaponState));
          ++weaponPropPrinted;
        }
      }
    }
    std::printf("windup-diag-states rows=%zu empty=%zu classSlots=%zu nameKinds=%zu weaponPropRows=%zu\n",
      stateRows, emptyRows, classIdsSeen, nameHistogram.size(), weaponPropRows);
    std::vector<std::pair<std::size_t, std::string>> histogram;
    histogram.reserve(nameHistogram.size());
    for (const auto& entry : nameHistogram) histogram.push_back({entry.second, entry.first});
    std::sort(histogram.begin(), histogram.end(),
      [](const std::pair<std::size_t, std::string>& left,
         const std::pair<std::size_t, std::string>& right) {
        if (left.first != right.first) return left.first > right.first;
        return left.second < right.second;
      });
    for (std::size_t histIndex = 0; histIndex < histogram.size() && histIndex < 25; ++histIndex) {
      std::printf("windup-diag-hist rank=%zu count=%zu name=%s\n", histIndex,
        histogram[histIndex].first, histogram[histIndex].second.c_str());
    }
  }

  std::printf("windup-census demo=%s checkpoints=%zu archive=%zu live=%zu "
    "firstCheckpoint=%d lastCheckpoint=%d printLimit=%zu\n",
    demoPath.c_str(), rows.size(), archiveRows,
    summary.entityHistoryCheckpoints.size(), firstCheckpoint, lastCheckpoint, limit);
  std::printf("windupsum event23=%zu event23Entities=%zu minigunRows=%zu minigunCheckpoints=%zu "
    "windingRows=%zu windingOwners=%zu matchedEntities=%zu",
    attackPreRows, attackPreByEntity.size(), minigunRows, minigunCheckpoints,
    windingRows, windingOwners.size(), matchedOwners);
  for (const auto& entry : stateCounts) {
    std::printf(" state%lld=%zu", static_cast<long long>(entry.first), entry.second);
  }
  std::printf("\n");
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--self-test") return selfTest();
  if (argc == 2 && std::string(argv[1]) == "--matcher-selftest") return matcherSelfTest();
  if (argc == 2 && std::string(argv[1]) == "--helper-skin-selftest") return helperSkinSelfTest();
  if (argc == 2 && std::string(argv[1]) == "--sequence-transition-selftest") return sequenceTransitionSelfTest();
  if (argc == 2 && std::string(argv[1]) == "--entity-id-selftest") return entityIdSelfTest();
  if (argc == 2 && std::string(argv[1]) == "--posegrid-selftest") return poseGridSelfTest();
  if (argc >= 2 && std::string(argv[1]) == "--root-diagnose-selftest") {
    return tf2::native::probe::rootDiagnoseSelfTest(argc == 3 && std::string(argv[2]) == "--require-product");
  }
  if (argc == 2 && std::string(argv[1]) == "--pose-math-selftest") return poseMathSelfTest();
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--root-diagnose") return tf2::native::probe::rootDiagnose(argc, argv);
    if (std::string(argv[i]) == "--lod-report") return lodReport(argc, argv);
    if (std::string(argv[i]) == "--player-animation-test") return playerAnimationTest(argc, argv);
    if (std::string(argv[i]) == "--player-animation-event-census") return playerAnimationEventCensus(argc, argv);
    if (std::string(argv[i]) == "--gesture-replay") return gestureReplay(argc, argv);
    if (std::string(argv[i]) == "--windup-census") return windupCensus(argc, argv);
    if (std::string(argv[i]) == "--animation-delta-matrix") return animationDeltaMatrixTest(argc, argv);
  }
  if (argc != 2) {
    std::cerr << "usage: model_pose_probe <model.mdl> | --self-test | --posegrid-selftest"
      << " | --pose-math-selftest"
      << " | --animation-delta-matrix --tf-root <tf> --model <model.mdl> [--tick N]"
      << " [--tick-rate HZ] [--dump-bones]"
      << " | --player-animation-test --tf-root <tf> --model <model.mdl>"
      << " [--sequence N] [--idle-sequence N] [--moving-sequence N]"
      << " [--dump-bone-usage]"
      << " | --gesture-replay --tf-root <tf> --model <model.mdl> --demo <demo.dem>"
      << " [--entity N] [--tick-rate HZ]"
      << " [--demo <demo.dem> --motion-window <first>,<last>]"
      << " | --windup-census --demo <demo.dem> [--windup-limit N] [--windup-diag]\n";
    return 2;
  }
  auto inspection = tf2::native::ModelLoader::inspect(
    std::filesystem::u8path(argv[1]));
  std::size_t invalidParents = 0;
  std::size_t invalidAttachments = 0;
  std::size_t invalidAttachmentAxes = 0;
  std::size_t invalidPoseToBone = 0;
  for (const auto& bone : inspection.metadata.bones) {
    if (bone.parent < -1 || bone.parent >= static_cast<std::int32_t>(inspection.metadata.bones.size())
        || !finite3(bone.position)) ++invalidParents;
    if (!bone.poseToBoneValid) ++invalidPoseToBone;
  }
  for (const auto& attachment : inspection.metadata.attachments) {
    if (attachment.bone < 0 || attachment.bone >= static_cast<std::int32_t>(inspection.metadata.bones.size())
        || !finite3(attachment.origin)) ++invalidAttachments;
    if (!finite3(attachment.axisX) || !finite3(attachment.axisY) || !finite3(attachment.axisZ)
        || length3(attachment.axisX) < 0.5f || length3(attachment.axisY) < 0.5f
        || length3(attachment.axisZ) < 0.5f) ++invalidAttachmentAxes;
  }
  const bool mdlReadable = inspection.mdl.signatureValid && inspection.metadata.valid;
  std::string bindPoseError;
  auto poseMetadata = inspection.metadata;
  const bool bindPoseReady = !poseMetadata.indices.empty()
    && tf2::native::ModelLoader::buildBindPoseMesh(poseMetadata, 0, bindPoseError);
  std::array<float, 3> referencePosition{};
  std::string referenceSkinError;
  const bool cpuSkinReferenceReady = bindPoseReady && !poseMetadata.bindPoseVertices.empty()
    && tf2::native::ModelLoader::cpuSkinVertexReference(inspection.metadata, poseMetadata.bindPoseVertices.front(), referencePosition, referenceSkinError);
  std::size_t invalidBindPoseWeights = 0;
  std::size_t invalidBindPoseBoneIndices = 0;
  std::size_t bindPoseWeightedVertices = 0;
  for (const auto& vertex : poseMetadata.bindPoseVertices) {
    const float weightSum = vertex.weights[0] + vertex.weights[1] + vertex.weights[2];
    if (!std::isfinite(weightSum) || weightSum < 0.99f || weightSum > 1.01f
        || !std::isfinite(vertex.weights[0]) || !std::isfinite(vertex.weights[1])
        || !std::isfinite(vertex.weights[2])) {
      ++invalidBindPoseWeights;
    }
    if (vertex.boneCount > 0) ++bindPoseWeightedVertices;
    for (std::size_t i = 0; i < vertex.boneCount && i < vertex.boneIndices.size(); ++i) {
      if (vertex.boneIndices[i] >= inspection.metadata.boneCount) {
        ++invalidBindPoseBoneIndices;
        break;
      }
    }
  }
  const bool posePreflight = mdlReadable && inspection.vvd.signatureValid
    && inspection.metadata.bones.size() > 0 && bindPoseReady;
  const bool passed = mdlReadable && invalidParents == 0 && invalidAttachments == 0
    && invalidAttachmentAxes == 0;
  const char* viewModelStatus = inspection.viewModelStatus == tf2::native::ModelFeatureStatus::Available ? "available"
    : inspection.viewModelStatus == tf2::native::ModelFeatureStatus::Missing ? "missing" : "unknown";
  std::cout << "{\"mdlReadable\":" << (mdlReadable ? "true" : "false")
    << ",\"bones\":" << inspection.metadata.bones.size()
    << ",\"mdlVersion\":" << inspection.metadata.version
    << ",\"boneStride\":" << inspection.metadata.boneStride
    << ",\"poseToBoneOffset\":" << inspection.metadata.poseToBoneOffset
    << ",\"sequenceFrameCountAvailable\":" << (inspection.metadata.sequenceFrameCountAvailable ? "true" : "false")
    << ",\"sequenceDecodeReason\":\"" << inspection.metadata.sequenceDecodeReason << "\""
    << ",\"attachments\":" << inspection.metadata.attachments.size()
    << ",\"bodyParts\":" << inspection.metadata.bodyParts.size()
    << ",\"invalidParents\":" << invalidParents
    << ",\"invalidAttachments\":" << invalidAttachments
    << ",\"invalidAttachmentAxes\":" << invalidAttachmentAxes
    << ",\"invalidPoseToBone\":" << invalidPoseToBone
    << ",\"companionSetComplete\":" << (inspection.renderableResourceSet ? "true" : "false")
    << ",\"posePreflight\":" << (posePreflight ? "true" : "false")
    << ",\"skinningVertexCount\":" << inspection.metadata.skinningVertexCount
    << ",\"invalidSkinVertexCount\":" << inspection.metadata.invalidSkinVertexCount
    << ",\"skinningDataAvailable\":" << (inspection.metadata.skinningDataAvailable ? "true" : "false")
    << ",\"bindPoseMatricesAvailable\":" << (inspection.metadata.bindPoseMatricesAvailable ? "true" : "false")
    << ",\"skinningBlockedReason\":\"" << inspection.metadata.skinningBlockedReason << "\""
    << ",\"bindPoseSkinningAttributes\":" << poseMetadata.bindPoseVertices.size()
    << ",\"bindPoseVertexCount\":" << poseMetadata.bindPoseVertexCount
    << ",\"vtxIndexCount\":" << inspection.metadata.vtxDiagnostics.vtxIndexCount
    << ",\"vtxDescriptorCount\":" << inspection.metadata.vtxDiagnostics.vtxDescriptorCount
    << ",\"vtxOutOfBoundsCount\":" << inspection.metadata.vtxDiagnostics.vtxOutOfBoundsCount
    << ",\"vtxDegenerateTriangleCount\":" << inspection.metadata.vtxDiagnostics.vtxDegenerateTriangleCount
    << ",\"bindPoseReady\":" << (bindPoseReady ? "true" : "false")
    << ",\"bindPoseWeightedVertices\":" << bindPoseWeightedVertices
    << ",\"invalidBindPoseWeights\":" << invalidBindPoseWeights
    << ",\"invalidBindPoseBoneIndices\":" << invalidBindPoseBoneIndices
    << ",\"bindPoseSkinningAttributesValid\":" << (bindPoseReady && invalidBindPoseWeights == 0 && invalidBindPoseBoneIndices == 0 ? "true" : "false")
    << ",\"skinMatricesUploaded\":false"
    << ",\"vertexWeightsApplied\":false"
    << ",\"cpuSkinReferenceReady\":" << (cpuSkinReferenceReady ? "true" : "false")
    << ",\"gpuSkinning\":\"missing\",\"viewModel\":\"" << viewModelStatus << "\""
    << ",\"viewModelResourceDetected\":" << (inspection.viewModelPathDetected ? "true" : "false")
    << ",\"viewModelResourceSetComplete\":" << (inspection.renderableResourceSet && inspection.viewModelPathDetected ? "true" : "false")
    << ",\"viewModelPathDetected\":" << (inspection.viewModelPathDetected ? "true" : "false") << "}\n";
  return passed ? 0 : 1;
}

