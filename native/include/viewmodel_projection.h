#pragma once

// CA-04 + N18 (task-25): the two questions the ViewModel pass has to answer
// about its projection, kept in a header of their own so they can be asserted
// without a D3D device (native/tools/viewmodel_fov_probe.cpp).
//
// WHY A HORIZONTAL ANGLE AND A SINGLE PROJECTION ARE ONE TOPIC
//   Both are statements about "which camera drew the first-person composite".
//   Source draws the whole ViewModel at ONE FOV, taken from a horizontal angle on
//   the 4:3 reference aspect and converted once at the projection boundary:
//   [S] game/client/tf/clientmode_tf.cpp:622 `ConVar v_viewmodel_fov_demo(
//   "viewmodel_fov_demo", "54", FCVAR_ARCHIVE );` and game/client/view.cpp:1136
//   `viewEye.fovViewmodel = ScaleFOVByWidthRatio( viewEye.fovViewmodel,
//   aspectRatio )` with aspectRatio = GetScreenAspectRatio() * 0.75f
//   (view.cpp:1127). This tree draws the arms and the weapon body as two Draws
//   into ONE depth buffer, each of which solved its own near and far from its own
//   mesh radius: two mappings of world depth onto the same buffer, which is why a
//   hand and the gun it holds can trade places per pixel.

#include <algorithm>

#include "world_fov.h"

namespace tf2::native {

// [S] clientmode_tf.cpp:622-627: `viewmodel_fov_demo` defaults to 54, on the
// same horizontal 4:3 basis as v_viewmodel_fov. The legacy path's own default
// stays 90 (kDefaultViewModelFovInt): the switch below decides what the number
// MEANS, so it decides the default too -- see settings_store.cpp.
inline constexpr int kViewModelSourceHorizontalFovInt = 70;

// The projection helper takes a vertical angle; while the switch is on the
// setting is horizontal at 4:3. -1 (an angle the trigonometry cannot use) comes
// back as the angle the caller passed, rather than as a projection built from a
// negative tangent.
inline float resolveViewModelVerticalFov(float horizontalDegrees) {
  const float vertical = sourceHorizontalFovToVertical(horizontalDegrees);
  return vertical > 0.0f ? vertical : horizontalDegrees;
}

struct ViewModelProjectionPlanes {
  float verticalFov = 0.0f;
  float nearPlane = 0.0f;
  float farPlane = 0.0f;
};

// One (fov, near, far) for the whole composite.
//
// `armsDistance` is the arms' framing distance (radius * 2.2). The body's far
// plane was already measured from it before this header existed -- the body hangs
// off the arms' grip, so the two share that distance and only their radii differ.
//
// With `unified` off this returns exactly the arms' own solve, so a caller that
// keeps the switch off builds the two matrices it built before, expression for
// expression. With it on, the near plane is the NEARER of the two (neither model
// is cut by the plane in front of it) and the far plane the FURTHER (neither is
// cut by the one behind it): nothing that was visible is clipped, and the depth
// difference between the two draws becomes exactly zero, which is the point.
inline ViewModelProjectionPlanes resolveViewModelProjectionPlanes(
  float armsVerticalFov, float armsRadius, float armsDistance,
  bool weaponEnabled, float weaponRadius, bool unified) {
  ViewModelProjectionPlanes planes{};
  planes.verticalFov = armsVerticalFov;
  planes.nearPlane = std::max(armsRadius * 0.05f, 0.01f);
  planes.farPlane = armsDistance + armsRadius * 4.0f;
  if (!unified || !weaponEnabled) return planes;
  const float weaponSphere = std::max(weaponRadius, 1e-3f);
  planes.nearPlane = std::min(planes.nearPlane, std::max(weaponSphere * 0.05f, 0.01f));
  planes.farPlane = std::max(planes.farPlane, armsDistance + weaponSphere * 4.0f);
  return planes;
}

} // namespace tf2::native
