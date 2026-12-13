#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace tf2::native {

// Built-in frame-pacing telemetry controlled via TF2_FRAME_PACING_LOG=1
// (_wdupenv_s). Tracks a sliding window of frame intervals, >25 ms spikes, and
// per-stage timings (entity interpolation, GPU uploads, D3D+Present, D2D UI).
class FramePacingMonitor {
public:
  struct Sample {
    double frameMs = 0.0;
    double interpMs = 0.0;
    double uploadMs = 0.0;
    double drawPresentMs = 0.0;
    double uiD2dMs = 0.0;
    double latencyWaitMs = 0.0;
  };

  struct Summary {
    std::size_t frames = 0;
    std::size_t totalFrames = 0;
    std::size_t spikesGt25ms = 0;
    double avgFrameMs = 0.0;
    double p95FrameMs = 0.0;
    double p99FrameMs = 0.0;
    double maxFrameMs = 0.0;
    double avgInterpMs = 0.0;
    double avgUploadMs = 0.0;
    double avgDrawPresentMs = 0.0;
    double avgUiD2dMs = 0.0;
    double avgLatencyWaitMs = 0.0;
  };

  static bool envEnabled() {
    wchar_t* value = nullptr;
    std::size_t len = 0;
    if (_wdupenv_s(&value, &len, L"TF2_FRAME_PACING_LOG") != 0 || !value) return false;
    const bool enabled = value[0] == L'1' || value[0] == L'y' || value[0] == L'Y'
      || value[0] == L't' || value[0] == L'T';
    std::free(value);
    return enabled;
  }

  explicit FramePacingMonitor(bool enabled = envEnabled()) : enabled_(enabled) {}

  bool enabled() const { return enabled_; }
  void setEnabled(bool enabled) { enabled_ = enabled; }

  void record(const Sample& sample) {
    if (!enabled_ || !(sample.frameMs > 0.0) || !std::isfinite(sample.frameMs)) return;
    ++totalFrames_;
    if (sample.frameMs > 25.0) ++spikesTotal_;
    if (ring_.size() < kWindowSize) {
      ring_.push_back(sample);
    } else {
      ring_[cursor_] = sample;
      cursor_ = (cursor_ + 1u) % kWindowSize;
    }
  }

  bool shouldEmitPeriodic(std::size_t interval = 120u) const {
    return enabled_ && interval > 0u && totalFrames_ > 0u && (totalFrames_ % interval) == 0u;
  }

  Summary summarize() const {
    Summary out;
    out.totalFrames = totalFrames_;
    out.spikesGt25ms = spikesTotal_;
    out.frames = ring_.size();
    if (ring_.empty()) return out;

    std::array<double, kWindowSize> sorted{};
    double sumFrame = 0.0;
    double sumInterp = 0.0;
    double sumUpload = 0.0;
    double sumDrawPresent = 0.0;
    double sumUiD2d = 0.0;
    double sumWait = 0.0;
    for (std::size_t i = 0; i < ring_.size(); ++i) {
      const auto& s = ring_[i];
      sorted[i] = s.frameMs;
      sumFrame += s.frameMs;
      sumInterp += s.interpMs;
      sumUpload += s.uploadMs;
      sumDrawPresent += s.drawPresentMs;
      sumUiD2d += s.uiD2dMs;
      sumWait += s.latencyWaitMs;
      if (s.frameMs > out.maxFrameMs) out.maxFrameMs = s.frameMs;
    }
    const std::size_t n = ring_.size();
    std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(n));
    const auto pct = [&](double q) {
      const std::size_t idx = std::min<std::size_t>(n - 1u,
        static_cast<std::size_t>(std::ceil(q * static_cast<double>(n))) - 1u);
      return sorted[idx];
    };
    const double inv = 1.0 / static_cast<double>(n);
    out.avgFrameMs = sumFrame * inv;
    out.p95FrameMs = pct(0.95);
    out.p99FrameMs = pct(0.99);
    out.avgInterpMs = sumInterp * inv;
    out.avgUploadMs = sumUpload * inv;
    out.avgDrawPresentMs = sumDrawPresent * inv;
    out.avgUiD2dMs = sumUiD2d * inv;
    out.avgLatencyWaitMs = sumWait * inv;
    return out;
  }

  std::string formatSummaryLine(const char* tag = "periodic") const {
    const Summary s = summarize();
    char buffer[512]{};
    std::snprintf(buffer, sizeof(buffer),
      "frame-pacing: tag=%s totalFrames=%zu windowFrames=%zu avgFrameMs=%.2f p95FrameMs=%.2f "
      "p99FrameMs=%.2f maxFrameMs=%.2f spikesGt25ms=%zu entityInterpMs=%.3f uploadMs=%.3f "
      "drawPresentMs=%.3f uiD2dMs=%.3f latencyWaitMs=%.3f",
      tag ? tag : "periodic", s.totalFrames, s.frames, s.avgFrameMs, s.p95FrameMs,
      s.p99FrameMs, s.maxFrameMs, s.spikesGt25ms, s.avgInterpMs, s.avgUploadMs,
      s.avgDrawPresentMs, s.avgUiD2dMs, s.avgLatencyWaitMs);
    return std::string(buffer);
  }

private:
  static constexpr std::size_t kWindowSize = 240u;
  bool enabled_ = false;
  std::vector<Sample> ring_;
  std::size_t cursor_ = 0;
  std::size_t totalFrames_ = 0;
  std::size_t spikesTotal_ = 0;
};

} // namespace tf2::native
