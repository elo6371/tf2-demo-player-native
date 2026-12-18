#include "wearable_pose.h"

#include "animation_binding.h"

#include <cmath>
#include <cstdio>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace tf2::native {
namespace {

constexpr std::array<float, 16> kIdentityColumnMajor = {
  1.0f, 0.0f, 0.0f, 0.0f,
  0.0f, 1.0f, 0.0f, 0.0f,
  0.0f, 0.0f, 1.0f, 0.0f,
  0.0f, 0.0f, 0.0f, 1.0f,
};

bool finiteTransform(const std::array<float, 12>& m) {
  for (const float value : m) {
    if (!std::isfinite(value)) return false;
  }
  return true;
}

bool finiteColumnMajor(const std::array<float, 16>& m) {
  for (const float value : m) {
    if (!std::isfinite(value)) return false;
  }
  return true;
}

// THE INVERSE-BIND TRAP, twice paid for. poseToBone maps MODEL space into BONE
// space, so a bone's FRAME in model space is its inverse -- that is the right
// reading for a bone whose parent frame you hold (native/src/animation_binding.cpp:1366-1397),
// and it is the WRONG reading here. The skinning formula the body itself uses is
//
//   skin[i] = boneModel[i] * poseToBone[i]
//
// with poseToBone taken as stored (native/src/animation_binding.cpp:1400). The
// substitution this module makes is only the FIRST factor: the owner's frame
// replaces the wearable's own boneModel. The second factor must stay the raw
// poseToBone, because it is what carries the wearable's Y-up bind mesh into that
// bone's space.
//
// Inverting it here made every merged bone land at owner*inverse(poseToBone),
// i.e. the owner translation came out as (T - t) instead of (T + t): measured on
// cp_snakewater tick 64161 the hood's six bones landed 50-90 units from the body
// (bip_spine_3 at -50.87,21.18,26.62 against the owner's 4.46,-1.39,62.71) and
// the skinned pieces sprayed white triangles across the frame. The self-test
// below pins the sign of that translation so it cannot come back.

}  // namespace

std::vector<WearableBoneBinding> wearableBoneBindings(const std::vector<ModelBone>& bones) {
  std::vector<WearableBoneBinding> out;
  out.reserve(bones.size());
  for (const ModelBone& bone : bones) {
    WearableBoneBinding binding;
    binding.name = bone.name;
    binding.parent = bone.parent;
    binding.poseToBone = bone.poseToBone;
    binding.poseToBoneValid = bone.poseToBoneValid;
    out.push_back(std::move(binding));
  }
  return out;
}

WearableBoneMerge buildWearableBoneMatrices(
    const std::vector<WearableBoneBinding>& wearableBones,
    const std::vector<std::string>& ownerBoneNames,
    const std::vector<std::array<float, 12>>& ownerBoneModelMatrices) {
  WearableBoneMerge merge;
  merge.bones = wearableBones.size();
  if (wearableBones.empty()) {
    merge.reason = "no-render-bones";
    return merge;
  }
  // The owner's pose is what makes the merge possible at all. A body that was
  // not sampled this frame -- budget-dropped, off camera, bind-pose only -- has
  // no bone frames, and there is no second-best answer: the piece is not drawn.
  if (ownerBoneNames.empty() || ownerBoneModelMatrices.empty()
      || ownerBoneNames.size() != ownerBoneModelMatrices.size()) {
    merge.reason = "owner-pose-unavailable";
    return merge;
  }

  // Name -> index. First occurrence wins, which is the rule every other
  // name-matching site in this codebase applies (a duplicate bone name is an
  // asset defect, and taking the last would silently pick a different one
  // depending on iteration order).
  thread_local std::unordered_map<std::string_view, std::size_t> ownerIndexByName;
  ownerIndexByName.clear();
  if (ownerIndexByName.bucket_count() < ownerBoneNames.size() * 2) {
    ownerIndexByName.reserve(ownerBoneNames.size() * 2);
  }
  for (std::size_t i = 0; i < ownerBoneNames.size(); ++i) {
    if (ownerBoneNames[i].empty()) continue;
    ownerIndexByName.emplace(std::string_view(ownerBoneNames[i]), i);
  }

  merge.matrices.assign(wearableBones.size(), kIdentityColumnMajor);
  std::vector<bool> followsOwner(wearableBones.size(), false);
  bool hasFallbackSkin = false;
  std::array<float, 16> fallbackSkin = kIdentityColumnMajor;
  for (std::size_t i = 0; i < wearableBones.size(); ++i) {
    const WearableBoneBinding& bone = wearableBones[i];
    if (!bone.poseToBoneValid || !finiteTransform(bone.poseToBone)) {
      ++merge.invalidBones;
      continue;
    }
    const auto& ownInverseBind = bone.poseToBone;
    const auto found = bone.name.empty() ? ownerIndexByName.end()
                                         : ownerIndexByName.find(std::string_view(bone.name));
    if (found == ownerIndexByName.end()) {
      const auto parent = static_cast<std::size_t>(bone.parent);
      if (parent < i && followsOwner[parent]) {
        merge.matrices[i] = merge.matrices[parent];
        followsOwner[i] = true;
        ++merge.mergedBones;
      } else {
        ++merge.bindPoseBones;
      }
      continue;
    }
    // The substitution that makes this a merge: the OWNER's model-space frame
    // for the bone of the same name replaces the wearable's own, and the
    // wearable's inverse bind still maps its bind-pose vertices into that
    // frame's space.
    const auto& ownerFrame = ownerBoneModelMatrices[found->second];
    if (!finiteTransform(ownerFrame)) {
      ++merge.invalidBones;
      continue;
    }
    const auto skin = multiplyTransforms(ownerFrame, ownInverseBind);
    const std::array<float, 16> columnMajor = {
      skin[0], skin[4], skin[8], 0.0f,
      skin[1], skin[5], skin[9], 0.0f,
      skin[2], skin[6], skin[10], 0.0f,
      skin[3], skin[7], skin[11], 1.0f,
    };
    if (!finiteColumnMajor(columnMajor)) {
      // One non-finite element rejects the renderer's WHOLE bone upload
      // (Renderer::uploadBoneMatrices, native/src/native_renderer_entity.cpp:78-86),
      // which would take every skinned body in the frame with it. Drop this bone to
      // identity and count.
      ++merge.invalidBones;
      continue;
    }
    merge.matrices[i] = columnMajor;
    if (!hasFallbackSkin) {
      fallbackSkin = columnMajor;
      hasFallbackSkin = true;
    }
    followsOwner[i] = true;
    ++merge.mergedBones;
  }
  if (hasFallbackSkin && merge.bindPoseBones > 0 && merge.mergedBones > merge.bindPoseBones) {
    for (std::size_t i = 0; i < wearableBones.size(); ++i) {
      if (!followsOwner[i]) {
        const auto parent = static_cast<std::size_t>(wearableBones[i].parent);
        merge.matrices[i] = (parent < i && followsOwner[parent]) ? merge.matrices[parent] : fallbackSkin;
      }
    }
  }
  merge.ownerPoseAvailable = true;
  merge.reason = merge.mergedBones == 0 ? "no-bone-name-matched"
                : merge.bindPoseBones == 0 && merge.invalidBones == 0 ? "merged"
                : "merged-partial";
  return merge;
}

// ------------------------------------------------------------------ self-test
namespace {

bool closeTo(float a, float b, float tolerance) {
  return std::fabs(a - b) <= tolerance;
}

}  // namespace

std::size_t runWearablePoseSelftest(std::vector<std::string>& report) {
  std::size_t failures = 0;
  const auto check = [&](bool ok, const char* name) {
    if (!ok) ++failures;
    char line[192];
    std::snprintf(line, sizeof(line), "wearable_pose_selftest\t%s\t%s", name,
                  ok ? "PASS" : "FAIL");
    report.emplace_back(line);
  };

  const std::array<float, 12> identity12 = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

  // 1. An identity owner frame gives back the wearable's own inverse bind, taken
  //    AS STORED. The skinning formula is ownerFrame * poseToBone
  //    (native/src/animation_binding.cpp:1400), so with an identity owner the
  //    product IS poseToBone -- translation included, sign included. This case
  //    used to expect its INVERSE, which is the defect that flung every cosmetic
  //    50-90 units off the body; the translation sign here is the pin.
  {
    WearableBoneBinding bone;
    bone.name = "bip_head";
    bone.poseToBone = {1, 0, 0, -4.0f, 0, 1, 0, -8.0f, 0, 0, 1, -2.0f};
    bone.poseToBoneValid = true;
    const auto merge = buildWearableBoneMatrices({bone}, {"bip_head"}, {identity12});
    const std::array<float, 16> expected = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -4.0f, -8.0f, -2.0f, 1};
    bool same = merge.ownerPoseAvailable && merge.matrices.size() == 1;
    for (std::size_t k = 0; same && k < 16; ++k) same = closeTo(merge.matrices[0][k], expected[k], 1e-5f);
    check(same, "identity-owner-reproduces-inverse-bind");
    check(merge.mergedBones == 1 && merge.bindPoseBones == 0 && merge.invalidBones == 0,
          "identity-owner-counts-merged");
  }

  // 1b. THE REGRESSION THAT MATTERS: the owner's translation and the wearable's
  //     inverse-bind translation must ADD, not subtract. owner = +10 on Y,
  //     poseToBone = -3 on Y => the bone lands at +7. The buggy algebra
  //     (owner * inverse(poseToBone)) produced 10 - (-3) = 13 here, and on real
  //     assets it put bones 50-90 units off the body.
  {
    WearableBoneBinding bone;
    bone.name = "bip_neck";
    bone.poseToBone = {1, 0, 0, 0.0f, 0, 1, 0, -3.0f, 0, 0, 1, 0.0f};
    bone.poseToBoneValid = true;
    std::array<float, 12> owner = identity12;
    owner[7] = 10.0f;
    const auto merge = buildWearableBoneMatrices({bone}, {"bip_neck"}, {owner});
    const bool adds = merge.matrices.size() == 1
      && closeTo(merge.matrices[0][13], 7.0f, 1e-5f);
    check(adds, "owner-and-inverse-bind-translations-add");
    // And explicitly NOT the subtractive answer the defect produced.
    check(!(merge.matrices.size() == 1 && closeTo(merge.matrices[0][13], 13.0f, 1e-5f)),
          "owner-and-inverse-bind-translations-do-not-subtract");
  }

  // 2. The owner's TRANSLATION lands in the last column of the column-major
  //    matrix -- the layout check. A row-major 3x4 uploaded raw would put the
  //    translation at 3/7/11 and transpose the rotation.
  {
    WearableBoneBinding bone;
    bone.name = "bip_head";
    bone.poseToBone = identity12;
    bone.poseToBoneValid = true;
    std::array<float, 12> owner = identity12;
    owner[3] = 1.0f; owner[7] = 2.0f; owner[11] = 3.0f;
    const auto merge = buildWearableBoneMatrices({bone}, {"bip_head"}, {owner});
    const bool placed = merge.matrices.size() == 1
      && closeTo(merge.matrices[0][12], 1.0f, 1e-5f)
      && closeTo(merge.matrices[0][13], 2.0f, 1e-5f)
      && closeTo(merge.matrices[0][14], 3.0f, 1e-5f)
      && closeTo(merge.matrices[0][15], 1.0f, 1e-5f)
      && closeTo(merge.matrices[0][3], 0.0f, 1e-5f);
    check(placed, "owner-translation-is-last-column");
  }

  // 3. Bones are matched BY NAME, not by index. Reversing the owner's table must
  //    not move which frame the wearable bone receives.
  {
    WearableBoneBinding a;
    a.name = "bip_head"; a.poseToBone = identity12; a.poseToBoneValid = true;
    WearableBoneBinding b;
    b.name = "bip_pelvis"; b.poseToBone = identity12; b.poseToBoneValid = true;
    std::array<float, 12> headFrame = identity12; headFrame[7] = 10.0f;
    std::array<float, 12> pelvisFrame = identity12; pelvisFrame[7] = -10.0f;
    // Order on the owner side: pelvis first, head second.
    const auto merge = buildWearableBoneMatrices(
      {a, b}, {"bip_pelvis", "bip_head"}, {pelvisFrame, headFrame});
    const bool byName = merge.matrices.size() == 2
      && closeTo(merge.matrices[0][13], 10.0f, 1e-5f)
      && closeTo(merge.matrices[1][13], -10.0f, 1e-5f);
    check(byName, "matched-by-name-not-index");
  }

  // 4. A bone the owner does not name stays in the wearable's own bind pose and
  //    is counted, never silently merged.
  {
    WearableBoneBinding named;
    named.name = "bip_head"; named.poseToBone = identity12; named.poseToBoneValid = true;
    WearableBoneBinding unnamed;
    unnamed.name = "hat_ribbon_04"; unnamed.poseToBone = identity12; unnamed.poseToBoneValid = true;
    const auto merge = buildWearableBoneMatrices({named, unnamed}, {"bip_head"}, {identity12});
    check(merge.bindPoseBones == 1 && merge.mergedBones == 1,
          "unmatched-bone-counted-as-bind-pose");
    check(merge.matrices.size() == 2
          && closeTo(merge.matrices[1][0], 1.0f, 1e-5f)
          && closeTo(merge.matrices[1][12], 0.0f, 1e-5f),
          "unmatched-bone-keeps-bind-frame");
    check(std::string(merge.reason) == "merged-partial", "partial-merge-reason");
  }

  {
    WearableBoneBinding root;
    root.name = "bip_head";
    root.poseToBone = identity12;
    root.poseToBoneValid = true;
    WearableBoneBinding child = root;
    child.name = "ribbon";
    child.parent = 0;
    child.poseToBone[3] = -5.0f;
    WearableBoneBinding tip = child;
    tip.name = "ribbon_tip";
    tip.parent = 1;
    tip.poseToBone[3] = -9.0f;
    const std::array<float, 12> posedHead = {0,-1,0,17, 1,0,0,4, 0,0,1,65};
    const auto merge = buildWearableBoneMatrices({root, child, tip}, {"bip_head"}, {posedHead});
    check(merge.matrices.size() == 3 && merge.mergedBones == 3 && merge.bindPoseBones == 0
        && merge.matrices[0] == merge.matrices[1] && merge.matrices[1] == merge.matrices[2],
      "unmatched-descendants-inherit-parent-skinning");
  }

  // No owner pose => refused, and NO matrices. The drawer keys its
  //    poseUnavailable counter off this, so an empty list here is what stops a
  //    cosmetic from being placed at the entity origin.
  {
    WearableBoneBinding bone;
    bone.name = "bip_head"; bone.poseToBone = identity12; bone.poseToBoneValid = true;
    const auto empty = buildWearableBoneMatrices({bone}, {}, {});
    check(!empty.ownerPoseAvailable && empty.matrices.empty(), "no-owner-pose-refused");
    check(std::string(empty.reason) == "owner-pose-unavailable", "no-owner-pose-reason");
    const auto mismatch = buildWearableBoneMatrices({bone}, {"a", "b"}, {identity12});
    check(!mismatch.ownerPoseAvailable && mismatch.matrices.empty(),
          "owner-table-size-mismatch-refused");
    const auto noBones = buildWearableBoneMatrices({}, {"bip_head"}, {identity12});
    check(!noBones.ownerPoseAvailable && std::string(noBones.reason) == "no-render-bones",
          "empty-wearable-refused");
  }

  // 6. A non-finite owner frame is dropped to identity and COUNTED. The renderer
  //    rejects the whole upload on one NaN, so this is the guard that keeps one
  //    bad cosmetic bone from un-skinning every body in the frame.
  {
    WearableBoneBinding bone;
    bone.name = "bip_head"; bone.poseToBone = identity12; bone.poseToBoneValid = true;
    std::array<float, 12> poisoned = identity12;
    poisoned[3] = std::nanf("");
    const auto merge = buildWearableBoneMatrices({bone}, {"bip_head"}, {poisoned});
    bool allFinite = merge.matrices.size() == 1;
    for (std::size_t k = 0; allFinite && k < 16; ++k) allFinite = std::isfinite(merge.matrices[0][k]);
    check(allFinite && merge.invalidBones == 1, "non-finite-owner-frame-dropped");
  }

  // 7. A bone with no usable inverse bind is counted and left at identity.
  {
    WearableBoneBinding bone;
    bone.name = "bip_head"; bone.poseToBoneValid = false;
    const auto merge = buildWearableBoneMatrices({bone}, {"bip_head"}, {identity12});
    check(merge.invalidBones == 1 && merge.mergedBones == 0, "invalid-inverse-bind-counted");
    check(merge.matrices.size() == 1 && closeTo(merge.matrices[0][0], 1.0f, 1e-5f),
          "invalid-inverse-bind-identity");
  }

  // 8. Every matrix the merge produces is finite and unit-translation-w, for a
  //    mixed table. This is the invariant setEntityBoneMatrices depends on.
  {
    WearableBoneBinding a; a.name = "bip_head"; a.poseToBone = identity12; a.poseToBoneValid = true;
    WearableBoneBinding b; b.name = "bip_pelvis"; b.poseToBone = {0, -1, 0, 3, 1, 0, 0, 4, 0, 0, 1, 5}; b.poseToBoneValid = true;
    WearableBoneBinding c; c.name = "ghost"; c.poseToBoneValid = false;
    std::array<float, 12> owner = {0, 1, 0, 7, -1, 0, 0, 8, 0, 0, 1, 9};
    const auto merge = buildWearableBoneMatrices({a, b, c}, {"bip_head", "bip_pelvis"},
                                                 {owner, owner});
    bool ok = merge.matrices.size() == 3;
    for (const auto& m : merge.matrices) {
      for (const float v : m) if (!std::isfinite(v)) ok = false;
      if (!closeTo(m[15], 1.0f, 1e-5f)) ok = false;
      if (!closeTo(m[3], 0.0f, 1e-5f) || !closeTo(m[7], 0.0f, 1e-5f)
          || !closeTo(m[11], 0.0f, 1e-5f)) ok = false;
    }
    check(ok, "every-matrix-finite-and-affine");
    check(merge.bones == 3, "bone-count-reported");
  }

  return failures;
}

} // namespace tf2::native
