#pragma once

// ============================================================================
// T53: one observed projectile position, and the ONLY thing the renderer and the
// overlay builder share.
//
// WHY ITS OWN HEADER, WITH NO INCLUDES AT ALL.
//   native_renderer.h pulls in <d3d11.h>; demo_header.h pulls in the demo
//   decoder. The renderer must not learn about the decoder, and the builder must
//   not need a GPU to be tested. A three-float POD in a header that includes
//   nothing lets both include it without either dependency, and it keeps the two
//   from disagreeing about the struct layout -- which is the failure a duplicated
//   POD would produce silently, since the fields would still compile.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
namespace tf2::native {

struct ProjectileTrackPoint {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  // Age in demo ticks. Zero means the projectile is here now; a point at the
  // linger limit fades out. Carried on the point rather than computed from a
  // clock inside the renderer, so a captured frame is reproducible from
  // (tick, retained rows) alone.
  float ageTicks = 0.0f;
  std::uint16_t entityIndex = 0;
  unsigned generation = 0;
  float maxGapTicks = 1.0f;
  std::int64_t team = 0;
};

struct TrajectorySubdivPoint {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float ageTicks = 0.0f;
  std::int64_t team = 0;
  bool continuousFromPrev = false;
};

inline bool trajectoryBounceDetected(const ProjectileTrackPoint& a,
                                     const ProjectileTrackPoint& b,
                                     const ProjectileTrackPoint& c) {
  const float d1x = b.x - a.x, d1y = b.y - a.y, d1z = b.z - a.z;
  const float d2x = c.x - b.x, d2y = c.y - b.y, d2z = c.z - b.z;
  const float l1 = std::sqrt(d1x * d1x + d1y * d1y + d1z * d1z);
  const float l2 = std::sqrt(d2x * d2x + d2y * d2y + d2z * d2z);
  if (l1 < 1.0e-4f || l2 < 1.0e-4f) return false;
  const float cosAngle = (d1x * d2x + d1y * d2y + d1z * d2z) / (l1 * l2);
  return cosAngle < 0.2f;
}

inline void catmullRomCentripetal(const ProjectileTrackPoint& p0,
                                 const ProjectileTrackPoint& p1,
                                 const ProjectileTrackPoint& p2,
                                 const ProjectileTrackPoint& p3,
                                 float u,
                                 float out[3]) {
  auto distAlpha = [](const ProjectileTrackPoint& a, const ProjectileTrackPoint& b) {
    const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    return std::max(1.0e-3f, std::sqrt(d));
  };
  const float t0 = 0.0f;
  const float t1 = t0 + distAlpha(p0, p1);
  const float t2 = t1 + distAlpha(p1, p2);
  const float t3 = t2 + distAlpha(p2, p3);
  const float t = t1 + u * (t2 - t1);
  auto lerp3 = [](const float a[3], const float b[3], float w, float r[3]) {
    r[0] = a[0] + (b[0] - a[0]) * w;
    r[1] = a[1] + (b[1] - a[1]) * w;
    r[2] = a[2] + (b[2] - a[2]) * w;
  };
  const float q0[3] = {p0.x, p0.y, p0.z};
  const float q1[3] = {p1.x, p1.y, p1.z};
  const float q2[3] = {p2.x, p2.y, p2.z};
  const float q3[3] = {p3.x, p3.y, p3.z};
  float a1[3], a2[3], a3[3], b1[3], b2[3];
  lerp3(q0, q1, (t - t0) / (t1 - t0), a1);
  lerp3(q1, q2, (t - t1) / (t2 - t1), a2);
  lerp3(q2, q3, (t - t2) / (t3 - t2), a3);
  lerp3(a1, a2, (t - t0) / (t2 - t0), b1);
  lerp3(a2, a3, (t - t1) / (t3 - t1), b2);
  lerp3(b1, b2, (t - t1) / (t2 - t1), out);
}

// Builds subdivided Catmull-Rom trajectory chain into out without clearing its capacity.
inline void buildCatmullRomTrajectory(const std::vector<ProjectileTrackPoint>& points,
                                     int subdivSteps,
                                     std::vector<TrajectorySubdivPoint>& out) {
  out.clear();
  if (points.size() < 2) return;
  const int steps = std::clamp(subdivSteps, 1, 8);
  std::size_t runStart = 0;
  auto flushRun = [&](std::size_t begin, std::size_t end) {
    if (end - begin < 2) return;
    for (std::size_t i = begin; i + 1 < end; ++i) {
      const ProjectileTrackPoint& p1 = points[i];
      const ProjectileTrackPoint& p2 = points[i + 1];
      const bool bounceBefore = (i > begin) && trajectoryBounceDetected(points[i - 1], p1, p2);
      const bool bounceAfter = (i + 2 < end) && trajectoryBounceDetected(p1, p2, points[i + 2]);
      const ProjectileTrackPoint& p0 = (i > begin && !bounceBefore) ? points[i - 1] : p1;
      const ProjectileTrackPoint& p3 = (i + 2 < end && !bounceAfter) ? points[i + 2] : p2;
      if (i == begin || bounceBefore) {
        TrajectorySubdivPoint s0;
        s0.x = p1.x; s0.y = p1.y; s0.z = p1.z;
        s0.ageTicks = p1.ageTicks;
        s0.team = p2.team == 2 || p2.team == 3 ? p2.team : p1.team;
        s0.continuousFromPrev = false;
        out.push_back(s0);
      }
      for (int s = 1; s <= steps; ++s) {
        const float u = static_cast<float>(s) / static_cast<float>(steps);
        float pos[3];
        catmullRomCentripetal(p0, p1, p2, p3, u, pos);
        TrajectorySubdivPoint pt;
        pt.x = pos[0]; pt.y = pos[1]; pt.z = pos[2];
        pt.ageTicks = p1.ageTicks + (p2.ageTicks - p1.ageTicks) * u;
        pt.team = p2.team == 2 || p2.team == 3 ? p2.team : p1.team;
        pt.continuousFromPrev = true;
        out.push_back(pt);
      }
    }
  };
  for (std::size_t i = 1; i <= points.size(); ++i) {
    const bool breakRun = (i == points.size())
      || (points[i - 1].entityIndex != points[i].entityIndex)
      || (points[i - 1].generation != points[i].generation)
      || (std::abs(points[i].ageTicks - points[i - 1].ageTicks) > points[i].maxGapTicks);
    if (breakRun) {
      flushRun(runStart, i);
      runStart = i;
    }
  }
}

class TrajectoryRingBuffer {
 public:
  explicit TrajectoryRingBuffer(std::size_t capacity = 4096)
      : storage_(capacity), capacity_(capacity) {}

  void clear() {
    head_ = 0;
    count_ = 0;
  }

  bool syncTick(std::int32_t tick) {
    if (lastTick_ >= 0 && (tick < lastTick_ || (tick - lastTick_) > 32)) {
      clear();
      lastTick_ = tick;
      return true;
    }
    lastTick_ = tick;
    return false;
  }

  void push(const ProjectileTrackPoint& pt) {
    if (capacity_ == 0) return;
    storage_[head_] = pt;
    head_ = (head_ + 1) % capacity_;
    if (count_ < capacity_) ++count_;
  }

  std::size_t size() const { return count_; }
  std::size_t capacity() const { return capacity_; }

  void copyOrdered(std::vector<ProjectileTrackPoint>& out) const {
    out.clear();
    if (count_ == 0 || capacity_ == 0) return;
    const std::size_t start = (count_ < capacity_) ? 0 : head_;
    for (std::size_t i = 0; i < count_; ++i) {
      out.push_back(storage_[(start + i) % capacity_]);
    }
  }

 private:
  std::vector<ProjectileTrackPoint> storage_;
  std::size_t capacity_ = 0;
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  std::int32_t lastTick_ = -1;
};

} // namespace tf2::native
