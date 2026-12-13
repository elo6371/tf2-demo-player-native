// chase_camera.cpp -- see chase_camera.h for the [S] lines this mirrors.
#include "chase_camera.h"

#include <cmath>

namespace tf2::native {

namespace {

bool finite3(const float v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

}  // namespace

bool chaseCameraForward(float pitchDegrees, float yawDegrees, float forward[3]) {
  if (!forward || !std::isfinite(pitchDegrees) || !std::isfinite(yawDegrees)) return false;
  const float deg = 0.01745329252f;
  const float sp = std::sin(pitchDegrees * deg), cp = std::cos(pitchDegrees * deg);
  const float sy = std::sin(yawDegrees * deg), cy = std::cos(yawDegrees * deg);
  // Source angle convention: forward = (cp*cy, cp*sy, -sp).
  const float x = cp * cy;
  const float y = cp * sy;
  const float z = -sp;
  const float length = std::sqrt(x * x + y * y + z * z);
  if (!(length > 1e-6f) || !std::isfinite(length)) return false;
  forward[0] = x / length;
  forward[1] = y / length;
  forward[2] = z / length;
  return true;
}

float chaseCameraDistanceFor(const ChaseCameraState& state,
    const ChaseCameraConfig& config, float deltaSeconds) {
  float minDistance = config.minDistance;
  float maxDistance = config.maxDistance;
  if ((config.modelScale > 0.0f) && std::isfinite(config.modelScale)) {
    const float scaleSquared = config.modelScale * config.modelScale;
    minDistance *= scaleSquared;
    maxDistance *= scaleSquared;
  }
  if (!(minDistance >= 0.0f) || !(maxDistance >= minDistance)) return 0.0f;

  float distance = state.hasDistance ? state.distance : minDistance;
  if (std::isfinite(deltaSeconds) && deltaSeconds > 0.0f) {
    distance += deltaSeconds * config.growRate;  // [S] c_baseplayer.cpp:1525
  }
  if (config.targetAnimating) {
    // [S] c_baseplayer.cpp:1541-1544: reset to the maximum, not to the grown
    // value. The growth above therefore only matters for non-animating targets.
    distance = maxDistance;
  }
  if (distance < minDistance) distance = minDistance;  // [S] :1555
  if (distance > maxDistance) distance = maxDistance;
  return distance;
}

void chaseCameraView(ChaseCameraState& state, const ChaseCameraConfig& config,
    const float targetEye[3], float viewPitch, float viewYaw,
    HullTraceFn trace, void* user, float deltaSeconds, ChaseCameraView& out) {
  out = ChaseCameraView{};
  if (!targetEye || !finite3(targetEye)) return;

  out.pitch = viewPitch;
  out.yaw = viewYaw;
  state.distance = chaseCameraDistanceFor(state, config, deltaSeconds);
  state.hasDistance = true;
  out.distance = state.distance;
  out.wantedDistance = state.distance;

  float forward[3] = {0.0f, 0.0f, -1.0f};
  if (!chaseCameraForward(viewPitch, viewYaw, forward)) return;

  // [S] c_baseplayer.cpp:1561: viewpoint = origin - distance * forward.
  float wanted[3];
  for (int axis = 0; axis < 3; ++axis) {
    wanted[axis] = targetEye[axis] - state.distance * forward[axis];
  }

  if (!finite3(wanted)) return;  // out.valid stays false: no pose, no eye

  out.eye[0] = wanted[0];
  out.eye[1] = wanted[1];
  out.eye[2] = wanted[2];
  out.valid = true;

  if (!trace) return;  // no collision world: the raw point stands, traced=false

  HullTraceResult hit;
  if (!trace(targetEye, wanted, config.hullHalf, config.sweepStep, user, hit)) return;  // no data
  out.traced = true;
  out.fraction = hit.fraction;
  out.blocked = hit.fraction < 1.0f;
  if (!out.blocked) return;

  // [S] c_baseplayer.cpp:1569-1573: pull back to the hit point and report the
  // shortened distance. Source measures origin -> the incoming eyeOrigin; we
  // measure origin -> the pulled-back point, which is the same number while
  // the camera is already tracking (deviation noted in GATE-T62-2-R1 design).
  for (int axis = 0; axis < 3; ++axis) {
    out.eye[axis] = hit.endPosition[axis];
  }
  if (std::isfinite(hit.fraction) && hit.fraction >= 0.0f) {
    out.distance *= hit.fraction;
  }
  state.distance = out.distance;
}

}  // namespace tf2::native
