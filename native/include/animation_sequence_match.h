#pragma once
// T61.1: how a sequence needle ("run", "walk", "move", "idle", "stand") is
// allowed to match a sequence label, and the one selector that uses it.
//
// The defect this header exists to prevent: the product matched a needle with
// std::string::find, so "walk" matched inside "airwalk" and every moving player
// was handed a reload-in-air cycle (ReloadAirwalk_PRIMARY and friends). A
// substring test answers "does this word appear anywhere in that string", which
// is not the question being asked.
//
// Moving and idle selection both use token boundaries and prefer the matching
// primary action. This prevents idle selection from accepting AttackStand or a
// taunt/layer clip merely because its label contains "stand" or "idle".
//
// The matching rules are checked against all nine class tables:
//
//   1. TOKEN boundary. A needle matches only where it is a whole token, both
//      sides delimited by a non-alphanumeric character, the end of the label,
//      or a CamelCase transition.
//   2. PRIMARY token. Among the labels a needle still matches, the ones whose
//      FIRST token is the needle are preferred. This is what separates
//      run_PRIMARY from layer_AttackStandMelee_runS_arms: "run" is a whole
//      token in both, but only the first is a run cycle, and the second is an
//      arm overlay that happens to carry "run" in its name.
//
// Primary-action preference separates generic idle/locomotion cycles from
// action and arm-layer clips that also contain the requested token.
//
// ONE SELECTOR. chooseSequenceByNeedles below is the whole of the choice: the
// needle lists, the two match modes, the one-frame-pose staircase and the
// return order. The product (native/src/main.cpp) and the probe
// (native/tools/model_pose_probe.cpp) both call it, so the probe cannot report
// a sequence the product would not have played. The first draft of this change
// had the candidate order and the needle list written twice, once in each
// translation unit; sharing it prevents the product and probe from drifting.
//
// Deliberately NOT here: an activity-number test. Source assigns the same
// activity 0 to AIM matrix poses, airwalk variants and run cycles alike in
// these tables, so the field cannot separate them even though
// tf2::native::AnimationSequence carries it.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

namespace sequence_label_detail {

inline bool asciiAlnum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
inline bool asciiUpper(char c) { return c >= 'A' && c <= 'Z'; }
inline bool asciiLower(char c) { return c >= 'a' && c <= 'z'; }
inline char asciiLowerCopy(char c) {
  return asciiUpper(c) ? static_cast<char>(c - 'A' + 'a') : c;
}

}  // namespace sequence_label_detail

// True when needle occurs in label as a whole token, case-insensitive.
inline bool sequenceLabelHasToken(const std::string& label, const std::string& needle) {
  using namespace sequence_label_detail;
  if (needle.empty() || needle.size() > label.size()) return false;
  for (std::size_t start = 0; start + needle.size() <= label.size(); ++start) {
    bool same = true;
    for (std::size_t k = 0; k < needle.size(); ++k) {
      if (asciiLowerCopy(label[start + k]) != asciiLowerCopy(needle[k])) {
        same = false;
        break;
      }
    }
    if (!same) continue;
    const std::size_t end = start + needle.size();
    const bool leftOk = start == 0 || !asciiAlnum(label[start - 1])
      || (asciiUpper(label[start]) && asciiLower(label[start - 1]));
    const bool rightOk = end >= label.size() || !asciiAlnum(label[end])
      || (asciiUpper(label[end]) && asciiLower(label[end - 1]));
    if (leftOk && rightOk) return true;
  }
  return false;
}

// True when needle occurs anywhere in label, case-insensitive. This is the
// pre-T61.1 test, kept ONLY for the idle side so that withdrawing the idle rule
// change restores the old pick exactly instead of approximating it. Never use
// it for the moving needles: for those it IS the defect.
inline bool sequenceLabelHasSubstring(const std::string& label, const std::string& needle) {
  using namespace sequence_label_detail;
  if (needle.empty() || needle.size() > label.size()) return false;
  for (std::size_t start = 0; start + needle.size() <= label.size(); ++start) {
    bool same = true;
    for (std::size_t k = 0; k < needle.size(); ++k) {
      if (asciiLowerCopy(label[start + k]) != asciiLowerCopy(needle[k])) {
        same = false;
        break;
      }
    }
    if (same) return true;
  }
  return false;
}

// The label's first token, lowercased: run_PRIMARY -> "run",
// AttackStand_PRIMARY -> "attack", armslayer_PDA_run_fire -> "armslayer".
inline std::string sequenceLabelLeadingToken(const std::string& label) {
  using namespace sequence_label_detail;
  std::string out;
  for (std::size_t i = 0; i < label.size(); ++i) {
    const char c = label[i];
    if (!asciiAlnum(c)) break;
    if (i > 0 && asciiUpper(c) && asciiLower(label[i - 1])) break;
    out.push_back(asciiLowerCopy(c));
  }
  return out;
}

// True when the label's primary action is the needle itself. Callers pass the
// lowercase needle literals, so no case folding is needed on that side.
inline bool sequenceLabelPrimaryTokenMatches(const std::string& label, const std::string& needle) {
  return !needle.empty() && sequenceLabelLeadingToken(label) == needle;
}

// True when the label's leading word merely BEGINS with the needle (lower-case
// needle literal). §19.2 (2026-12-08): the deployed attack rows are spelled as
// one all-lower-case word followed by capitalised ones --
// attackstand_Primary_deployed_fire [DA] evidence/t62-matrix/pose-families/
// sniper-sequences.txt:23 -- so the leading word is "attackstand", not "attack":
// the whole-token test misses the row and the exact-leading test above scores it
// as an ordinary candidate. Only the deployed family asks for this, which is what
// keeps it from widening the candidate set of any caller that existed before it.
inline bool sequenceLabelLeadingTokenStartsWith(const std::string& label, const std::string& needle) {
  if (needle.empty()) return false;
  const std::string leading = sequenceLabelLeadingToken(label);
  return leading.size() >= needle.size() && leading.compare(0, needle.size(), needle) == 0;
}

// The needle lists are here, not in the callers: a candidate list that lives in
// two translation units is a list that can disagree with itself.
inline constexpr const char* kMovingNeedles[] = {"run", "walk", "move"};
inline constexpr std::size_t kMovingNeedleCount = 3;
inline constexpr const char* kIdleNeedles[] = {"idle", "stand"};
inline constexpr std::size_t kIdleNeedleCount = 2;

template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseExactPlayerSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt,
    const std::string& wanted, std::string* label) {
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const auto& candidate = labelAt(index);
    if (candidate.size() != wanted.size()
        || !sequenceLabelHasSubstring(candidate, wanted) || frameCountAt(index) <= 0) continue;
    if (label != nullptr) *label = candidate;
    return static_cast<std::int32_t>(index);
  }
  return -1;
}

// T119 (B): the label family a weapon windup rides on, for the gesture layer's
// PREFIRE activity. Source names that activity by stance (PREFIRE); the model
// names the clip by its effect (spoolup). This table is the join, and the name
// that reaches the caller is the model's, because the caller matches labels.
// [S] _refs/TeamFortress2/tf2_src/game/shared/tf/tf_playeranimstate.cpp:989-1011
//   -- PLAYERANIMEVENT_ATTACK_PRE sets bAutoKillPreFire for the minigun
//   (:989-993) and picks ACT_MP_ATTACK_SWIM_PREFIRE (:998), _CROUCH_PREFIRE
//   (:1003) or _STAND_PREFIRE (:1008); the comment on :1002 reads "Weapon
//   pre-fire. Used for minigun windup, sniper aiming start, etc in crouch."
// [DA] evidence/t62-matrix/pose-families/heavy-sequences.txt:140 -- the Heavy
//   table carries attackCrouch_PRIMARY_spoolup (seq 140), attackStand_PRIMARY_
//   spoolup (145) and the arms layers (139, 144), so the windup clip family is
//   the one whose label token is "spoolup", not "prefire".
// INFERRED: the two dumps carry activity=0, so the PREFIRE -> spoolup join is by
//   name and effect, not by an activity number. It is not used by any default-on
//   path; the gesture layer that reads it is behind --gesture-layer.
inline constexpr const char* kPrefireNeedles[] = {"spoolup"};
inline constexpr std::size_t kPrefireNeedleCount = 1;

// The needle the gesture layer scans for. Returns the first (primary) needle;
// kPrefireNeedles/kPrefireNeedleCount are the table, so a second spelling would
// not need a second function.
inline const char* gesturePrefireLabelTokens() { return kPrefireNeedles[0]; }

enum class SequenceMatchMode {
  // The pre-T61.1 test: a needle matches anywhere inside the label.
  Substring,
  // T61.1: whole tokens only, and a label whose FIRST token is the needle wins
  // over one that merely contains it. Used for the moving needles.
  WholeToken,
};

// A one-shot action is not a cycle. TF2 labels its reload family
// ReloadStand_PRIMARY / ReloadCrouch_PRIMARY / ReloadSwim_PRIMARY, so "stand"
// matches it as a whole token AND as a substring: neither match mode can tell a
// stand idle from a reload that happens to stand. Measured on the nine class
// tables (2026-11-04): only the Pyro's idle pick landed on a reload, and that
// sequence carries an empty bone chain, so every Pyro body in every demo was
// drawn in its bind pose. The reload family is rejected for both pickers; no
// moving needle matches such a label, so this removes a false idle and no
// locomotion pick.
inline bool sequenceLabelIsOneShot(const std::string& label) {
  return sequenceLabelHasSubstring(label, "reload");
}

enum class PlayerActionKind { AttackPrimary, AttackMelee, ReloadStart, ReloadLoop, ReloadEnd };

template <typename LabelAt, typename UsableAt>
std::int32_t choosePlayerSwimActionSequence(std::size_t count, const LabelAt& labelAt,
    const UsableAt& usableAt, PlayerActionKind action, const std::string& family,
    bool deployed = false) {
  if (family.empty()) return -1;
  const bool attack = action == PlayerActionKind::AttackPrimary
    || action == PlayerActionKind::AttackMelee;
  const std::string attackLabel = "attackswim_" + family;
  const std::string reloadLabel = "reloadswim_" + family;
  const std::string stagedReload = family + "_swim_reload";
  const auto find = [&](const std::string& wanted) -> std::int32_t {
    for (std::size_t i = 0; i < count; ++i) {
      const auto& label = labelAt(i);
      if (label.size() == wanted.size() && sequenceLabelHasSubstring(label, wanted)
          && usableAt(i)) return static_cast<std::int32_t>(i);
    }
    return -1;
  };
  if (attack) {
    if (deployed) {
      const auto sequence = find(attackLabel + "_deployed");
      if (sequence >= 0) return sequence;
    }
    const auto sequence = find(attackLabel);
    if (sequence >= 0 || action != PlayerActionKind::AttackMelee) return sequence;
    for (const std::string& cand : {
        family + "_swim_swing",
        "armslayer_" + family + "_swim_swing",
        "layer_attackswimn" + family + "_arms",
        "layer_" + family + "_swim_swingn",
        "layerblend_attackswim" + family + "_s_arms",
        "layer_attackswim" + family + "_s_arms"}) {
      const auto found = find(cand);
      if (found >= 0) return found;
    }
    return -1;
  }
  if (action == PlayerActionKind::ReloadLoop) return find(stagedReload + "_loop");
  if (action == PlayerActionKind::ReloadEnd) return find(stagedReload + "_end");
  for (const auto& label : {stagedReload + "_start", stagedReload, reloadLabel}) {
    const auto sequence = find(label);
    if (sequence >= 0) return sequence;
  }
  return -1;
}

template<class LabelAt, class UsableAt>
int chooseMedigunGestureSequence(std::size_t count, const LabelAt& labelAt, const UsableAt& usableAt,
    bool crouched, bool postfire) {
  const std::string label = std::string(crouched ? "attackcrouch" : "attackstand")
    + (postfire ? "_secondary_postfire" : "_secondary_prefire");
  const std::string layerLabel = "layer_" + label;
  const auto find = [&](const std::string& wanted) {
    for (std::size_t i = 0; i < count; ++i) {
      const auto& candidate = labelAt(i);
      if (candidate.size() == wanted.size() && sequenceLabelHasSubstring(candidate, wanted)
          && usableAt(i)) return static_cast<int>(i);
    }
    return -1;
  };
  const int sequence = find(label);
  return sequence >= 0 ? sequence : find(layerLabel);
}

enum PlayerAnimEventValue {
  kPlayerAnimEventAttackPrimary = 0,
  kPlayerAnimEventAttackSecondary = 1,
  kPlayerAnimEventReload = 3,
  kPlayerAnimEventReloadLoop = 4,
  kPlayerAnimEventReloadEnd = 5,
};

// T119 (A): the standing family in these tables is spelled two ways -- "stand" in
// AttackStand_PRIMARY / ReloadStand_PRIMARY, "standing" in the arms layers such as
// layer_reload_standing_arms_primary_start (scout-sequences.txt:12-14). One test
// keeps the crouched filter and the reload score from disagreeing about the family.
inline bool sequenceLabelIsStandingStance(const std::string& label) {
  return sequenceLabelHasToken(label, "stand") || sequenceLabelHasToken(label, "standing");
}

// T122 (B): the pre-fire pick is the model's needle table, and that table is one
// token ("spoolup") rather than a stance family: heavy-sequences.txt:139 and :144
// both carry it, so the earliest animated spoolup -- a CROUCH layer -- wins for a
// standing body too. The product therefore asks this question of the label the
// needle already chose, in gestureClipFor: may this body play that clip?
//   * swim matches neither stance, the same [S] argument as the crouched block;
//   * a label with no stance word is stance-neutral, so every stance may play it;
//   * otherwise the clip has to be in the intent's own family.
inline bool sequenceLabelStanceMatches(const std::string& label, bool crouched) {
  if (sequenceLabelHasToken(label, "swim")) return false;
  const bool standing = sequenceLabelIsStandingStance(label);
  const bool crouching = sequenceLabelHasToken(label, "crouch");
  if (!standing && !crouching) return true;
  return crouched ? crouching : standing;
}

// T119 (A): the stance term. Source commits to a stance family before a model
// label is ever consulted, so a ducked body must not be handed a standing clip:
// [S] _refs/TeamFortress2/tf2_src/game/shared/tf/tf_playeranimstate.cpp:939-941
//     -- "Activity baseActivity = bInDuck ? ACT_MP_ATTACK_CROUCH_PRIMARYFIRE
//     : ACT_MP_ATTACK_STAND_PRIMARYFIRE;" and then RestartGesture on it;
// [S] _refs/TeamFortress2/tf2_src/game/shared/Multiplayer/multiplayer_animstate
//     .cpp:174-201 -- PLAYERANIMEVENT_RELOAD keys on FL_DUCKING first
//     (ACT_MP_RELOAD_CROUCH, :179), then m_bInSwim (:183), else _STAND (:187).
// Those two families are distinguished by label token in this tree's tables:
// AttackCrouch_PRIMARY / attackCrouch_PRIMARY vs AttackStand_PRIMARY
// [DA] evidence/t62-matrix/pose-families/scout-sequences.txt:11-13 and
//      heavy-sequences.txt:138-143, and PRIMARY_crouch_reload_start vs
//      PRIMARY_reload_start at scout-sequences.txt:18-24.
// crouched == false adds no term at all, so every pre-T119 caller keeps its
// exact score and therefore its exact pick.
template <typename LabelAt, typename FrameCountAt, typename UsableAt>
std::int32_t choosePlayerActionSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt,
    PlayerActionKind action, const UsableAt& usableAt, std::string* selectedLabel,
    bool crouched = false, bool deployed = false) {
  std::int32_t best = -1;
  int bestScore = -1;
  const bool melee = action == PlayerActionKind::AttackMelee;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& label = labelAt(index);
    const bool meleeSwing = melee && sequenceLabelHasToken(label, "swing");
    const bool meleeAttack = melee && sequenceLabelHasToken(label, "attack");
    if (melee && (!(meleeSwing || meleeAttack) || !sequenceLabelHasToken(label, "melee")
        || !sequenceLabelStanceMatches(label, crouched))) continue;
    if (frameCountAt(index) <= 0 || !usableAt(index) || sequenceLabelHasToken(label, "aimmatrix")
        || sequenceLabelHasToken(label, "airwalk")) continue;
    const bool attack = action == PlayerActionKind::AttackPrimary
      || action == PlayerActionKind::AttackMelee;
    if (attack) {
      // §19.2 (2026-12-08): the admitted spelling of an attack row is widened for
      // the leading word, and ONLY when the caller asked for the deployed family.
      // sequenceLabelHasToken is a whole-token test whose camelCase allowance
      // requires the NEXT character to be upper-case, so it reads AttackStand_*
      // but not attackstand_* -- and the sniper's one standing deployed attack
      // row is spelled the second way ([DA] sniper-sequences.txt:23). Gating the
      // widening on deployed is what keeps this function's documented
      // additive-only property: with deployed == false the candidate set, the
      // scores and therefore the pick are exactly what every pre-T119 caller had.
      if (!sequenceLabelHasToken(label, "attack") && !melee
          && (!deployed || !sequenceLabelLeadingTokenStartsWith(label, "attack"))) {
        continue;
      }
    } else {
      if (!sequenceLabelHasToken(label, "reload")) continue;
    }
    int score = 0;
    if (attack) {
      if (sequenceLabelPrimaryTokenMatches(label, "attack")) score += 40;
      if (sequenceLabelHasToken(label, "stand")) score += 10;
      if (sequenceLabelHasToken(label, "primary")) score += 20;
      if (meleeSwing) score += 30;
      if (melee && sequenceLabelPrimaryTokenMatches(label, "melee")) score += 40;
      if (melee && sequenceLabelHasToken(label, "allclass")) score -= 15;
    } else {
      if (sequenceLabelHasToken(label, "layer")) score += 40;
      if (sequenceLabelHasToken(label, "arms")) score += 20;
      if (sequenceLabelIsStandingStance(label)) score += 10;
      if (sequenceLabelHasToken(label, "primary")) score += 20;
      const bool stageMatches = action == PlayerActionKind::ReloadStart
        ? sequenceLabelHasToken(label, "start")
        : action == PlayerActionKind::ReloadLoop
          ? sequenceLabelHasToken(label, "loop")
          : sequenceLabelHasToken(label, "end");
      if (action != PlayerActionKind::ReloadStart && !stageMatches) continue;
      if (stageMatches) score += 80;
      else if (action != PlayerActionKind::ReloadStart) score -= 30;
      if (sequenceLabelHasToken(label, "crouch") || sequenceLabelHasToken(label, "swim")) score -= 20;
    }
    if (crouched) {
      // The swim family is the third stance in [S] (tf_playeranimstate.cpp:907,
      // :998; multiplayer_animstate.cpp:183); no ducked pose blends with it, so
      // it is not a candidate at all. The standing family is excluded for the
      // same reason: Source commits to a stance before a model label is ever
      // consulted, so a ducked body must not be handed standing arms even when
      // the arms layer would outscore the body clip on every other term (T119).
      if (sequenceLabelHasToken(label, "swim")) continue;
      if (sequenceLabelIsStandingStance(label)) continue;
      if (sequenceLabelHasToken(label, "crouch")) score += 40;
    }
    if (deployed) {
      // §19.2 (2026-12-08): the aimed ("deployed") family. [S]
      // tf_playeranimstate.cpp:920-935 restarts the attack gesture with
      // ACT_MP_ATTACK_STAND_PRIMARYFIRE_DEPLOYED / ..._CROUCH_... while a sniper
      // is zoomed, so a zoomed body must be handed the DEPLOYED clip and not the
      // plain one.
      //
      // Additive, for the same reason crouched is: a model with no deployed
      // clip keeps the pick it has always made instead of losing its attack
      // animation. It is only ever asked for by a caller that has already read
      // TF_COND_ZOOMED off this body's own condition words, so the eight classes
      // that ship no deployed attack clip are not reachable through this term.
      //
      // The published claim is about this TERM (deployed == false adds nothing).
      // The widening that admits attackstand_* lives in the attack admission
      // above and is gated on the same flag, so a pre-existing caller still sees
      // the identical candidate set as well as the identical scores.
      //
      // The deployed family is ALSO a stance filter, and it has to be: the
      // sniper ships AttackCrouch_PRIMARY_DEPLOYED (seq 14) and
      // AttackSwim_PRIMARY_DEPLOYED (seq 15) beside the standing row, and both
      // of them lead with "attack" and carry "primary", so the scores alone
      // would hand a STANDING zoomed sniper a crouch clip -- AttackCrouch_
      // PRIMARY_DEPLOYED would collect 40 + 20 + 80 = 140 and beat the standing
      // deployed row's 100. That is the T119 defect with a new label on it. The
      // filter reuses the same stance predicate the crouch family uses, so a
      // deployed label that names the other stance is dropped rather than
      // scored, and a stance-neutral deployed label (attackstand_Primary_
      // deployed_fire names no stance word at all) is kept for either stance.
      //
      // 80 is chosen to be decisive rather than tuned, and the arithmetic is why:
      // on the sniper's table the plain pick AttackStand_PRIMARY scores 40
      // (leading "attack") + 10 ("stand") + 20 ("primary") = 70, while the
      // deployed row attackstand_Primary_deployed_fire cannot score a single 40
      // from the leading-token term -- its leading word is "attackstand" -- and
      // can only be admitted at all through the deployed widening at the top of
      // this loop. It collects 20 ("primary") + 0 ("stand" is a separate word
      // there, see the note in the widening above) + 80 = 100, which beats 70.
      // The same 80 is the "this is exactly the stage asked for" term the reload
      // ladder already uses (T119), so a reader does not have to hold two
      // magnitudes in mind.
      if (!sequenceLabelStanceMatches(label, crouched)) continue;
      if (sequenceLabelHasToken(label, "deployed")) score += 80;
    }
    if (score > bestScore) {
      best = static_cast<std::int32_t>(index);
      bestScore = score;
      if (selectedLabel != nullptr) *selectedLabel = label;
    }
  }
  return best;
}

// The selector. labelAt(i) returns sequence i's label, frameCountAt(i) returns
// sequence i's frame count (0 when the sequence has no animation descriptor).
// Tiers, in the order they are tried:
//   animatedPrimary, animated, posedPrimary, posed, fallbackPrimary, fallback
// where 'animated' means frameCount > 1, 'posed' means frameCount == 1 and
// 'fallback' means the sequence carries no descriptor at all. Within a tier the
// earliest sequence index wins; WholeToken mode prefers the requested action
// as the label's leading token (for example stand_PRIMARY over AttackStand).
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseSequenceByNeedles(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt,
    const char* const* needles, std::size_t needleCount,
    SequenceMatchMode mode, std::string* label) {
  const bool wholeToken = mode == SequenceMatchMode::WholeToken;
  std::int32_t animated = -1;
  std::int32_t animatedPrimary = -1;
  std::int32_t posed = -1;
  std::int32_t posedPrimary = -1;
  std::int32_t fallback = -1;
  std::int32_t fallbackPrimary = -1;
  std::string animatedLabel, animatedPrimaryLabel;
  std::string posedLabel, posedPrimaryLabel;
  std::string fallbackLabel, fallbackPrimaryLabel;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    const std::int32_t frameCount = frameCountAt(index);
    const bool hasDescriptor = frameCount > 0;
    // See sequenceLabelIsOneShot: a reload is a state the entity cannot hold.
    if (sequenceLabelIsOneShot(candidate)) continue;
    for (std::size_t needle = 0; needle < needleCount; ++needle) {
      const char* const needleText = needles[needle];
      const bool matched = wholeToken
        ? sequenceLabelHasToken(candidate, needleText)
        : sequenceLabelHasSubstring(candidate, needleText);
      if (!matched) continue;
      const bool primary = wholeToken
        && sequenceLabelPrimaryTokenMatches(candidate, needleText);
      if (hasDescriptor) {
        // A label match can still be a one-frame pose: PRIMARY_aimmatrix_run is
        // a static aim pose with frameCount 1, and cycling through it would
        // stand still no matter what the clock says. Keep the animated pick
        // when one exists and only fall back to a single-frame pose.
        if (frameCount > 1) {
          if (primary && animatedPrimary < 0) {
            animatedPrimary = static_cast<std::int32_t>(index);
            animatedPrimaryLabel = candidate;
          }
          if (animated < 0) {
            animated = static_cast<std::int32_t>(index);
            animatedLabel = candidate;
          }
        } else {
          if (primary && posedPrimary < 0) {
            posedPrimary = static_cast<std::int32_t>(index);
            posedPrimaryLabel = candidate;
          }
          if (posed < 0) {
            posed = static_cast<std::int32_t>(index);
            posedLabel = candidate;
          }
        }
      } else {
        if (primary && fallbackPrimary < 0) {
          fallbackPrimary = static_cast<std::int32_t>(index);
          fallbackPrimaryLabel = candidate;
        }
        if (fallback < 0) {
          fallback = static_cast<std::int32_t>(index);
          fallbackLabel = candidate;
        }
      }
    }
  }
  if (animatedPrimary >= 0) {
    if (label != nullptr) *label = animatedPrimaryLabel;
    return animatedPrimary;
  }
  if (animated >= 0) {
    if (label != nullptr) *label = animatedLabel;
    return animated;
  }
  if (posedPrimary >= 0) {
    if (label != nullptr) *label = posedPrimaryLabel;
    return posedPrimary;
  }
  if (posed >= 0) {
    if (label != nullptr) *label = posedLabel;
    return posed;
  }
  if (fallbackPrimary >= 0) {
    if (label != nullptr) *label = fallbackPrimaryLabel;
    return fallbackPrimary;
  }
  if (fallback >= 0 && label != nullptr) *label = fallbackLabel;
  return fallback;
}

// Every candidate, in preference order, with duplicates removed. The selector
// above answers 'which one wins'; this answers 'in what order would you try
// them', which is what a caller needs when it applies an extra filter of its
// own. The probe is that caller: it can only use a sequence whose four
// quarter-cycle poses differ, so it walks this order and keeps the first
// candidate that survives that test.
//
// Bands, in order: labels whose LEADING token is the needle, then labels that
// carry the needle as a whole token (or, in Substring mode, anywhere in the
// label). There is no separate exact-match band: on these tables no label
// equals a needle at all (measured over all nine classes), and a caller that
// already knows the selector's answer tries it first anyway.
//
// SEQUENCE-major, the same nesting the selector uses: the sequence index is the
// outer loop and the needle loop only supplies the predicate, so within a band
// the EARLIEST sequence wins. The first version of this function nested the
// needle outside the index, which put "the first sequence that matches needle
// 0" ahead of "an earlier sequence that matches needle 1" -- so a caller
// walking this list could try, and report a pose for, a sequence the selector
// would never have chosen first (T61.1 review 2, P1). model_pose_probe's
// --matcher-selftest asserts the property that pins this: the list's head is
// the selector's own first choice, and masking a prefix of the list leaves the
// selector's answer equal to the next entry.
template <typename LabelAt>
std::vector<std::size_t> rankSequenceCandidates(std::size_t sequenceCount,
    const LabelAt& labelAt, const char* const* needles, std::size_t needleCount,
    SequenceMatchMode mode) {
  const bool wholeToken = mode == SequenceMatchMode::WholeToken;
  std::vector<std::size_t> ranked;
  std::vector<bool> taken(sequenceCount, false);
  const auto push = [&](std::size_t index) {
    if (index >= sequenceCount || taken[index]) return;
    taken[index] = true;
    ranked.push_back(index);
  };
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    // Same one-shot rule as the selector: the ranker exists so the probe tries
    // poses in the product's order, and a reload the product would never play
    // must not appear anywhere in that order.
    if (sequenceLabelIsOneShot(candidate)) continue;
    for (std::size_t needle = 0; needle < needleCount; ++needle) {
      const char* const needleText = needles[needle];
      const bool leading = wholeToken
        ? sequenceLabelPrimaryTokenMatches(candidate, needleText)
        : sequenceLabelHasSubstring(candidate, needleText);
      if (leading) { push(index); break; }
    }
  }
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (sequenceLabelIsOneShot(candidate)) continue;
    for (std::size_t needle = 0; needle < needleCount; ++needle) {
      const char* const needleText = needles[needle];
      const bool matched = wholeToken
        ? sequenceLabelHasToken(candidate, needleText)
        : sequenceLabelHasSubstring(candidate, needleText);
      if (matched) { push(index); break; }
    }
  }
  return ranked;
}

// ---------------------------------------------------------------------------
// T84: crouch / crouch-walk / flinch selectors for --animation-drive states.
//
// WHY THESE ARE PREDICATES AND NOT NEEDLE LISTS. "crouch" is a whole token in
// both crouch_PRIMARY (the 61-frame crouch-walk cycle) and AttackCrouch_PRIMARY
// (a 9-61 frame crouch ATTACK), so no needle list can separate them: the tables
// were measured (model_pose_probe --dump-sequences over the nine class models)
// and only pyro/heavy/medic carry the crouch locomotion family
// crouch_PRIMARY / crouch_SECONDARY / crouch_MELEE. Every other class carries
// only AttackCrouch_* plus a one-frame PRIMARY_aimmatrix_crouch_idle pose. A
// crouch mode that took the first 'crouch' match would play an attack in six
// classes out of nine -- the same class of defect (a needle matching where it
// should not) that T61.1 exists to prevent.
// ---------------------------------------------------------------------------

// Crouch LOCOMOTION: the label's leading token is exactly "crouch". The
// "crouch_" prefix is what TF2 uses for the cycle family, and no other family in
// these tables starts that way (AttackCrouch_* starts with "attack",
// Melee_Crouch_* with "melee", armslayer_ITEM1_Crouch_fire with "armslayer").
inline bool sequenceLabelIsCrouchLocomotion(const std::string& label) {
  return sequenceLabelPrimaryTokenMatches(label, "crouch");
}

// Crouch POSE: any other label that names a crouch. On the six classes without a
// crouch locomotion cycle this resolves to PRIMARY_aimmatrix_crouch_idle (one
// frame), which is a real crouched pose: the body is at least crouched instead
// of running while the server says ducked.
inline bool sequenceLabelIsCrouchPose(const std::string& label) {
  return sequenceLabelHasToken(label, "crouch") && !sequenceLabelIsCrouchLocomotion(label);
}

// Flinch: a_flinch01 is the only hurt family in these tables (13 frames) and
// only scout / soldier / pyro / demo carry it.
//
// SUBSTRING, not whole token, and the offline self-test is why: the label is
// "a_flinch01", whose tokens are "a" and "flinch01" -- the digits are part of
// the token, so sequenceLabelHasToken(label, "flinch") is FALSE on the only
// family this predicate exists for. A whole-token test here would silently
// never pick a flinch, which is the failure mode this state is meant to avoid.
// The literal "flinch" occurs in no other family in the nine class tables
// (model_pose_probe --dump-sequences), and one-shots are still excluded.
inline bool sequenceLabelIsFlinch(const std::string& label) {
  if (sequenceLabelIsOneShot(label)) return false;
  return sequenceLabelHasSubstring(label, "flinch");
}

// A crouch pose is a pose, not an attack and not a reload: AttackCrouch_* and
// ReloadCrouch_* also carry the token, and both are wrong for "the server says
// ducked and this body is standing still".
inline bool sequenceLabelIsCrouchPoseCandidate(const std::string& label) {
  if (!sequenceLabelIsCrouchPose(label)) return false;
  if (sequenceLabelIsOneShot(label)) return false;
  if (sequenceLabelHasToken(label, "attack")) return false;
  if (sequenceLabelHasToken(label, "swing")) return false;
  if (sequenceLabelHasToken(label, "fire")) return false;
  if (sequenceLabelHasToken(label, "stun")) return false;
  return true;
}

// T105-n17: the walk rung of the locomotion blend. The moving needle list also
// matches walk, but it ranks an animated `walk` candidate below any earlier
// animated `run`, and it cannot say "this is a WALK cycle". Measured on the nine
// class tables (2026-11-18): some tables -- scout included -- have no standing
// walk_PRIMARY at all, only crouch_walk_* / airwalk_*. This returns -1 there and
// the blend caller reuses the run cycle for the walk rung and says so in its
// trace, which is honest about the table instead of inventing a clip.
inline bool sequenceLabelIsWalkCycleCandidate(const std::string& label) {
  if (!sequenceLabelHasToken(label, "walk")) return false;
  if (sequenceLabelHasToken(label, "airwalk")) return false;
  if (sequenceLabelHasToken(label, "crouch")) return false;
  if (sequenceLabelHasToken(label, "swim")) return false;
  if (sequenceLabelIsOneShot(label)) return false;
  return true;
}

// Pick the standing walk cycle (frameCount > 1 only: a one-frame walk pose would
// freeze the rung). Prefers the label whose leading token is walk, then the
// earliest animated candidate. -1 when the table has no standing walk cycle.
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseWalkSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt, std::string* label) {
  std::int32_t primary = -1;
  std::int32_t any = -1;
  std::string primaryLabel, anyLabel;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (!sequenceLabelIsWalkCycleCandidate(candidate)) continue;
    if (frameCountAt(index) <= 1) continue;
    if (sequenceLabelPrimaryTokenMatches(candidate, "walk") && primary < 0) {
      primary = static_cast<std::int32_t>(index);
      primaryLabel = candidate;
    }
    if (any < 0) {
      any = static_cast<std::int32_t>(index);
      anyLabel = candidate;
    }
  }
  if (primary >= 0) {
    if (label != nullptr) *label = primaryLabel;
    return primary;
  }
  if (any >= 0 && label != nullptr) *label = anyLabel;
  return any;
}

// T105-n17: the aim layer's clip. TF2 ships the aim as ONE-FRAME 12-blend
// "aimmatrix" poses (PRIMARY_aimmatrix_idle / _run / _crouch_idle ...), not as a
// cycle, so the locomotion selector's "prefer animated over posed" tier is the
// wrong rule here and this picker is separate: frameCount >= 1 is enough, and
// the crouch / stun families are rejected because a standing blend must not
// borrow a ducked pose. The aim layer's weight comes from the caller; its own
// cycle stays 0, which is what a static pose means.
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseAimMatrixSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt,
    bool moving, std::string* label) {
  const char* const wanted = moving ? "run" : "idle";
  std::int32_t primary = -1;
  std::int32_t any = -1;
  std::string primaryLabel, anyLabel;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (!sequenceLabelHasToken(candidate, "aimmatrix")) continue;
    if (!sequenceLabelHasToken(candidate, wanted)) continue;
    if (sequenceLabelHasToken(candidate, "crouch")) continue;
    if (sequenceLabelHasToken(candidate, "stun")) continue;
    if (frameCountAt(index) <= 0) continue;
    if (sequenceLabelPrimaryTokenMatches(candidate, "primary") && primary < 0) {
      primary = static_cast<std::int32_t>(index);
      primaryLabel = candidate;
    }
    if (any < 0) {
      any = static_cast<std::int32_t>(index);
      anyLabel = candidate;
    }
  }
  if (primary >= 0) {
    if (label != nullptr) *label = primaryLabel;
    return primary;
  }
  if (any >= 0 && label != nullptr) *label = anyLabel;
  return any;
}

// Pick the crouch locomotion cycle. Returns -1 when the model has no such cycle
// (scout / soldier / demo / engineer / sniper / spy); the caller then falls back
// to the crouch POSE rather than to the idle pick, because a standing run while
// the server says ducked is the defect this state exists to remove.
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseCrouchLocomotionSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt, std::string* label) {
  std::int32_t posed = -1;
  std::string posedLabel;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (!sequenceLabelIsCrouchLocomotion(candidate)) continue;
    if (sequenceLabelIsOneShot(candidate)) continue;
    if (frameCountAt(index) > 1) {
      if (label != nullptr) *label = candidate;
      return static_cast<std::int32_t>(index);
    }
    if (posed < 0) {
      posed = static_cast<std::int32_t>(index);
      posedLabel = candidate;
    }
  }
  if (posed >= 0 && label != nullptr) *label = posedLabel;
  return posed;
}

// Pick the static crouch pose, preferring a one-frame posed clip (frameCount
// <= 2) and rejecting the attack / reload / swing / fire families.
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseCrouchPoseSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt, std::string* label) {
  std::int32_t any = -1;
  std::string anyLabel;
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (!sequenceLabelIsCrouchPoseCandidate(candidate)) continue;
    const std::int32_t frames = frameCountAt(index);
    if (frames <= 0) continue;
    if (frames <= 2) {
      if (label != nullptr) *label = candidate;
      return static_cast<std::int32_t>(index);
    }
    if (any < 0) {
      any = static_cast<std::int32_t>(index);
      anyLabel = candidate;
    }
  }
  if (any >= 0 && label != nullptr) *label = anyLabel;
  return any;
}

// Pick the flinch clip. The frame count is returned through frameCountOut so the
// caller can size the one-shot window in ticks instead of encoding 13 twice.
template <typename LabelAt, typename FrameCountAt>
std::int32_t chooseFlinchSequence(std::size_t sequenceCount,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt,
    std::string* label, std::int32_t* frameCountOut) {
  for (std::size_t index = 0; index < sequenceCount; ++index) {
    const std::string& candidate = labelAt(index);
    if (!sequenceLabelIsFlinch(candidate)) continue;
    const std::int32_t frames = frameCountAt(index);
    if (frames <= 1) continue;
    if (label != nullptr) *label = candidate;
    if (frameCountOut != nullptr) *frameCountOut = frames;
    return static_cast<std::int32_t>(index);
  }
  return -1;
}

}  // namespace tf2::native
