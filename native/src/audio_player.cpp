#include "audio_player.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace tf2::native {
namespace {

std::size_t g_waveOutOpenCallCount = 0;
// Counted at the waveOutOpen boundary, the only place this backend can reach an
// audio device. Attempts and successes are separate readings because the
// defect shape that matters here -- playback routed to a real player while a
// sink was injected -- must be visible even when the open itself fails (an
// out-of-range device id), which is how the probe exercises it without
// producing sound.
std::atomic<std::uint32_t> g_deviceOpenAttempts{0};
std::atomic<std::uint32_t> g_deviceOpenedCount{0};
// Set only by installWinMmBackend(); null means "the real entry points".
const WinMmBackend* g_installedBackend = nullptr;
// Cleanup outcomes. Counted at the call sites in stop(), not derived from
// lastError(): a string cannot be summed, and the failure this replaced was
// exactly an outcome nobody could read.
std::atomic<std::uint32_t> g_deviceClosedCount{0};
std::atomic<std::uint32_t> g_cleanupFailureCount{0};
std::atomic<std::uint32_t> g_deadHandleCount{0};
// --audio-device-recover (2026-11-22). Read on the playback path only.
std::atomic<bool> g_deviceRecover{false};
std::atomic<std::uint32_t> g_deviceFallbackAttempts{0};
std::atomic<std::uint32_t> g_deviceFallbackOpened{0};
// Buffers currently owned. Incremented once the state is published and
// decremented only by releaseState(), so a non-zero value means the driver
// still owns memory this process is holding on purpose.
std::atomic<std::size_t> g_retainedStateCount{0};
std::atomic<std::uint64_t> g_retainedByteCount{0};
std::atomic<std::uint32_t> g_retainedAtExitCount{0};

std::string mmError(MMRESULT result, const char* operation) {
  char buffer[256]{};
  if (winMmBackend().errorText(result, buffer, static_cast<UINT>(sizeof(buffer))) == MMSYSERR_NOERROR) {
    return std::string(operation) + ": " + buffer;
  }
  return std::string(operation) + " failed (MMRESULT=" + std::to_string(result) + ")";
}

std::int16_t readS16(const std::uint8_t* bytes) {
  return static_cast<std::int16_t>(static_cast<std::uint16_t>(bytes[0])
    | (static_cast<std::uint16_t>(bytes[1]) << 8u));
}

void writeS16(std::uint8_t* bytes, std::int32_t sample) {
  const auto bounded = std::clamp(sample, -32768, 32767);
  bytes[0] = static_cast<std::uint8_t>(bounded & 0xff);
  bytes[1] = static_cast<std::uint8_t>((bounded >> 8) & 0xff);
}

// Persistent single-handle WinMM software mixer for production playback.
// Uses CALLBACK_EVENT (avoiding 15.6ms Sleep jitter), pre-converted shared
// stereo float buffers, lock-free active queries, gain ramping, and soft
// limiting to keep dense fights smooth and stall-free on the render thread.
class RealTimeAudioMixer final {
public:
  static constexpr std::uint32_t kMixRate = 44100;
  static constexpr std::size_t kMixFrames = 882; // 20ms per buffer
  static constexpr std::size_t kRingBuffers = 6; // 120ms ring cushion
  static constexpr std::size_t kMaxVoices = 48;
  static constexpr float kGainRampMaxStep = 1.0f / 88.0f; // ~2ms anti-click slew
  static constexpr float kBusHeadroom = 0.65f; // keep overlapping 0dBFS 1P shots below clipping

  enum class PlayOutcome { Played, Suppressed, Failed };

  static RealTimeAudioMixer& instance() {
    static RealTimeAudioMixer mixer;
    return mixer;
  }

  ~RealTimeAudioMixer() { shutdown(); }

  bool ensureStarted(UINT deviceId, std::string& errOut) {
    std::lock_guard<std::mutex> lifeLock(lifecycleMutex_);
    if (deviceLost_.exchange(false, std::memory_order_acq_rel)) {
      shutdownLocked();
    }
    if (running_ && (deviceId_ == deviceId || deviceId == WAVE_MAPPER)) return true;
    if (running_) shutdownLocked();
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = kMixRate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = kMixRate * 4;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    DWORD_PTR callback = event ? reinterpret_cast<DWORD_PTR>(event) : 0u;
    DWORD flags = event ? CALLBACK_EVENT : CALLBACK_NULL;
    ++g_waveOutOpenCallCount;
    g_deviceOpenAttempts.fetch_add(1, std::memory_order_relaxed);
    MMRESULT res = waveOutOpen(&hwo_, deviceId, &fmt, callback, 0, flags);
    if (res != MMSYSERR_NOERROR && deviceId != WAVE_MAPPER && g_deviceRecover.load(std::memory_order_relaxed)) {
      ++g_waveOutOpenCallCount;
      g_deviceOpenAttempts.fetch_add(1, std::memory_order_relaxed);
      res = waveOutOpen(&hwo_, WAVE_MAPPER, &fmt, callback, 0, flags);
      deviceId = WAVE_MAPPER;
    }
    if (res != MMSYSERR_NOERROR) {
      if (event) CloseHandle(event);
      errOut = mmError(res, "waveOutOpen");
      hwo_ = nullptr;
      return false;
    }
    g_deviceOpenedCount.fetch_add(1, std::memory_order_relaxed);
    deviceId_ = deviceId;
    bufferEvent_ = event;
    for (std::size_t i = 0; i < kRingBuffers; ++i) {
      ringPcm_[i].assign(kMixFrames * 2, 0);
      std::memset(&headers_[i], 0, sizeof(WAVEHDR));
      headers_[i].lpData = reinterpret_cast<LPSTR>(ringPcm_[i].data());
      headers_[i].dwBufferLength = static_cast<DWORD>(ringPcm_[i].size() * sizeof(std::int16_t));
      waveOutPrepareHeader(hwo_, &headers_[i], sizeof(WAVEHDR));
      headers_[i].dwFlags |= WHDR_DONE;
    }
    stopRequested_.store(false, std::memory_order_release);
    running_ = true;
    worker_ = std::thread([this]() { mixLoop(); });
    SetThreadPriority(worker_.native_handle(), THREAD_PRIORITY_HIGHEST);
    return true;
  }

  PlayOutcome playVoice(UINT deviceId, const WavPcmData& wav, float volume, float pan,
      std::uint8_t pitch, std::uint64_t& outId, std::string& errOut) {
    outId = 0;
    const double curSpeed = playbackSpeed_.load(std::memory_order_acquire);
    if (curSpeed >= 2.0) return PlayOutcome::Suppressed;
    const std::size_t bytesPerSample = wav.bitsPerSample / 8u;
    const std::size_t frameBytes = static_cast<std::size_t>(wav.channels) * bytesPerSample;
    if (frameBytes == 0 || wav.pcm.size() < frameBytes) return PlayOutcome::Suppressed;
    if (!ensureStarted(deviceId, errOut)) return PlayOutcome::Failed;
    std::shared_ptr<const std::vector<float>> stereo = wav.stereoFloatCache;
    if (!stereo || stereo->empty()) {
      stereo = buildStereoFloatSamples(wav);
      if (!stereo || stereo->empty()) return PlayOutcome::Suppressed;
    }
    const std::size_t frameCount = stereo->size() / 2u;
    const float clampedVol = std::clamp(volume, 0.0f, 1.0f);
    const float clampedPan = std::clamp(pan, -1.0f, 1.0f);
    const float targetL = clampedVol * (clampedPan > 0.0f ? (1.0f - clampedPan) : 1.0f);
    const float targetR = clampedVol * (clampedPan < 0.0f ? (1.0f + clampedPan) : 1.0f);
    const double speedScale = std::clamp(curSpeed, 0.125, 1.99);
    const double pitchScale = static_cast<double>(pitch > 0 ? pitch : 100u) / 100.0;
    const double baseRate = static_cast<double>(wav.sampleRate) / static_cast<double>(kMixRate);
    const double step = baseRate * pitchScale * speedScale;

    std::shared_ptr<const std::vector<float>> evicted;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      Voice* slot = nullptr;
      for (auto& v : voices_) {
        if (!v.active.load(std::memory_order_relaxed)) { slot = &v; break; }
      }
      if (!slot) {
        // Steal the quietest active voice (tie-break oldest) so distant
        // footsteps never cut off loud nearby gunfire or uber cues.
        slot = &voices_[0];
        float slotLoudness = std::max(slot->targetGainL, slot->targetGainR);
        std::uint64_t slotId = slot->id.load(std::memory_order_relaxed);
        for (auto& v : voices_) {
          const float loudness = std::max(v.targetGainL, v.targetGainR);
          const std::uint64_t vid = v.id.load(std::memory_order_relaxed);
          if (loudness < slotLoudness || (loudness == slotLoudness && vid < slotId)) {
            slot = &v;
            slotLoudness = loudness;
            slotId = vid;
          }
        }
      }
      evicted = std::move(slot->samples);
      const std::uint64_t newId = ++nextId_;
      slot->samples = std::move(stereo);
      slot->frameCount = frameCount;
      slot->pos = 0.0;
      slot->baseRate = baseRate;
      slot->pitchScale = pitchScale;
      slot->step = step > 0.01 ? step : 1.0;
      slot->gainL = 0.0f;
      slot->gainR = 0.0f;
      slot->targetGainL = targetL;
      slot->targetGainR = targetR;
      slot->id.store(newId, std::memory_order_relaxed);
      slot->active.store(true, std::memory_order_release);
      outId = newId;
    }
    return PlayOutcome::Played;
  }

  void updateGain(std::uint64_t id, float gain, float pan) {
    if (id == 0) return;
    const float clampedVol = std::clamp(gain, 0.0f, 1.0f);
    const float clampedPan = std::clamp(pan, -1.0f, 1.0f);
    const float targetL = clampedVol * (clampedPan > 0.0f ? (1.0f - clampedPan) : 1.0f);
    const float targetR = clampedVol * (clampedPan < 0.0f ? (1.0f + clampedPan) : 1.0f);
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& v : voices_) {
      if (v.active.load(std::memory_order_relaxed) && v.id.load(std::memory_order_relaxed) == id) {
        v.targetGainL = targetL;
        v.targetGainR = targetR;
        return;
      }
    }
  }

  void updatePitch(std::uint64_t id, std::uint8_t pitch) {
    if (id == 0 || pitch == 0) return;
    const double speedScale = std::clamp(playbackSpeed_.load(std::memory_order_acquire), 0.125, 1.99);
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& v : voices_) {
      if (v.active.load(std::memory_order_relaxed) && v.id.load(std::memory_order_relaxed) == id) {
        v.pitchScale = static_cast<double>(pitch) / 100.0;
        const double nextStep = v.baseRate * v.pitchScale * speedScale;
        v.step = nextStep > 0.01 ? nextStep : 1.0;
        return;
      }
    }
  }

  void stopVoice(std::uint64_t id) {
    if (id == 0) return;
    std::shared_ptr<const std::vector<float>> evicted;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto& v : voices_) {
        if (v.active.load(std::memory_order_relaxed) && v.id.load(std::memory_order_relaxed) == id) {
          evicted = clearVoice(v);
          break;
        }
      }
    }
  }

  void stopAll() {
    std::vector<std::shared_ptr<const std::vector<float>>> garbage;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto& v : voices_) {
        if (auto old = clearVoice(v)) garbage.push_back(std::move(old));
      }
    }
  }

  void setPlaybackSpeed(double speed) {
    const double clamped = std::clamp(speed, 0.1, 8.0);
    const double prev = playbackSpeed_.exchange(clamped, std::memory_order_acq_rel);
    if (clamped == prev) return;
    std::vector<std::shared_ptr<const std::vector<float>>> garbage;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (clamped >= 2.0) {
        for (auto& v : voices_) {
          if (auto old = clearVoice(v)) garbage.push_back(std::move(old));
        }
      } else {
        const double speedScale = std::clamp(clamped, 0.125, 1.99);
        for (auto& v : voices_) {
          if (!v.active.load(std::memory_order_relaxed)) continue;
          const double nextStep = v.baseRate * v.pitchScale * speedScale;
          v.step = nextStep > 0.01 ? nextStep : 1.0;
        }
      }
    }
  }

  bool isActive(std::uint64_t id) const {
    if (id == 0) return false;
    for (const auto& v : voices_) {
      if (v.active.load(std::memory_order_acquire)
          && v.id.load(std::memory_order_relaxed) == id) {
        return true;
      }
    }
    return false;
  }

private:
  struct Voice {
    std::atomic<std::uint64_t> id{0};
    std::shared_ptr<const std::vector<float>> samples;
    std::size_t frameCount = 0;
    double pos = 0.0;
    double baseRate = 1.0;
    double pitchScale = 1.0;
    double step = 1.0;
    float gainL = 1.0f;
    float gainR = 1.0f;
    float targetGainL = 1.0f;
    float targetGainR = 1.0f;
    std::atomic<bool> active{false};
  };

  static std::shared_ptr<const std::vector<float>> clearVoice(Voice& v) {
    v.active.store(false, std::memory_order_release);
    v.frameCount = 0;
    return std::move(v.samples);
  }

  void shutdown() {
    std::lock_guard<std::mutex> lifeLock(lifecycleMutex_);
    shutdownLocked();
  }

  void shutdownLocked() {
    stopRequested_.store(true, std::memory_order_release);
    if (bufferEvent_) SetEvent(bufferEvent_);
    if (worker_.joinable()) worker_.join();
    if (hwo_) {
      waveOutReset(hwo_);
      for (std::size_t i = 0; i < kRingBuffers; ++i) {
        waveOutUnprepareHeader(hwo_, &headers_[i], sizeof(WAVEHDR));
      }
      waveOutClose(hwo_);
      g_deviceClosedCount.fetch_add(1, std::memory_order_relaxed);
      hwo_ = nullptr;
    }
    if (bufferEvent_) {
      CloseHandle(bufferEvent_);
      bufferEvent_ = nullptr;
    }
    running_ = false;
  }

  void mixLoop() {
    std::array<float, kMixFrames * 2> mixBuf{};
    std::vector<std::shared_ptr<const std::vector<float>>> garbage;
    int consecutiveWriteErrors = 0;
    // Stereo-linked dynamic peak limiter state (instant attack, ~60ms release)
    // replaces instantaneous tanh waveshaping that clipped loud 1P sounds.
    float limiterEnv = 1.0f;
    constexpr float kLimiterThreshold = 0.88f;
    constexpr float kLimiterRelease = 0.99962f; // exp(-1 / (0.060 * 44100))
    while (!stopRequested_.load(std::memory_order_acquire)) {
      bool wroteAny = false;
      bool lost = false;
      for (std::size_t b = 0; b < kRingBuffers; ++b) {
        if ((headers_[b].dwFlags & WHDR_DONE) == 0) continue;
        mixBuf.fill(0.0f);
        garbage.clear();
        {
          std::lock_guard<std::mutex> lock(mutex_);
          for (auto& v : voices_) {
            if (!v.active.load(std::memory_order_relaxed) || v.frameCount == 0 || !v.samples) continue;
            const float* src = v.samples->data();
            const std::size_t count = v.frameCount;
            double pos = v.pos;
            const double step = v.step;
            float gL = v.gainL;
            float gR = v.gainR;
            const float tL = v.targetGainL;
            const float tR = v.targetGainR;
            bool finished = false;
            for (std::size_t f = 0; f < kMixFrames; ++f) {
              const std::size_t idx = static_cast<std::size_t>(pos);
              if (idx >= count) { finished = true; break; }
              const float dL = tL - gL;
              const float dR = tR - gR;
              if (dL != 0.0f) gL += std::clamp(dL, -kGainRampMaxStep, kGainRampMaxStep);
              if (dR != 0.0f) gR += std::clamp(dR, -kGainRampMaxStep, kGainRampMaxStep);
              const std::size_t idx2 = idx + 1 < count ? idx + 1 : idx;
              const float frac = static_cast<float>(pos - static_cast<double>(idx));
              const float sl = src[idx * 2] * (1.0f - frac) + src[idx2 * 2] * frac;
              const float sr = src[idx * 2 + 1] * (1.0f - frac) + src[idx2 * 2 + 1] * frac;
              mixBuf[f * 2] += sl * gL;
              mixBuf[f * 2 + 1] += sr * gR;
              pos += step;
            }
            if (finished) {
              if (auto old = clearVoice(v)) garbage.push_back(std::move(old));
            } else {
              v.pos = pos;
              v.gainL = gL;
              v.gainR = gR;
            }
          }
        }
        garbage.clear();
        auto& out = ringPcm_[b];
        for (std::size_t f = 0; f < kMixFrames; ++f) {
          const float l = mixBuf[f * 2] * kBusHeadroom;
          const float r = mixBuf[f * 2 + 1] * kBusHeadroom;
          const float peak = std::max(std::fabs(l), std::fabs(r));
          const float desiredGain = peak > kLimiterThreshold ? (kLimiterThreshold / peak) : 1.0f;
          if (desiredGain < limiterEnv) {
            limiterEnv = desiredGain;
          } else {
            limiterEnv = desiredGain + (limiterEnv - desiredGain) * kLimiterRelease;
          }
          out[f * 2] = static_cast<std::int16_t>(std::clamp(l * limiterEnv, -1.0f, 1.0f) * 32767.0f);
          out[f * 2 + 1] = static_cast<std::int16_t>(std::clamp(r * limiterEnv, -1.0f, 1.0f) * 32767.0f);
        }
        headers_[b].dwFlags &= ~WHDR_DONE;
        const MMRESULT wr = waveOutWrite(hwo_, &headers_[b], sizeof(WAVEHDR));
        if (wr != MMSYSERR_NOERROR) {
          headers_[b].dwFlags |= WHDR_DONE;
          if (++consecutiveWriteErrors >= 4) {
            deviceLost_.store(true, std::memory_order_release);
            lost = true;
            break;
          }
        } else {
          consecutiveWriteErrors = 0;
          wroteAny = true;
        }
      }
      if (lost) break;
      if (!wroteAny) {
        if (bufferEvent_) WaitForSingleObject(bufferEvent_, 50);
        else Sleep(5);
      }
    }
  }

  mutable std::mutex lifecycleMutex_;
  mutable std::mutex mutex_;
  HWAVEOUT hwo_ = nullptr;
  HANDLE bufferEvent_ = nullptr;
  UINT deviceId_ = WAVE_MAPPER;
  bool running_ = false;
  std::atomic<bool> stopRequested_{false};
  std::atomic<bool> deviceLost_{false};
  std::thread worker_;
  std::array<std::vector<std::int16_t>, kRingBuffers> ringPcm_;
  std::array<WAVEHDR, kRingBuffers> headers_{};
  std::array<Voice, kMaxVoices> voices_{};
  std::uint64_t nextId_ = 0;
  std::atomic<double> playbackSpeed_{1.0};
};

} // namespace

const WinMmBackend& productionWinMmBackend() {
  static const WinMmBackend backend = [] {
    WinMmBackend result;
    // WinMM device volume can be shared by multiple waveOut handles.
    // Apply gain and stereo balance to each voice's PCM at submission.
    result.setPlaybackRate = &waveOutSetPlaybackRate;
    return result;
  }();
  return backend;
}

const WinMmBackend& winMmBackend() {
  const WinMmBackend* installed = g_installedBackend;
  return installed != nullptr ? *installed : productionWinMmBackend();
}

void installWinMmBackend(const WinMmBackend* backend) { g_installedBackend = backend; }

std::size_t waveOutOpenCalls() { return g_waveOutOpenCallCount; }
std::uint32_t audioDeviceOpenAttempts() {
  return g_deviceOpenAttempts.load(std::memory_order_relaxed);
}

std::uint32_t audioDeviceOpenedCount() {
  return g_deviceOpenedCount.load(std::memory_order_relaxed);
}

std::uint32_t audioDeviceClosedCount() {
  return g_deviceClosedCount.load(std::memory_order_relaxed);
}

std::uint32_t audioCleanupFailureCount() {
  return g_cleanupFailureCount.load(std::memory_order_relaxed);
}

void setAudioDeviceRecover(bool enabled) {
  g_deviceRecover.store(enabled, std::memory_order_relaxed);
}
bool audioDeviceRecoverEnabled() { return g_deviceRecover.load(std::memory_order_relaxed); }
std::uint32_t audioDeviceFallbackAttempts() {
  return g_deviceFallbackAttempts.load(std::memory_order_relaxed);
}
std::uint32_t audioDeviceFallbackOpened() {
  return g_deviceFallbackOpened.load(std::memory_order_relaxed);
}
std::uint32_t audioDeadHandleCount() {
  return g_deadHandleCount.load(std::memory_order_relaxed);
}

std::size_t audioRetainedStateCount() {
  return g_retainedStateCount.load(std::memory_order_relaxed);
}

std::uint64_t audioRetainedByteCount() {
  return g_retainedByteCount.load(std::memory_order_relaxed);
}

std::uint32_t audioRetainedAtExitCount() {
  return g_retainedAtExitCount.load(std::memory_order_relaxed);
}

std::shared_ptr<const std::vector<float>> buildStereoFloatSamples(const WavPcmData& wav) {
  if (!wav.valid || wav.encoding != WavEncoding::Pcm || wav.pcm.empty()) return {};
  if ((wav.bitsPerSample != 8 && wav.bitsPerSample != 16) || wav.channels == 0 || wav.channels > 2) return {};
  const std::size_t bytesPerSample = wav.bitsPerSample / 8u;
  const std::size_t frameBytes = static_cast<std::size_t>(wav.channels) * bytesPerSample;
  if (frameBytes == 0 || wav.pcm.size() < frameBytes) return {};
  const std::size_t frameCount = wav.pcm.size() / frameBytes;
  auto stereo = std::make_shared<std::vector<float>>();
  stereo->resize(frameCount * 2u);
  const std::uint8_t* src = wav.pcm.data();
  float* dst = stereo->data();
  for (std::size_t i = 0; i < frameCount; ++i) {
    float l = 0.0f, r = 0.0f;
    if (wav.bitsPerSample == 16) {
      l = static_cast<float>(readS16(src + i * frameBytes)) / 32768.0f;
      r = wav.channels == 2 ? static_cast<float>(readS16(src + i * frameBytes + 2)) / 32768.0f : l;
    } else {
      l = (static_cast<float>(src[i * frameBytes]) - 128.0f) / 128.0f;
      r = wav.channels == 2 ? (static_cast<float>(src[i * frameBytes + 1]) - 128.0f) / 128.0f : l;
    }
    dst[i * 2u] = l;
    dst[i * 2u + 1u] = r;
  }
  return stereo;
}

bool applyPcmPan(std::vector<std::uint8_t>& pcm, std::uint16_t& channels,
    std::uint16_t bitsPerSample, float volume, float pan) {
  if ((channels != 1 && channels != 2) || (bitsPerSample != 8 && bitsPerSample != 16)
      || !std::isfinite(volume) || !std::isfinite(pan) || pcm.empty()) return false;
  const float clampedVolume = std::clamp(volume, 0.0f, 1.0f);
  const float clampedPan = std::clamp(pan, -1.0f, 1.0f);
  const std::size_t bytesPerSample = bitsPerSample / 8u;
  const std::size_t inputFrameBytes = bytesPerSample * channels;
  if (pcm.size() % inputFrameBytes != 0) return false;
  const float leftGain = clampedVolume * (clampedPan > 0.0f ? 1.0f - clampedPan : 1.0f);
  const float rightGain = clampedVolume * (clampedPan < 0.0f ? 1.0f + clampedPan : 1.0f);
  if (channels == 1) {
    std::vector<std::uint8_t> stereo;
    if (pcm.size() > (std::numeric_limits<std::size_t>::max() / 2u)) return false;
    stereo.resize(pcm.size() * 2u);
    for (std::size_t in = 0, out = 0; in < pcm.size(); in += bytesPerSample, out += bytesPerSample * 2u) {
      if (bitsPerSample == 8) {
        const float centered = static_cast<float>(static_cast<int>(pcm[in]) - 128);
        stereo[out] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + centered * leftGain)), 0, 255));
        stereo[out + 1] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + centered * rightGain)), 0, 255));
      } else {
        const auto sample = static_cast<float>(readS16(&pcm[in]));
        writeS16(&stereo[out], static_cast<std::int32_t>(std::lround(sample * leftGain)));
        writeS16(&stereo[out + 2], static_cast<std::int32_t>(std::lround(sample * rightGain)));
      }
    }
    pcm = std::move(stereo);
    channels = 2;
    return true;
  }
  for (std::size_t at = 0; at < pcm.size(); at += bytesPerSample * 2u) {
    if (bitsPerSample == 8) {
      const auto left = static_cast<float>(static_cast<int>(pcm[at]) - 128);
      const auto right = static_cast<float>(static_cast<int>(pcm[at + 1]) - 128);
      pcm[at] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + left * leftGain)), 0, 255));
      pcm[at + 1] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + right * rightGain)), 0, 255));
    } else {
      writeS16(&pcm[at], static_cast<std::int32_t>(std::lround(readS16(&pcm[at]) * leftGain)));
      writeS16(&pcm[at + 2], static_cast<std::int32_t>(std::lround(readS16(&pcm[at + 2]) * rightGain)));
    }
  }
  return true;
}

AudioPlayer::~AudioPlayer() {
  stop();
  // The destructor is the last cleanup opportunity. If the driver still holds
  // the buffer, the state is kept rather than freed: freeing it would hand the
  // device memory the allocator is about to reuse, and that is a crash in a
  // driver thread with no line of product code to point at. Counted, so the
  // leak is a reading instead of a surprise.
  if (playback_ != nullptr) g_retainedAtExitCount.fetch_add(1, std::memory_order_relaxed);
}
static DWORD winMmStereoGain(float gain, float pan) {
  const float level = std::clamp(gain, 0.0f, 1.0f) * 65535.0f;
  const float balance = std::clamp(pan, -1.0f, 1.0f);
  const auto left = static_cast<WORD>(std::lround(level * (1.0f - std::max(balance, 0.0f))));
  const auto right = static_cast<WORD>(std::lround(level * (1.0f + std::min(balance, 0.0f))));
  return MAKELONG(left, right);
}

bool AudioPlayer::play(const WavPcmData& wav, float volume, float pan, std::uint8_t pitch) {
  // A voice the driver will not release is not a retry point. Retrying here
  // repeats the failing cleanup on every scheduled sound -- one device fault
  // becomes a stream of driver calls that buries the error which caused it.
  // The retry is stop(), which the caller of a failed play runs anyway.
  if (stuck_) return false;
  stop();
  if (playback_) return false;
  lastError_.clear();
  if (!wav.valid || wav.encoding != WavEncoding::Pcm || wav.pcm.empty()) {
    lastError_ = "only non-empty PCM WAV data can be played";
    return false;
  }
  const auto bytesPerSample = static_cast<std::uint32_t>(wav.bitsPerSample / 8u);
  const auto expectedBlockAlign = static_cast<std::uint32_t>(wav.channels) * bytesPerSample;
  const auto expectedByteRate = static_cast<std::uint64_t>(wav.sampleRate) * expectedBlockAlign;
  if ((wav.bitsPerSample != 8 && wav.bitsPerSample != 16) || wav.channels == 0
      || wav.channels > 2 || wav.sampleRate == 0 || wav.blockAlign == 0
      || expectedBlockAlign == 0 || wav.blockAlign != expectedBlockAlign
      || expectedByteRate > std::numeric_limits<std::uint32_t>::max()
      || wav.byteRate != expectedByteRate || wav.pcm.size() % wav.blockAlign != 0
      || wav.pcm.size() > std::numeric_limits<DWORD>::max()
      || !std::isfinite(volume) || !std::isfinite(pan)) {
    lastError_ = "WAV format is unsupported by the native output path";
    return false;
  }
  if (g_installedBackend == nullptr && (deviceId_ == WAVE_MAPPER || deviceId_ < waveOutGetNumDevs())) {
    std::string err;
    std::uint64_t id = 0;
    const auto outcome = RealTimeAudioMixer::instance().playVoice(deviceId_, wav, volume, pan, pitch, id, err);
    if (outcome == RealTimeAudioMixer::PlayOutcome::Played) {
      mixerVoiceId_ = id;
      return true;
    }
    if (outcome == RealTimeAudioMixer::PlayOutcome::Suppressed) {
      // Handled by the real-time mixer (e.g. speed >= 2x mute); never fall
      // through to synchronous per-sound waveOutOpen on the render thread.
      return true;
    }
    if (!err.empty()) { lastError_ = err; return false; }
  }

  std::vector<std::uint8_t> mixedPcm = wav.pcm;
  std::uint16_t outputChannels = wav.channels;
  const auto setVolume = winMmBackend().setVolume;
  if (!applyPcmPan(mixedPcm, outputChannels, wav.bitsPerSample,
        setVolume ? 1.0f : volume, setVolume ? 0.0f : pan)) {
    lastError_ = "PCM pan conversion failed";
    return false;
  }
  if (mixedPcm.size() > std::numeric_limits<DWORD>::max()) {
    lastError_ = "mixed PCM buffer exceeds WinMM limit";
    return false;
  }
  WAVEFORMATEX format{};
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = outputChannels;
  format.wBitsPerSample = wav.bitsPerSample;
  format.nBlockAlign = static_cast<WORD>(outputChannels * (wav.bitsPerSample / 8u));
  const auto outputRate = (static_cast<std::uint64_t>(wav.sampleRate) * pitch + 50u) / 100u;
  const auto outputByteRate = outputRate * format.nBlockAlign;
  if (outputRate == 0 || outputByteRate > std::numeric_limits<DWORD>::max()) {
    lastError_ = "pitched PCM rate is unsupported by the native output path";
    return false;
  }
  format.nSamplesPerSec = static_cast<DWORD>(outputRate);
  format.nAvgBytesPerSec = static_cast<DWORD>(outputByteRate);
  format.cbSize = 0;
  auto* playback = new PlaybackState{};
  ++g_waveOutOpenCallCount;
  g_deviceOpenAttempts.fetch_add(1, std::memory_order_relaxed);
  MMRESULT result = winMmBackend().open(&playback->output, deviceId_, &format, 0, 0, CALLBACK_NULL);
  if (result == MMSYSERR_NOERROR) g_deviceOpenedCount.fetch_add(1, std::memory_order_relaxed);
  // --audio-device-recover: only the two answers that mean "that device is gone"
  // are retried, and only when a specific device was chosen. A format the driver
  // refuses, or a device that is merely busy, is not something the default
  // device fixes, and retrying it would hide the real error.
  if ((result == MMSYSERR_BADDEVICEID || result == MMSYSERR_NODRIVER)
      && deviceId_ != WAVE_MAPPER && g_deviceRecover.load(std::memory_order_relaxed)) {
    g_deviceFallbackAttempts.fetch_add(1, std::memory_order_relaxed);
    ++g_waveOutOpenCallCount;
    g_deviceOpenAttempts.fetch_add(1, std::memory_order_relaxed);
    result = winMmBackend().open(&playback->output, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (result == MMSYSERR_NOERROR) {
      g_deviceOpenedCount.fetch_add(1, std::memory_order_relaxed);
      g_deviceFallbackOpened.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (result != MMSYSERR_NOERROR) {
    delete playback;
    lastError_ = mmError(result, "waveOutOpen");
    return false;
  }
  playback_ = playback;
  playback_->initialPitch = pitch;
  playback_->adjustableGain = setVolume
    && setVolume(playback_->output, winMmStereoGain(volume, pan)) == MMSYSERR_NOERROR;
  if (setVolume && !playback_->adjustableGain) {
    applyPcmPan(mixedPcm, outputChannels, wav.bitsPerSample, volume, pan);
  }

  playback_->pcm = std::move(mixedPcm);
  g_retainedStateCount.fetch_add(1, std::memory_order_relaxed);
  g_retainedByteCount.fetch_add(static_cast<std::uint64_t>(playback_->pcm.size()),
    std::memory_order_relaxed);
  // Source plays the intro once, then wraps from the end to the WAV loop point.
  const auto frames = playback_->pcm.size() / format.nBlockAlign;
  const bool loop = wav.loop.hasLoop && wav.loop.loopStart < frames;
  const std::size_t introBytes = loop ? wav.loop.loopStart * std::size_t{format.nBlockAlign} : 0;
  playback_->bufferCount = introBytes == 0 ? 1 : 2;
  for (std::size_t i = 0; i < playback_->bufferCount; ++i) {
    auto& buffer = playback_->buffers[i];
    auto& header = buffer.header;
    const bool last = i + 1 == playback_->bufferCount;
    const std::size_t offset = last ? introBytes : 0;
    const auto length = last ? playback_->pcm.size() - offset : introBytes;
    header.lpData = reinterpret_cast<LPSTR>(playback_->pcm.data() + offset);
    header.dwBufferLength = static_cast<DWORD>(length);
    result = winMmBackend().prepare(playback_->output, &header, sizeof(header));
    if (result != MMSYSERR_NOERROR) {
      const std::string primary = mmError(result, "waveOutPrepareHeader");
      stop();
      lastError_ = primary;
      return false;
    }
    buffer.prepared = true;
    if (last && loop) {
      header.dwFlags |= WHDR_BEGINLOOP | WHDR_ENDLOOP;
      header.dwLoops = std::numeric_limits<DWORD>::max();
    }
    result = winMmBackend().write(playback_->output, &header, sizeof(header));
    if (result != MMSYSERR_NOERROR) {
      const std::string primary = mmError(result, "waveOutWrite");
      stop();
      lastError_ = primary;
      return false;
    }
  }
  return true;
}

void AudioPlayer::updateGain(float gain, float pan) {
  if (mixerVoiceId_ != 0) {
    RealTimeAudioMixer::instance().updateGain(mixerVoiceId_, gain, pan);
    return;
  }
  const auto setVolume = winMmBackend().setVolume;
  if (playback_ && playback_->adjustableGain && !stuck_ && !finished() && setVolume) {
    setVolume(playback_->output, winMmStereoGain(gain, pan));
  }
}

void AudioPlayer::updatePitch(std::uint8_t pitch) {
  if (mixerVoiceId_ != 0) {
    RealTimeAudioMixer::instance().updatePitch(mixerVoiceId_, pitch);
    return;
  }
  const auto setRate = winMmBackend().setPlaybackRate;
  if (pitch != 0 && playback_ && !stuck_ && !finished() && setRate) {
    const auto base = static_cast<DWORD>(playback_->initialPitch);
    setRate(playback_->output, (static_cast<DWORD>(pitch) * 65536u + base / 2u) / base);
  }
}

void AudioPlayer::releaseState() {
  if (playback_ == nullptr) return;
  g_retainedStateCount.fetch_sub(1, std::memory_order_relaxed);
  g_retainedByteCount.fetch_sub(static_cast<std::uint64_t>(playback_->pcm.size()),
    std::memory_order_relaxed);
  delete playback_;
  playback_ = nullptr;
  stuck_ = false;
}

void AudioPlayer::noteCleanupFailure(MMRESULT result, const char* operation) {
  const std::string message = mmError(result, operation);
  lastCleanupError_ = message;
  // Also the current error: for a plain stop() this *is* the reason the voice
  // is still open, and play() restores its own root cause after calling stop().
  lastError_ = message;
  g_cleanupFailureCount.fetch_add(1, std::memory_order_relaxed);
}

void AudioPlayer::stopAllRealTimeVoices() {
  if (!g_installedBackend) RealTimeAudioMixer::instance().stopAll();
}

void AudioPlayer::setRealTimePlaybackSpeed(double speed) {
  if (!g_installedBackend) RealTimeAudioMixer::instance().setPlaybackSpeed(speed);
}

void AudioPlayer::stop() {
  if (mixerVoiceId_ != 0) {
    RealTimeAudioMixer::instance().stopVoice(mixerVoiceId_);
    mixerVoiceId_ = 0;
  }
  if (playback_ == nullptr) {
    stuck_ = false;
    return;
  }
  // Cleanup is a sequence of independent confirmations, not a chain a single
  // refusal can end. It used to be a chain: a refused reset returned before
  // unprepare and close were even attempted, which is how one transient driver
  // hiccup held the device open until the next attempt (QA2-04).
  // Keep the PCM and WAVEHDR alive until WinMM confirms the device is closed.
  MMRESULT result = winMmBackend().reset(playback_->output);
  if (result == MMSYSERR_INVALHANDLE) {
    // The handle is already gone, so no driver can be writing through it: this
    // is the one failure that still permits a free. Retaining the buffer here
    // would be a leak with nothing left to protect.
    g_deadHandleCount.fetch_add(1, std::memory_order_relaxed);
    releaseState();
    lastError_.clear();
    lastCleanupError_.clear();
    return;
  }
  if (result != MMSYSERR_NOERROR) {
    noteCleanupFailure(result, "waveOutReset");
  }
  // Unprepare is attempted whenever this process prepared the buffer, including
  // after a refused reset: the driver can still accept it, and the header's
  // WHDR_PREPARED bit is not ours to trust (QA2-09).
  for (std::size_t i = 0; i < playback_->bufferCount; ++i) {
    auto& buffer = playback_->buffers[i];
    if (!buffer.prepared) continue;
    result = winMmBackend().unprepare(playback_->output, &buffer.header, sizeof(buffer.header));
    if (result == MMSYSERR_NOERROR || result == WAVERR_UNPREPARED) {
      // WAVERR_UNPREPARED means the driver had already dropped it: the buffer
      // is in the state this step wanted, so it is not a cleanup failure.
      buffer.prepared = false;
    } else {
      noteCleanupFailure(result, "waveOutUnprepareHeader");
    }
  }
  // Close is attempted even when reset or unprepare was refused. It is the step
  // whose answer decides whether the buffer may be freed, and a driver that
  // refused one step can still accept this one; gating it behind the earlier
  // steps is what turned one refusal into a leak (QA2-04). The decision rests
  // on close alone: a success (or a dead handle) is the only confirmation that
  // no driver is still writing through the buffer.
  result = winMmBackend().close(playback_->output);
  if (result == MMSYSERR_NOERROR || result == MMSYSERR_INVALHANDLE) {
    if (result == MMSYSERR_INVALHANDLE) g_deadHandleCount.fetch_add(1, std::memory_order_relaxed);
    g_deviceClosedCount.fetch_add(1, std::memory_order_relaxed);
    releaseState();
    lastError_.clear();
    lastCleanupError_.clear();
    return;
  }
  noteCleanupFailure(result, "waveOutClose");
  // The driver will not let go. Freeing the buffer would hand the device memory
  // the allocator may already have reused, so it is kept and the voice marked
  // stuck: play() will not retry it, stop() will -- that is the only retry
  // point -- and the counters make the retention readable. Bounded by one
  // buffer per voice, i.e. at most kVoiceCount per scheduler; it does not grow
  // with the number of calls, which is what separates this from a leak.
  stuck_ = true;
}

bool AudioPlayer::playing() const {
  if (mixerVoiceId_ != 0) return RealTimeAudioMixer::instance().isActive(mixerVoiceId_);
  return playback_ != nullptr;
}

bool AudioPlayer::finished() const {
  if (mixerVoiceId_ != 0) return !RealTimeAudioMixer::instance().isActive(mixerVoiceId_);
  return playback_ != nullptr
    && (playback_->buffers[playback_->bufferCount - 1].header.dwFlags & WHDR_DONE) != 0;
}

void AudioEventScheduler::reset(std::int32_t tick) {
  // A reset that moves the cursor backwards is a recovery: the caller wants the
  // range it already consumed to be replayable (reverse, seek, tick regression).
  // Counted before the counters are cleared, and carried across the clear,
  // because it describes the scheduler's life rather than the current window --
  // a value wiped by every reset could never be read from the final stats.
  if (initialized_ && tick < lastTick_) ++stats_.reverseRecoveries;
  const std::size_t keepReverseRecoveries = stats_.reverseRecoveries;
  const std::size_t keepDuplicateTicks = stats_.duplicateTicks;
  // T93-D (T85 defect D): `initialized_` means "reset() has run", not "a range has
  // been consumed", and the startup reset(0) in main.cpp sets it. A resume that
  // followed a paused start therefore re-entered at tick 0 with lastTick_ = 0 and
  // the range 1..0 played nothing: the 746 events at tick 0 (14.0% of the
  // timeline, measured on the T85 audio fixture) were lost -- a whole run read
  // events_seen=10.
  //
  // Dedupe basis: lastTick_ >= 0 is precisely "this scheduler has consumed a
  // range". While it is still -1 nothing has been played, so the reset is
  // INCLUSIVE of the tick it names; once a range has been consumed the old
  // exclusive behaviour stands, which is what makes "pause at T, resume at T"
  // not replay T. replace_all: none of the two call shapes is affected.
  lastTick_ = lastTick_ >= 0 ? tick : tick - 1;
  initialized_ = true;
  stats_ = {};
  stats_.reverseRecoveries = keepReverseRecoveries;
  stats_.duplicateTicks = keepDuplicateTicks;
  nextVoice_ = 0;
  for (auto& player : players_) player.stop();
  voiceSources_.fill(VoiceSource{});
  stopped_ = activeVoiceCount() != 0;
}

void AudioEventScheduler::stop() {
  for (auto& player : players_) player.stop();
  voiceSources_.fill(VoiceSource{});
  stopped_ = true;
}

void AudioEventScheduler::setMasterVolume(float volume) {
  if (!std::isfinite(volume)) return;
  const float gain = std::clamp(volume, 0.0f, 1.0f);
  if (gain == 0.0f && masterVolume_ > 0.0f) {
    for (auto& player : players_) player.stop();
    voiceSources_.fill(VoiceSource{});
  } else if (gain != masterVolume_) {
    for (std::size_t i = 0; i < players_.size(); ++i) {
      const auto& source = voiceSources_[i];
      players_[i].updateGain(source.volume * source.spatialGain * gain, source.pan);
    }
  }
  masterVolume_ = gain;
}

void AudioEventScheduler::setListenerPosition(float x, float y, float z) {
  listenerYawKnown_ = false;
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
    listenerValid_ = false;
    lastSpatialMix_ = {};
    return;
  }
  listener_[0] = x; listener_[1] = y; listener_[2] = z;
  listenerValid_ = true;
}

void AudioEventScheduler::setListenerPose(float x, float y, float z, float yawDegrees) {
  setListenerPosition(x, y, z);
  listenerYawKnown_ = listenerValid_ && std::isfinite(yawDegrees);
  listenerYawDegrees_ = yawDegrees;
}

std::size_t AudioEventScheduler::activeVoiceCount() const {
  std::size_t active = 0;
  for (const auto& player : players_) {
    // playing() alone is not "this voice is still audible". A device that
    // refused one close left playing() true forever, reset() turned that into
    // stopped_ = true, and advance() then answered every later tick with the
    // same stats -- permanent silence after a single hiccup, with no counter
    // to show it (QA2-02). A stuck voice is still reported, but as stuck.
    if (player.playing() && !player.stuck()) ++active;
  }
  return active;
}

std::size_t AudioEventScheduler::stuckVoiceCount() const {
  std::size_t stuck = 0;
  for (const auto& player : players_) {
    if (player.stuck()) ++stuck;
  }
  return stuck;
}

SpatialMix AudioEventScheduler::mixFor(const float origin[3], std::uint16_t soundLevel, bool nonSpatial) const {
  if (nonSpatial || !listenerValid_) return {1.0f, 0.0f};
  // The two paths differ only by how the reference radius is chosen: the
  // shipped one scales 36 u by the event's own level, the N21(a2) switch pins
  // it. Keeping computeSpatialMix() out of the default is the point of
  // task-26: its (1 - d/2048)^rolloff curve both flattened the level dimension
  // and cut to silence at 2048 u, where the reference player keeps an inverse
  // tail.
  auto mix = spatialReference_ ? computeSpatialMixReference(origin, listener_)
                               : computeSpatialMixSourceLevel(origin, listener_, soundLevel);
  if (listenerYawKnown_) {
    const float dx = origin[0] - listener_[0];
    const float dy = origin[1] - listener_[1];
    const float distance = std::hypot(dx, dy);
    const float yaw = listenerYawDegrees_ * 0.017453292519943295f;
    // Source AngleVectors gives right = (sin(yaw), -cos(yaw), 0) at zero roll.
    // Attenuate pan smoothly to center within 64 units so 1st-person self sounds
    // (feet/weapon origin vs eye listener) never snap between hard-left and hard-right.
    constexpr float kNearPanRadius = 64.0f;
    if (distance > 0.0001f) {
      const float rawPan = std::clamp((dx * std::sin(yaw) - dy * std::cos(yaw)) / distance, -1.0f, 1.0f);
      mix.pan = rawPan * std::clamp(distance / kNearPanRadius, 0.0f, 1.0f);
    } else {
      mix.pan = 0.0f;
    }
  }
  return mix;
}

AudioScheduleStats AudioEventScheduler::advance(const SoundEventTimeline& timeline, std::int32_t tick) {
  if (tick < 0 || stopped_) return stats_;
  for (std::size_t i = 0; i < players_.size(); ++i) {
    auto& player = players_[i];
    if (!player.playing() || player.stuck() || player.finished()) continue;
    auto& source = voiceSources_[i];
    if (entityOriginResolver_ && source.entityIndex > 0) {
      float liveOrigin[3]{};
      if (entityOriginResolver_(source.entityIndex, liveOrigin)
          && std::isfinite(liveOrigin[0]) && std::isfinite(liveOrigin[1]) && std::isfinite(liveOrigin[2])) {
        source.origin[0] = liveOrigin[0];
        source.origin[1] = liveOrigin[1];
        source.origin[2] = liveOrigin[2];
      }
    }
    const auto mix = mixFor(source.origin, source.soundLevel, source.nonSpatial);
    if (mix.gain == source.spatialGain && mix.pan == source.pan) continue;
    source.spatialGain = mix.gain;
    source.pan = mix.pan;
    player.updateGain(source.volume * mix.gain * masterVolume_, mix.pan);
  }
  if (lastTick_ >= tick) { ++stats_.duplicateTicks; return stats_; }
  stopped_ = false;
  timeline.forEachRange(lastTick_ + 1, tick, [&](const auto& event) {
    ++stats_.eventsSeen;
    if (event.stop || event.stopEntity) {
      ++stats_.eventsStopCommands;
      for (std::size_t i = 0; i < players_.size(); ++i) {
        const auto& source = voiceSources_[i];
        if (source.entityIndex == event.entityIndex
            && (event.stopEntity || (source.soundIndex == event.soundIndex && source.channel == event.channel))) {
          players_[i].stop();
          voiceSources_[i] = {};
        }
      }
      return;
    }
    if (event.changeVolume || event.changePitch) {
      bool altered = false;
      for (std::size_t i = 0; i < players_.size(); ++i) {
        auto& player = players_[i];
        auto& source = voiceSources_[i];
        if (!player.playing() || player.stuck() || player.finished()
            || source.soundIndex != event.soundIndex || source.entityIndex != event.entityIndex
            || source.channel != event.channel) continue;
        if (event.changeVolume) {
          source.volume = event.volume;
          player.updateGain(source.volume * source.spatialGain * masterVolume_, source.pan);
        }
        if (event.changePitch) player.updatePitch(event.pitch);
        altered = true;
      }
      // Source starts the sample when a volume or pitch update finds no active voice.
      if (altered) return;
    }
    if (event.skipVoice) {
      ++stats_.eventsSkippedVoice;
      return;
    }
    if (!resolver_ && !sharedResolver_) {
      ++stats_.eventsMissingResource;
      return;
    }
    float eventOrigin[3] = {event.origin[0], event.origin[1], event.origin[2]};
    if (!event.nonSpatial && entityOriginResolver_ && event.entityIndex > 0) {
      float liveOrigin[3]{};
      if (entityOriginResolver_(event.entityIndex, liveOrigin)
          && std::isfinite(liveOrigin[0]) && std::isfinite(liveOrigin[1]) && std::isfinite(liveOrigin[2])) {
        eventOrigin[0] = liveOrigin[0];
        eventOrigin[1] = liveOrigin[1];
        eventOrigin[2] = liveOrigin[2];
      }
    }
    lastSpatialMix_ = mixFor(eventOrigin, event.soundLevel, event.nonSpatial);
    // AUD-03: the master gain multiplies the event volume here -- before the
    // missing/inaudible decision below and before applyPcmPan scales the buffer,
    // so a muted master writes silence instead of full-scale samples.
    const float volume = event.volume * lastSpatialMix_.gain * masterVolume_;
    std::shared_ptr<const WavPcmData> sharedWav;
    WavPcmData ownedWav;
    const bool resolved = sharedResolver_
      ? (sharedResolver_(event.name, sharedWav) && sharedWav && sharedWav->valid)
      : (resolver_ != nullptr && resolver_(event.name, ownedWav) && ownedWav.valid);
    static const WavPcmData kEmptyWav{};
    const WavPcmData& wav = sharedWav ? *sharedWav : (resolved ? ownedWav : kEmptyWav);
    // The codec comes from the buffer the resolver produced, so an event whose
    // name says .mp3 but whose bytes decoded as something else is counted as
    // what it was, and a resolver that stopped decoding cannot leave these
    // counters reading a name-derived value. An event that resolved to PCM and
    // was then refused for being inaudible is still an MP3 event this chain
    // carried, so it is counted in seen -- the identity is
    // seen == played + skipped + failed + inaudible.
    const bool fromMp3 = resolved && wav.codec == SoundCodec::Mp3;
    if (fromMp3) ++stats_.mp3EventsSeen;
    const auto observe = [&](const char* outcome) {
      if (contentObserver_) contentObserver_(event, wav, outcome);
    };
    if (!resolved || lastSpatialMix_.isSilent()) {
      ++stats_.eventsMissingResource;
      if (resolved && lastSpatialMix_.isSilent()) {
        // The resource is fine and the listener would not hear it. Named rather
        // than folded into "missing bytes": same total, different fact.
        ++stats_.eventsInaudible;
        if (fromMp3) ++stats_.mp3EventsInaudible;
        observe("inaudible");
      } else if (fromMp3) {
        ++stats_.mp3EventsFailed;
      }
      return;
    }
    const bool pcmShapeValid = wav.encoding == WavEncoding::Pcm
      && (wav.bitsPerSample == 8 || wav.bitsPerSample == 16)
      && wav.channels >= 1 && wav.channels <= 2 && wav.sampleRate != 0
      && wav.blockAlign != 0 && wav.pcm.size() % wav.blockAlign == 0;
    if (!pcmShapeValid) {
      ++stats_.eventsMissingResource;
      if (fromMp3) ++stats_.mp3EventsFailed;
      observe("failed");
      return;
    }
    if (outcomeSink_) {
      // The device-free sink owns the outcome; `skipped` is the explicit
      // "not played, and that is the contract" answer --audio-disabled uses.
      switch (outcomeSink_(wav, volume, lastSpatialMix_.pan)) {
        case PlaybackOutcome::played:
          ++stats_.eventsPlayed;
          if (fromMp3) ++stats_.mp3EventsPlayed;
          observe("played");
          return;
        case PlaybackOutcome::skipped:
          ++stats_.eventsSkippedDisabled;
          if (fromMp3) ++stats_.mp3EventsSkipped;
          observe("skipped");
          return;
        case PlaybackOutcome::failed:
          ++stats_.eventsMissingResource;
          if (fromMp3) ++stats_.mp3EventsFailed;
          observe("failed");
          return;
      }
    }
    bool played = false;
    if (volume == 0.0f && !playbackSink_) {
      ++stats_.eventsSkippedDisabled;
      if (fromMp3) ++stats_.mp3EventsSkipped;
      observe("skipped");
      return;
    }
    if (wavPcmIsPlayable(wav)) {
      if (playbackSink_) {
        played = playbackSink_(wav, volume, lastSpatialMix_.pan);
      } else {
        std::size_t voice = kVoiceCount;
        float quietestGain = std::numeric_limits<float>::infinity();
        for (std::size_t offset = 0; offset < kVoiceCount; ++offset) {
          const auto candidate = (nextVoice_ + offset) % kVoiceCount;
          const auto& player = players_[candidate];
          if (player.stuck()) continue;
          if (!player.playing() || player.finished()) {
            voice = candidate;
            break;
          }
          const float effGain = voiceSources_[candidate].volume * voiceSources_[candidate].spatialGain;
          if (effGain < quietestGain) {
            quietestGain = effGain;
            voice = candidate;
          }
        }
        if (voice == kVoiceCount) {
          const auto now = std::chrono::steady_clock::now();
          if (now >= nextVoiceRecovery_) {
            nextVoiceRecovery_ = now + std::chrono::seconds(1);
            const auto candidate = nextVoice_;
            nextVoice_ = (candidate + 1) % kVoiceCount;
            players_[candidate].stop();
            if (!players_[candidate].stuck()) voice = candidate;
          }
        }
        if (voice < kVoiceCount) {
          auto& player = players_[voice];
          played = player.play(wav, volume, lastSpatialMix_.pan, event.pitch);
          nextVoice_ = (voice + 1) % kVoiceCount;
          if (played) {
            // Named fields rather than a positional aggregate: the voice record
            // grew a level column, and an aggregate would have re-bound the
            // second float to it silently on the next insertion.
            auto& source = voiceSources_[voice];
            source.entityIndex = event.entityIndex;
            source.soundIndex = event.soundIndex;
            source.channel = event.channel;
            source.volume = event.volume;
            source.soundLevel = event.soundLevel;
            source.nonSpatial = event.nonSpatial;
            source.spatialGain = lastSpatialMix_.gain;
            source.pan = lastSpatialMix_.pan;
            source.origin[0] = eventOrigin[0];
            source.origin[1] = eventOrigin[1];
            source.origin[2] = eventOrigin[2];
          } else if (!player.playing()) {
            voiceSources_[voice] = {};
          }
        }
      }
    }
    if (!played) {
      ++stats_.eventsMissingResource;
      if (fromMp3) ++stats_.mp3EventsFailed;
      observe("failed");
      return;
    }
    ++stats_.eventsPlayed;
    if (fromMp3) ++stats_.mp3EventsPlayed;
    observe("played");
  });
  lastTick_ = tick;
  return stats_;
}

} // namespace tf2::native
