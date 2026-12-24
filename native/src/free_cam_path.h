#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tf2::native::main_internal {

struct FreeCamPathKeyframe {
  double tick = 0.0;
  float eye[3] = {0.0f, 0.0f, 0.0f};
  float pitch = 0.0f;
  float yaw = 0.0f;
};

class FreeCamPath {
public:
  void addKeyframe(double tick, const float eye[3], float pitch, float yaw) {
    for (auto& kf : keyframes_) {
      if (std::abs(kf.tick - tick) <= 2.0) {
        kf.tick = tick;
        kf.eye[0] = eye[0]; kf.eye[1] = eye[1]; kf.eye[2] = eye[2];
        kf.pitch = pitch; kf.yaw = yaw;
        return;
      }
    }
    FreeCamPathKeyframe kf{};
    kf.tick = tick;
    kf.eye[0] = eye[0]; kf.eye[1] = eye[1]; kf.eye[2] = eye[2];
    kf.pitch = pitch; kf.yaw = yaw;
    keyframes_.push_back(kf);
    std::sort(keyframes_.begin(), keyframes_.end(),
      [](const FreeCamPathKeyframe& a, const FreeCamPathKeyframe& b) { return a.tick < b.tick; });
  }

  void clear() {
    keyframes_.clear();
    playing_ = false;
  }

  std::size_t size() const { return keyframes_.size(); }
  bool playing() const { return playing_ && keyframes_.size() >= 2u; }
  void setPlaying(bool enabled) { playing_ = enabled && keyframes_.size() >= 2u; }
  bool togglePlaying() {
    if (keyframes_.size() < 2u) { playing_ = false; return false; }
    playing_ = !playing_;
    return playing_;
  }

  bool evaluate(double tick, float outEye[3], float& outPitch, float& outYaw) const {
    if (keyframes_.size() < 2u) return false;
    if (tick <= keyframes_.front().tick) {
      const auto& k = keyframes_.front();
      outEye[0] = k.eye[0]; outEye[1] = k.eye[1]; outEye[2] = k.eye[2];
      outPitch = k.pitch; outYaw = k.yaw;
      return true;
    }
    if (tick >= keyframes_.back().tick) {
      const auto& k = keyframes_.back();
      outEye[0] = k.eye[0]; outEye[1] = k.eye[1]; outEye[2] = k.eye[2];
      outPitch = k.pitch; outYaw = k.yaw;
      return true;
    }
    std::size_t seg = 0u;
    for (std::size_t i = 0u; i + 1u < keyframes_.size(); ++i) {
      if (tick >= keyframes_[i].tick && tick <= keyframes_[i + 1u].tick) {
        seg = i;
        break;
      }
    }
    const auto& p1 = keyframes_[seg];
    const auto& p2 = keyframes_[seg + 1u];
    const auto& p0 = seg > 0u ? keyframes_[seg - 1u] : p1;
    const auto& p3 = (seg + 2u < keyframes_.size()) ? keyframes_[seg + 2u] : p2;
    const double span = std::max(1e-4, p2.tick - p1.tick);
    const float t = std::clamp(static_cast<float>((tick - p1.tick) / span), 0.0f, 1.0f);
    const float t2 = t * t;
    const float t3 = t2 * t;
    for (int axis = 0; axis < 3; ++axis) {
      const float v0 = p0.eye[axis];
      const float v1 = p1.eye[axis];
      const float v2 = p2.eye[axis];
      const float v3 = p3.eye[axis];
      outEye[axis] = 0.5f * ((2.0f * v1)
        + (-v0 + v2) * t
        + (2.0f * v0 - 5.0f * v1 + 4.0f * v2 - v3) * t2
        + (-v0 + 3.0f * v1 - 3.0f * v2 + v3) * t3);
    }
    const float smoothT = t * t * (3.0f - 2.0f * t);
    outPitch = p1.pitch + (p2.pitch - p1.pitch) * smoothT;
    float dyaw = std::fmod(p2.yaw - p1.yaw, 360.0f);
    if (dyaw > 180.0f) dyaw -= 360.0f;
    if (dyaw < -180.0f) dyaw += 360.0f;
    outYaw = p1.yaw + dyaw * smoothT;
    return true;
  }

private:
  std::vector<FreeCamPathKeyframe> keyframes_;
  bool playing_ = false;
};

} // namespace tf2::native::main_internal
