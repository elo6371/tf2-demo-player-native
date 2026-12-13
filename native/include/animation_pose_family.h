#pragma once

// ============================================================================
// A11: THE CROUCH / FLINCH POSE-FAMILY SELECTION
//
// The T84 matchers (native/include/animation_sequence_match.h) already decode
// crouch-locomotion, crouch-pose and flinch sequences, but the product only
// consulted them behind --animation-drive states. A11 makes the selection a
// named, testable predicate so the pose-grid path can BYPASS the locomotion
// grid when the server says the body is crouched (the "crouch bypass"), and so
// one probe can prove the family is selected instead of merely decoded.
//
// [S] multiplayer_animstate.cpp / tf_playeranimstate.cpp carry the activity
// rules this selection stands in for: a crouched body plays the crouch family
// (tf_playeranimstate.cpp:627-650 maps TI_BOTANIM_CROUCH*/CROUCH_WALK to
// ACT_MP_CROUCH*/ACT_MP_CROUCHWALK), and a flinch is a one-shot overlay. The
// exact clip names are data, resolved by the matchers above, not invented here.
//
// The precedence is the one the product already uses in main.cpp:
//   flinch (one-shot, while its window is open)
//   > crouch-walk (crouched AND moving)
//   > crouch (crouched, standing)
//   > locomotion (the caller's idle/moving pick).
// A dead body never takes the crouch family; the caller passes alive.
// ============================================================================

#include <cstdint>

namespace tf2::native {

enum class PoseFamily {
  Locomotion,
  CrouchWalk,
  Crouch,
  Flinch,
};

inline const char* poseFamilyName(PoseFamily family) {
  switch (family) {
  case PoseFamily::Locomotion: return "locomotion";
  case PoseFamily::CrouchWalk: return "crouchwalk";
  case PoseFamily::Crouch: return "crouch";
  case PoseFamily::Flinch: return "flinch";
  }
  return "locomotion";
}

struct PoseFamilyInput {
  // The server state, read by the caller from the player's own properties.
  bool crouched = false;   // FL_DUCKING or m_bDucked/m_bDucking/m_flDucktime
  bool moving = false;     // the sink's own travelled delta / Source velocity
  bool alive = true;
  bool flinchActive = false; // the damage one-shot window is open
  // The decoded picks; -1 is "this class table has no such clip" and is a
  // reading, not an error.
  std::int32_t crouchIdle = -1;
  std::int32_t crouchMoving = -1;
  std::int32_t flinch = -1;
};

struct PoseFamilySelection {
  PoseFamily family = PoseFamily::Locomotion;
  bool layered = false;      // true => one clip replaces the locomotion blend
  std::int32_t sequence = -1;
  const char* state = "locomotion";
  const char* reason = "no-state";
};

// Pure precedence. `reason` names the signal that selected the family so the
// product trace can say why, not just what.
inline PoseFamilySelection selectPoseFamily(const PoseFamilyInput& input) {
  PoseFamilySelection out;
  if (input.flinchActive && input.flinch >= 0) {
    out.family = PoseFamily::Flinch;
    out.layered = true;
    out.sequence = input.flinch;
    out.state = "flinch";
    out.reason = "health-drop";
    return out;
  }
  if (input.crouched && input.alive) {
    if (input.moving) {
      out.family = PoseFamily::CrouchWalk;
      out.layered = true;
      out.state = "crouchwalk";
      if (input.crouchMoving >= 0) {
        out.sequence = input.crouchMoving;
        out.reason = "duck-moving";
      } else if (input.crouchIdle >= 0) {
        // Six of the nine classes have no crouch-walk cycle; the crouch pose is
        // the fallback and the reason names that fact.
        out.sequence = input.crouchIdle;
        out.reason = "no-crouch-locomotion";
      }
      if (out.sequence < 0) out.layered = false;
      return out;
    }
    if (input.crouchIdle >= 0) {
      out.family = PoseFamily::Crouch;
      out.layered = true;
      out.sequence = input.crouchIdle;
      out.state = "crouch";
      out.reason = "duck-idle";
      return out;
    }
    // The server says ducked but this table has no usable crouch clip: the
    // locomotion pick stays, and the state still names the server state.
    out.family = PoseFamily::Crouch;
    out.layered = false;
    out.sequence = -1;
    out.state = "crouch";
    out.reason = "no-crouch-clip";
    return out;
  }
  out.family = PoseFamily::Locomotion;
  out.state = "locomotion";
  out.reason = "not-crouched";
  return out;
}

} // namespace tf2::native
