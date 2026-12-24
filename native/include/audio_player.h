#pragma once

#include <cstdint>
#include <array>
#include <chrono>
#include <string>
#include <utility>
#include <vector>
#include <functional>
#include <memory>

#include <Windows.h>
#include <mmsystem.h>

#include "audio_resource.h"
#include "audio_timeline.h"

namespace tf2::native {

// Offline PCM mixer. It never opens an audio device. Pan is -1 (left) to +1
// (right); volume is clamped and samples are saturated to their PCM range.
bool applyPcmPan(std::vector<std::uint8_t>& pcm, std::uint16_t& channels,
  std::uint16_t bitsPerSample, float volume, float pan);

// Pre-converts playable 8/16-bit mono/stereo PCM into immutable interleaved
// stereo float32 samples at wav.sampleRate so real-time voice triggers avoid
// per-play heap allocations and sample conversion on the render thread.
std::shared_ptr<const std::vector<float>> buildStereoFloatSamples(const WavPcmData& wav);

// Process-wide counters for real audio-device opens. Every waveOutOpen attempt
// increments the first; every successful open increments the second. A run
// that injects a playback sink must leave both at zero -- that is what turns
// "no device was opened" from a promise in a comment into a reading a gate can
// pin, and what makes a scheduler that ignores its sink fail the gate instead
// of beeping in someone's ear at 3 a.m.
std::uint32_t audioDeviceOpenAttempts();
std::uint32_t audioDeviceOpenedCount();

// Cleanup readings. A device that would not close used to be invisible: the
// only evidence was a lastError() no caller read, and the run looked the same
// as one that had cleaned up. These count the outcomes a reader has to be
// able to tell apart -- closed, refused, handle already dead -- and the
// buffers that are deliberately still owned because the driver would not let
// go of them. Retained is *current*, not cumulative: a non-zero value at exit
// is the bounded leak stop() chose over freeing memory a device may still
// write through, and audioRetainedAtExitCount says how many owners hit it.
std::uint32_t audioDeviceClosedCount();
std::uint32_t audioCleanupFailureCount();
std::uint32_t audioDeadHandleCount();
std::size_t audioRetainedStateCount();
std::uint64_t audioRetainedByteCount();
std::uint32_t audioRetainedAtExitCount();

// 2026-11-22: --audio-device-recover. Every sound opens its own waveOut handle
// on the device chosen at startup, so a device that disappears (unplugged,
// disabled) turned into silence for the rest of the run: each open failed with
// BADDEVICEID / NODRIVER and nothing tried anything else. With recovery on, an
// open that fails for one of those two reasons is retried once on WAVE_MAPPER
// (the system default output). The chosen device is still tried first on every
// sound, so it is used again as soon as it comes back under the same index.
// Off by default: no retry, and both counters below stay 0.
void setAudioDeviceRecover(bool enabled);
bool audioDeviceRecoverEnabled();
std::uint32_t audioDeviceFallbackAttempts();  // retries on WAVE_MAPPER
std::uint32_t audioDeviceFallbackOpened();    // ... of which opened

// Test seam for the WinMM entry points this player calls. The product installs
// nothing: the default table names the real functions, so the shipped path is
// one indirect call per WinMM call and nothing else. installWinMmBackend()
// exists because the failures this cleanup path has to survive -- reset,
// unprepare and close refusing to complete -- cannot be asked of a real device
// on demand, and a cleanup path that has never seen them is a cleanup path
// nobody has tested.
//
// A table of function pointers rather than an interface: these are free
// functions, AudioPlayer is neither copied nor subclassed, and a table cannot
// be left with a missing override the way a subclass can. Deliberately not a
// compile-time switch -- a #ifdef seam would mean the build the probe tests is
// not the build that ships.
struct WinMmBackend {
  decltype(&waveOutOpen) open = &waveOutOpen;
  decltype(&waveOutPrepareHeader) prepare = &waveOutPrepareHeader;
  decltype(&waveOutWrite) write = &waveOutWrite;
  decltype(&waveOutReset) reset = &waveOutReset;
  decltype(&waveOutUnprepareHeader) unprepare = &waveOutUnprepareHeader;
  decltype(&waveOutClose) close = &waveOutClose;
  decltype(&waveOutGetErrorTextA) errorText = &waveOutGetErrorTextA;
  decltype(&waveOutSetVolume) setVolume = nullptr;
  decltype(&waveOutSetPlaybackRate) setPlaybackRate = nullptr;
};

// The table that names the real WinMM entry points.
const WinMmBackend& productionWinMmBackend();
// The table the player calls: production unless a test installed another one.
const WinMmBackend& winMmBackend();
// Installs a table for the rest of the process; nullptr restores production.
// Not thread-safe by design: the product installs nothing, a probe installs
// before it constructs a player, and handing a process-wide mutable hook the
// appearance of thread safety would only invite a caller that relies on it.
void installWinMmBackend(const WinMmBackend* backend);

// Small single-buffer output used by the native player.  It deliberately
// accepts only PCM WAV data so the caller can schedule decoded events without
// handing compressed or untrusted bytes to the device API.
class AudioPlayer final {
public:
  AudioPlayer() = default;
  ~AudioPlayer();
  AudioPlayer(const AudioPlayer&) = delete;
  AudioPlayer& operator=(const AudioPlayer&) = delete;

  bool play(const WavPcmData& wav, float volume = 1.0f, float pan = 0.0f,
    std::uint8_t pitch = 100);
  void updateGain(float gain, float pan);
  void updatePitch(std::uint8_t pitch);
  void setDeviceId(UINT deviceId) { deviceId_ = deviceId; }
  void stop();
  static void stopAllRealTimeVoices();
  static void setRealTimePlaybackSpeed(double speed);
  bool playing() const;
  bool finished() const;
  const std::string& lastError() const { return lastError_; }
  // True while the device has not let go of this voice's buffer. play() refuses
  // instead of retrying, activeVoiceCount() does not count the voice, and stop()
  // is the only retry point -- so one refused close cannot become one failing
  // API sequence per scheduled sound.
  bool stuck() const { return stuck_; }
  // The last cleanup step that failed. Kept apart from lastError() because when
  // playback failed and cleanup failed too, lastError() names why playback
  // stopped while this names why the device is still open; one string could not
  // carry both without losing the root cause.
  const std::string& lastCleanupError() const { return lastCleanupError_; }

private:
  struct PlaybackState {
    struct Buffer {
      WAVEHDR header{};
      bool prepared = false;
    };

    HWAVEOUT output = nullptr;
    Buffer buffers[2];
    std::size_t bufferCount = 1;
    std::vector<std::uint8_t> pcm;
    bool adjustableGain = false;
    std::uint8_t initialPitch = 100;
  };

  // Frees the state and puts the voice back in service. Only reachable once the
  // driver has confirmed it no longer owns the buffer (close succeeded or the
  // handle is already invalid).
  void releaseState();
  // Records a refused cleanup step in both strings and in the process counters,
  // and leaves the state owned: the caller decides whether that ends the voice.
  void noteCleanupFailure(MMRESULT result, const char* operation);

  UINT deviceId_ = WAVE_MAPPER;
  PlaybackState* playback_ = nullptr;
  std::uint64_t mixerVoiceId_ = 0;
  // Buffer is retained because the driver refused to release it. Bounded: one
  // per voice, at most kVoiceCount per scheduler.
  bool stuck_ = false;
  std::string lastError_;
  std::string lastCleanupError_;
};

struct AudioScheduleStats {
  std::size_t eventsSeen = 0;
  std::size_t eventsStopCommands = 0;
  std::size_t eventsPlayed = 0;
  std::size_t eventsSkippedVoice = 0;
  std::size_t eventsMissingResource = 0;
  // Events the device-free sink answered with an explicit `skipped` result
  // (--audio-disabled). Counted apart from eventsMissingResource on purpose:
  // the resource resolved and the event was deliberately not played, which is
  // a different state from "nothing was found".
  std::size_t eventsSkippedDisabled = 0;
  // The five MP3 counters. They exist because the totals above cannot answer
  // "did the MP3 chain reach the output path?": an MP3 event and a WAV event
  // are one eventsSeen each, so a build that stops decoding MP3 entirely moves
  // no total at all -- it moves these counters to zero and the totals stay put.
  // The codec is read from the decoded buffer (WavPcmData::codec), i.e. from
  // what the resolver actually produced, not from the event name.
  // mp3EventsSeen == mp3EventsPlayed + mp3EventsSkipped + mp3EventsFailed
  //   + mp3EventsInaudible
  // and the pair that must differ between a --audio-disabled run and a device
  // run is (skipped, played): the same events decode in both, and only one run
  // may claim to have played them.
  std::size_t mp3EventsSeen = 0;
  std::size_t mp3EventsPlayed = 0;
  std::size_t mp3EventsSkipped = 0;
  std::size_t mp3EventsFailed = 0;
  std::size_t mp3EventsInaudible = 0;
  // Events whose spatial mix was silent at the listener: the resource resolved
  // and decoded, and the product must still not play it. Counted separately
  // because "no bytes" and "out of earshot" are different facts that used to
  // share eventsMissingResource -- measured on the pinned cp_well recording,
  // the first of its two scheduled MP3 water splashes lands here (tick 4650,
  // out of range of the observer) while the second (tick 7675) reaches the
  // output path. eventsInaudible is *inside* eventsMissingResource, so the
  // accounting identity every existing gate pins is unchanged.
  std::size_t eventsInaudible = 0;
  // advance() calls refused because the tick had already been consumed. The
  // player calls advance() once per rendered frame while the timeline moves at
  // the demo tick rate, so this is expected to be large; what it proves is that
  // the guard fires, which is what keeps a repeated tick from replaying its
  // events. Zero means every call was a fresh tick, i.e. the guard was never
  // exercised and "the same tick does not replay" was not tested.
  std::size_t duplicateTicks = 0;
  // reset() calls that moved the cursor backwards: the reverse key, a seek, or a
  // tick regression re-seeding the scheduler so the range it already consumed
  // can be replayed. Without this a reverse run looks identical to a stalled one.
  std::size_t reverseRecoveries = 0;
};

// Tick boundary adapter. Resource resolution stays injectable so the demo
// parser never needs to know about VPK ownership or an audio device.
class AudioEventScheduler final {
public:
  using Resolver = std::function<bool(const std::string&, WavPcmData&)>;
  // Zero-copy resolver returning an immutable cached buffer (with optional
  // pre-converted stereoFloatCache) to avoid deep PCM copies per sound event.
  using SharedResolver = std::function<bool(const std::string&, std::shared_ptr<const WavPcmData>&)>;
  using PlaybackSink = std::function<bool(const WavPcmData&, float, float)>;
  using EntityOriginResolver = std::function<bool(std::int32_t, float[3])>;
  // A sink result that can say "deliberately not played" as itself. The bool
  // sink above cannot: `false` there means "failed", and a test mode whose
  // refusals were counted as failures would make the quiet-mode readings
  // unreadable. The two sinks are mutually exclusive; setting one clears the
  // other so "which sink ran" is never ambiguous.
  enum class PlaybackOutcome { played, skipped, failed };
  using OutcomeSink = std::function<PlaybackOutcome(const WavPcmData&, float, float)>;
  // Called once for every event that resolved to PCM, with the event, the PCM
  // and the named outcome: "played", "skipped", "failed" or "inaudible". The
  // aggregate counters say how many; an observer is what lets the product print
  // a per-event record (tick, sound index, name, decoded shape, duration,
  // outcome) instead of a number a reader has to take on faith. The caller
  // decides what to keep -- main.cpp keeps MP3 lines only.
  //
  // A string rather than the PlaybackOutcome enum because "inaudible" is not a
  // sink answer: it is the scheduler refusing to hand a silent spatial mix to
  // the device, which the enum (a sink's report) cannot express without giving
  // the enum a value no sink may return.
  using ContentObserver = std::function<void(const SoundPlaybackEvent&, const WavPcmData&, const char*)>;

  void setResolver(Resolver resolver) { resolver_ = std::move(resolver); }
  void setSharedResolver(SharedResolver resolver) { sharedResolver_ = std::move(resolver); }
  void setPlaybackSink(PlaybackSink sink) { playbackSink_ = std::move(sink); outcomeSink_ = nullptr; }
  void setOutcomeSink(OutcomeSink sink) { outcomeSink_ = std::move(sink); playbackSink_ = nullptr; }
  void setEntityOriginResolver(EntityOriginResolver resolver) { entityOriginResolver_ = std::move(resolver); }
  void setContentObserver(ContentObserver observer) { contentObserver_ = std::move(observer); }
  void setDeviceId(UINT deviceId) { for (auto& player : players_) player.setDeviceId(deviceId); }
  void reset(std::int32_t tick = 0);
  AudioScheduleStats advance(const SoundEventTimeline& timeline, std::int32_t tick);
  void stop();
  const AudioScheduleStats& stats() const { return stats_; }
  std::int32_t lastTick() const { return lastTick_; }
  bool initialized() const { return initialized_; }
  bool stopped() const { return stopped_; }
  std::size_t activeVoiceCount() const;
  // Voices holding a device the driver would not release. Excluded from
  // activeVoiceCount() -- that is the P0's root cause -- but not hidden: a run
  // that ends with a non-zero value here kept device state alive.
  std::size_t stuckVoiceCount() const;
  void setListenerPosition(float x, float y, float z);
  void setListenerPose(float x, float y, float z, float yawDegrees);
  SpatialMix lastSpatialMix() const { return lastSpatialMix_; }
  // AUD-03: master gain applied to every event on top of the event's own volume
  // and the spatial mix. Muting also stops buffers already submitted.
  void setMasterVolume(float volume);
  float masterVolume() const { return masterVolume_; }
  // N21(a2): which distance model advance() applies. false is the shipped
  // per-sound curve -- the reference inverse-distance ratio taken against
  // 36 u * 10^((level-60)/20), i.e. the radius widens for louder sounds and
  // never reaches zero; true is the fixed 36 u curve the N21(a) audit measured,
  // kept so the A/B counts recorded at docs/REF-ADOPTION-2026-11-20.md:70 stay
  // reproducible. Read the flag as "pin the reference radius", not "pick the
  // non-linear model": both paths are inverse-distance now, and they differ
  // only by whether the event's own level widens the radius. The CLI spelling
  // (--audio-spatial linear|reference, main.cpp) predates the level-aware
  // default and is a naming debt recorded in the task-26 report.
  void setSpatialReference(bool reference) { spatialReference_ = reference; }
  bool spatialReference() const { return spatialReference_; }

private:
  static constexpr std::size_t kVoiceCount = 32;
  struct VoiceSource {
    std::int32_t entityIndex = 0;
    std::uint32_t soundIndex = 0;
    std::uint8_t channel = 0;
    float volume = 1.0f;
    // Kept per voice so the per-frame recompute in advance() uses the level the
    // event was scheduled with, not the level of whatever event runs next.
    std::uint16_t soundLevel = 0;
    bool nonSpatial = false;
    float spatialGain = 1.0f;
    float pan = 0.0f;
    float origin[3]{};
  };
  // soundLevel is the event's svc_Sounds level (0 = not stored); it only
  // matters on the shipped path, the reference switch pins its own radius.
  SpatialMix mixFor(const float origin[3], std::uint16_t soundLevel, bool nonSpatial = false) const;
  std::array<AudioPlayer, kVoiceCount> players_{};
  std::array<VoiceSource, kVoiceCount> voiceSources_{};
  std::size_t nextVoice_ = 0;
  std::chrono::steady_clock::time_point nextVoiceRecovery_{};
  Resolver resolver_;
  SharedResolver sharedResolver_;
  PlaybackSink playbackSink_;
  OutcomeSink outcomeSink_;
  EntityOriginResolver entityOriginResolver_;
  ContentObserver contentObserver_;
  std::int32_t lastTick_ = -1;
  bool initialized_ = false;
  bool stopped_ = true;
  float listener_[3] = {0.0f, 0.0f, 0.25f};
  bool listenerValid_ = false;
  bool listenerYawKnown_ = false;
  float listenerYawDegrees_ = 0.0f;
  bool spatialReference_ = false;
  SpatialMix lastSpatialMix_{};
  // 1.0 until the product says otherwise, so a run that never touches it keeps
  // the pre-AUD-03 numbers exactly.
  float masterVolume_ = 1.0f;
  AudioScheduleStats stats_{};
};

// Number of waveOutOpen calls this process has made, across every AudioPlayer.
// The quiet-capture contract ("no audio device is opened") is asserted against
// this count rather than against the flag that requested the mode: a run that
// ignores --audio-disabled still calls waveOutOpen, and only a real call
// counter can tell the two apart. Counted at the call site, so an open that
// fails still counts -- the contract is that the device was not even asked for.
std::size_t waveOutOpenCalls();

} // namespace tf2::native
