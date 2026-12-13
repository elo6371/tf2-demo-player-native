// sound_timeline_census_probe.cpp -- what the demo's decoded sound events look
// like once they are placed on a playback-relative timeline.
//
// WHY THIS EXISTS
//   The product wires `demoNetworkSummary.decodedSoundEvents` onto
//   `SoundEventTimeline` by subtracting the first packet's tick. A gate that
//   only read `events_seen` from the running player could not tell three very
//   different states apart:
//     * the events really do cluster at relative tick 0 (signon state), so a
//       pile-up at tick 0 is the data, not a defect;
//     * the events are spread over the recording but the subtraction is wrong,
//       so everything lands on 0 -- a batch flush;
//     * the origin was never found, so the subtraction silently does nothing
//       and every event is scheduled at its absolute tick -- a silent no-op
//       whose only symptom is that nothing ever plays.
//   This probe prints the distribution that separates them: where the events
//   actually sit relative to the first packet, how many precede it, and how
//   many would be clamped to zero by the current `max(0, tick - origin)`.
//
// WHAT IT DOES NOT DO
//   It never opens an audio device, never resolves a VPK, and never plays
//   anything. It reads a demo and reports counts.
//
// Usage:
//   sound_timeline_census_probe --self-test
//   sound_timeline_census_probe --demo <path.dem>
// Exit: 0 = the requested reading was produced.

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "audio_player.h"
#include "audio_timeline.h"
#include "demo_header.h"

namespace {

constexpr const char* kStatusOk = "ok";
constexpr const char* kStatusFailed = "failed";

// The origin the product used before this fix: the tick of the first command 1
// or 2 entry. Kept here so the census can print both origins side by side -- the
// whole point of the reading is that the two differ by a whole recording.
std::int32_t legacyOriginOf(const tf2::native::DemoIndex& index, bool& found) {
  for (const auto& entry : index.entries) {
    if (entry.command == 1 || entry.command == 2) { found = true; return entry.tick; }
  }
  found = false;
  return 0;
}

int selfTest() {
  int ok = 0, total = 0;
  const auto check = [&](bool value, const char* what) {
    ++total;
    if (value) { ++ok; std::cout << "PASS " << what << "\n"; }
    else { std::cout << "FAIL " << what << "\n"; }
  };
  // The final event inherits the explicit zero of the preceding event.
  std::vector<std::uint8_t> wire;
  std::size_t bits = 0;
  const auto write = [&](std::uint32_t value, unsigned width) {
    for (unsigned bit = 0; bit < width; ++bit, ++bits) {
      if (bits % 8 == 0) wire.push_back(0);
      wire.back() |= static_cast<std::uint8_t>(((value >> bit) & 1u) << (bits % 8));
    }
  };
  for (int event = 0; event < 3; ++event) {
    write(event == 0, 1);
    if (event == 0) {
      write(1, 1);
      write(3, 5);
    }
    write(1, 1);
    write(static_cast<std::uint32_t>(10 + event), 14);
    write(0, 5);  // flags, channel, ambient, sentence, sequence reuse
    write(1, 1);  // sequence increment
    write(0, 5);  // volume, sound level, pitch, DSP, delay
    write(event == 1, 1);
    if (event == 1) write(0, 12);
    write(0, 3);  // y, z, speaker
  }
  const auto payload = std::move(wire);
  const auto payloadBits = bits;
  wire.clear();
  bits = 0;
  write(17, 6);
  write(0, 1);  // unreliable
  write(3, 8);
  write(static_cast<std::uint32_t>(payloadBits), 16);
  for (std::size_t bit = 0; bit < payloadBits; ++bit) {
    write((payload[bit / 8] >> (bit % 8)) & 1u, 1);
  }
  tf2::native::DemoNetworkSummary packet;
  packet.networkProtocol = 24;
  packet.entityStates.resize(4);
  auto& emitter = packet.entityStates[3];
  emitter.classId = 1;
  auto& origin = emitter.properties["m_vecOrigin"];
  origin.type = tf2::native::SendPropType::Vector;
  origin.x = 4096.0f;
  origin.y = -32.0f;
  origin.z = 64.0f;
  tf2::native::DemoMessageStreamResult decoded;
  const bool parsed = tf2::native::decodeDemoMessageStream(wire, bits, 42, 420, packet, decoded);
  const auto& sounds = packet.decodedSoundEvents;
  check(parsed && decoded.packetValid && sounds.size() == 3, "sound origin fixture decodes");
  check(sounds.size() == 3 && sounds[0].origin[0] == 4096.0f && sounds[0].origin[1] == -32.0f
    && sounds[0].origin[2] == 64.0f, "omitted sound origin follows the live emitter");
  check(sounds.size() == 3 && sounds[1].origin[0] == 0.0f && sounds[2].origin[0] == 0.0f,
    "explicit zero and inherited sound origins stay at the wire origin");

  // The legacy clamp collapsed pre-origin events onto playback tick zero.
  const auto legacyClamp = [](std::int32_t tick, std::int32_t origin) {
    return std::max<std::int32_t>(0, tick - origin);
  };
  std::int32_t out = -1;

  // The production helper, on the boundary cases a batch flush is made of.
  check(tf2::native::soundEventRelativeTick(29368, 0, out) && out == 29368,
        "an event at the origin keeps tick 0 when the origin is 0");
  check(tf2::native::soundEventRelativeTick(29368, 29368, out) && out == 0,
        "an event at the origin lands on relative tick 0");
  check(!tf2::native::soundEventRelativeTick(29367, 29368, out),
        "an event one tick BEFORE the origin is refused, not clamped");
  check(!tf2::native::soundEventRelativeTick(0, 29368, out),
        "an event a whole recording before the origin is refused, not clamped");
  check(tf2::native::soundEventRelativeTick(39122, 29368, out) && out == 9754,
        "the last tick maps to the recording length");
  // The legacy clamp maps both refused cases onto 0, which is the collapse the
  // fix removes. Pinned as a control so the difference is a reading, not a claim.
  check(legacyClamp(29367, 29368) == 0 && legacyClamp(0, 29368) == 0,
        "control: the legacy clamp maps every pre-origin event onto tick 0");

  // The overflow road to the same collapse. `100 - INT_MIN` wraps in int32; the
  // legacy clamp then reads 0 and the whole recording lands on the first tick.
  // The helper computes wide and refuses instead.
  const std::int32_t intMin = std::numeric_limits<std::int32_t>::min();
  // Unsigned arithmetic on purpose: `100 - INT_MIN` is signed overflow (UB, and
  // C4307 at /W4). The bit pattern is exactly what this control is about, and the
  // unsigned form produces it without invoking undefined behaviour.
  const std::int32_t wrapped = static_cast<std::int32_t>(
      static_cast<std::uint32_t>(100) - static_cast<std::uint32_t>(intMin));
  check(wrapped < 0 && legacyClamp(100, intMin) == 0,
        "control: an INT_MIN origin wraps a positive tick negative, so the clamp reads 0");
  check(!tf2::native::soundEventRelativeTick(100, intMin, out),
        "an INT_MIN origin is refused rather than wrapped onto tick 0");

  tf2::native::SoundEventTimeline spatialTimeline;
  tf2::native::ScheduledSound source;
  source.soundIndex = 1;
  source.name = "weapons/test.wav";
  source.origin[1] = 64.0f;
  check(tf2::native::scheduleSoundEvent(spatialTimeline, source, 66.0),
        "a spatial sound can be scheduled");
  tf2::native::AudioEventScheduler scheduler;
  scheduler.setResolver([](const std::string&, tf2::native::WavPcmData&) { return false; });
  scheduler.setListenerPose(0.0f, 0.0f, 0.0f, 0.0f);
  scheduler.reset(0);
  scheduler.advance(spatialTimeline, 0);
  const auto facingForward = scheduler.lastSpatialMix();
  tf2::native::AudioEventScheduler turnedScheduler;
  turnedScheduler.setResolver([](const std::string&, tf2::native::WavPcmData&) { return false; });
  turnedScheduler.setListenerPose(0.0f, 0.0f, 0.0f, 180.0f);
  turnedScheduler.reset(0);
  turnedScheduler.advance(spatialTimeline, 0);
  const auto facingBack = turnedScheduler.lastSpatialMix();
  check(facingForward.pan < -0.99f && facingBack.pan > 0.99f
          && facingForward.gain == facingBack.gain,
        "turning the listener reverses stereo pan and keeps distance gain");

  tf2::native::SoundEventTimeline stopTimeline;
  source.tick = 1;
  source.entityIndex = 12;
  source.channel = 1;
  check(tf2::native::scheduleSoundEvent(stopTimeline, source, 66.0),
        "a weapon sound can be scheduled on an entity channel");
  source.tick = 2;
  source.stop = true;
  check(tf2::native::scheduleSoundEvent(stopTimeline, source, 66.0),
        "the stop command is retained at its tick");
  source.tick = 3;
  source.stop = false;
  check(tf2::native::scheduleSoundEvent(stopTimeline, source, 66.0),
        "the weapon sound can be scheduled again after a stop");
  std::size_t resourceRequests = 0;
  tf2::native::AudioEventScheduler stopScheduler;
  stopScheduler.setResolver([&](const std::string&, tf2::native::WavPcmData&) {
    ++resourceRequests;
    return false;
  });
  stopScheduler.reset(0);
  const auto stopStats = stopScheduler.advance(stopTimeline, 3);
  check(stopStats.eventsSeen == 3 && stopStats.eventsStopCommands == 1 && resourceRequests == 2,
        "a stop command never resolves or restarts its sample");
  auto updateWithoutVoice = source;
  updateWithoutVoice.tick = 4;
  updateWithoutVoice.changeVolume = true;
  check(tf2::native::scheduleSoundEvent(stopTimeline, updateWithoutVoice, 66.0),
        "a sound update can be scheduled after its voice has ended");
  stopScheduler.advance(stopTimeline, 4);
  check(resourceRequests == 3,
        "a volume update with no active matching voice still resolves the sample");
  updateWithoutVoice.tick = 5;
  updateWithoutVoice.changeVolume = false;
  updateWithoutVoice.changePitch = true;
  check(tf2::native::scheduleSoundEvent(stopTimeline, updateWithoutVoice, 66.0),
        "a pitch update can be scheduled without an active voice");
  stopScheduler.advance(stopTimeline, 5);
  check(resourceRequests == 4,
        "a pitch update with no active matching voice still resolves the sample");

  check(tf2::native::productionWinMmBackend().setVolume == nullptr,
        "the system output never sets shared device volume for an individual voice");
  static std::vector<DWORD> outputSampleRates;
  outputSampleRates.clear();
  const auto* previousBackend = &tf2::native::winMmBackend();
  tf2::native::WinMmBackend backend;
  backend.open = [](LPHWAVEOUT, UINT, LPCWAVEFORMATEX format,
      DWORD_PTR, DWORD_PTR, DWORD) -> MMRESULT {
    outputSampleRates.push_back(format->nSamplesPerSec);
    return MMSYSERR_NOTSUPPORTED;
  };
  tf2::native::installWinMmBackend(&backend);
  tf2::native::AudioEventScheduler pitchScheduler;
  pitchScheduler.setResolver([](const std::string&, tf2::native::WavPcmData& wav) {
    wav.valid = true;
    wav.encoding = tf2::native::WavEncoding::Pcm;
    wav.channels = 1;
    wav.sampleRate = 22050;
    wav.bitsPerSample = 16;
    wav.blockAlign = 2;
    wav.byteRate = 44100;
    wav.pcm.assign(128, 0);
    return true;
  });
  tf2::native::DecodedSoundEvent pitchedSound;
  pitchedSound.tick = 1;
  pitchedSound.soundIndex = 1;
  pitchedSound.resourceName = "weapons/test.wav";
  auto normalSound = pitchedSound;
  normalSound.tick = 2;
  auto zeroPitchSound = pitchedSound;
  zeroPitchSound.tick = 3;
  zeroPitchSound.pitch = 0;
  pitchedSound.pitch = 150;
  tf2::native::SoundEventTimeline pitchTimeline;
  const auto pitchBuild = tf2::native::buildSoundTimeline(
    {pitchedSound, normalSound, zeroPitchSound}, true, 0, 66.0, pitchTimeline);
  pitchScheduler.reset(0);
  pitchScheduler.advance(pitchTimeline, 3);
  tf2::native::installWinMmBackend(
    previousBackend == &tf2::native::productionWinMmBackend() ? nullptr : previousBackend);
  check(pitchBuild.read == 3 && pitchTimeline.size() == 3
          && outputSampleRates == std::vector<DWORD>{33075, 22050},
        "recorded pitch scales the WinMM rate, and zero pitch never opens output");

  static unsigned openedVoices = 0;
  static std::vector<HWAVEOUT> resetVoices;
  openedVoices = 0;
  resetVoices.clear();
  backend.open = [](LPHWAVEOUT handle, UINT, LPCWAVEFORMATEX,
      DWORD_PTR, DWORD_PTR, DWORD) -> MMRESULT {
    *handle = reinterpret_cast<HWAVEOUT>(static_cast<std::uintptr_t>(++openedVoices));
    return MMSYSERR_NOERROR;
  };
  backend.prepare = [](HWAVEOUT, LPWAVEHDR, UINT) -> MMRESULT { return MMSYSERR_NOERROR; };
  backend.write = backend.prepare;
  backend.unprepare = backend.prepare;
  backend.reset = [](HWAVEOUT handle) -> MMRESULT {
    resetVoices.push_back(handle);
    return MMSYSERR_NOERROR;
  };
  backend.close = [](HWAVEOUT) -> MMRESULT { return MMSYSERR_NOERROR; };
  {
    static std::vector<WAVEHDR*> queued;
    static std::size_t unprepared;
    queued.clear();
    unprepared = 0;
    auto loopBackend = backend;
    loopBackend.open = [](LPHWAVEOUT handle, UINT, LPCWAVEFORMATEX,
        DWORD_PTR, DWORD_PTR, DWORD) -> MMRESULT {
      *handle = reinterpret_cast<HWAVEOUT>(static_cast<std::uintptr_t>(1));
      return MMSYSERR_NOERROR;
    };
    loopBackend.reset = [](HWAVEOUT) -> MMRESULT { return MMSYSERR_NOERROR; };
    loopBackend.write = [](HWAVEOUT, LPWAVEHDR header, UINT) -> MMRESULT {
      queued.push_back(header);
      return MMSYSERR_NOERROR;
    };
    loopBackend.unprepare = [](HWAVEOUT, LPWAVEHDR, UINT) -> MMRESULT {
      ++unprepared;
      return MMSYSERR_NOERROR;
    };
    tf2::native::installWinMmBackend(&loopBackend);
    tf2::native::WavPcmData wav;
    wav.valid = true;
    wav.encoding = tf2::native::WavEncoding::Pcm;
    wav.channels = 2;
    wav.sampleRate = 22050;
    wav.bitsPerSample = 16;
    wav.blockAlign = 4;
    wav.byteRate = 88200;
    wav.pcm.assign(128, 0);
    wav.loop.hasLoop = true;
    wav.loop.loopStart = 8;
    tf2::native::AudioPlayer player;
    const bool started = player.play(wav);
    const bool hasBothBuffers = started && queued.size() == 2;
    check(hasBothBuffers && queued[0]->dwBufferLength == 32
          && queued[1]->dwBufferLength == 96
          && queued[1]->lpData == queued[0]->lpData + 32
          && (queued[0]->dwFlags & (WHDR_BEGINLOOP | WHDR_ENDLOOP)) == 0
          && (queued[1]->dwFlags & (WHDR_BEGINLOOP | WHDR_ENDLOOP))
            == (WHDR_BEGINLOOP | WHDR_ENDLOOP) && queued[1]->dwLoops > 1,
          "a WAV intro plays once and only its loop region repeats");
    if (hasBothBuffers) queued[0]->dwFlags |= WHDR_DONE;
    check(hasBothBuffers && !player.finished(), "a finished intro does not end a looping voice");
    player.stop();
    check(!player.playing() && unprepared == 2, "stopping a loop releases both wave buffers");
    queued.clear();
    wav.loop.loopStart = 0;
    const bool wholeLoopStarted = player.play(wav);
    check(wholeLoopStarted && queued.size() == 1 && queued[0]->dwBufferLength == 128
          && (queued[0]->dwFlags & (WHDR_BEGINLOOP | WHDR_ENDLOOP))
            == (WHDR_BEGINLOOP | WHDR_ENDLOOP) && queued[0]->dwLoops > 1,
          "a loop at frame zero needs no intro buffer");
    player.stop();
    queued.clear();
    static std::vector<DWORD> stereoGains;
    stereoGains.clear();
    loopBackend.setVolume = [](HWAVEOUT, DWORD gain) -> MMRESULT {
      stereoGains.push_back(gain);
      return MMSYSERR_NOERROR;
    };
    tf2::native::AudioEventScheduler turningVoice;
    turningVoice.setResolver([&](const std::string&, tf2::native::WavPcmData& result) {
      result = wav;
      return true;
    });
    tf2::native::ScheduledSound rotatingSound;
    rotatingSound.tick = 1;
    rotatingSound.entityIndex = 12;
    rotatingSound.soundIndex = 1;
    rotatingSound.channel = 1;
    rotatingSound.name = "weapons/test.wav";
    rotatingSound.origin[1] = 64.0f;
    tf2::native::SoundEventTimeline rotatingTimeline;
    tf2::native::scheduleSoundEvent(rotatingTimeline, rotatingSound, 66.0);
    turningVoice.setListenerPose(0.0f, 0.0f, 0.0f, 0.0f);
    turningVoice.reset(0);
    turningVoice.advance(rotatingTimeline, 1);
    turningVoice.setListenerPose(0.0f, 0.0f, 0.0f, 180.0f);
    turningVoice.advance(rotatingTimeline, 1);
    check(stereoGains.size() == 2 && LOWORD(stereoGains[0]) > 0
          && HIWORD(stereoGains[0]) == 0 && LOWORD(stereoGains[1]) == 0
          && HIWORD(stereoGains[1]) > 0 && queued.size() == 1,
          "turning repositions an ongoing loop without submitting another buffer");
    turningVoice.setMasterVolume(0.5f);
    check(stereoGains.size() == 3 && LOWORD(stereoGains[2]) == 0
          && HIWORD(stereoGains[2]) > 0 && HIWORD(stereoGains[2]) < HIWORD(stereoGains[1]),
          "changing master gain preserves the active voice's pan");
    turningVoice.stop();
    queued.clear();
    tf2::native::installWinMmBackend(
      previousBackend == &tf2::native::productionWinMmBackend() ? nullptr : previousBackend);
  }
  static std::vector<DWORD> voiceGains;
  static std::vector<DWORD> voiceRates;
  backend.setVolume = [](HWAVEOUT, DWORD gain) -> MMRESULT {
    voiceGains.push_back(gain);
    return MMSYSERR_NOERROR;
  };
  backend.setPlaybackRate = [](HWAVEOUT, DWORD rate) -> MMRESULT {
    voiceRates.push_back(rate);
    return MMSYSERR_NOERROR;
  };
  tf2::native::installWinMmBackend(&backend);
  {
    tf2::native::AudioEventScheduler voices;
    voices.setResolver([](const std::string& name, tf2::native::WavPcmData& wav) {
      if (name == "weapons/missing.wav") return false;
      wav.valid = true;
      wav.encoding = tf2::native::WavEncoding::Pcm;
      wav.channels = 1;
      wav.sampleRate = 22050;
      wav.bitsPerSample = 16;
      wav.blockAlign = 2;
      wav.byteRate = 44100;
      wav.pcm.assign(128, 0);
      return true;
    });
    tf2::native::SoundEventTimeline voiceTimeline;
    source.tick = 1;
    source.name = "weapons/first.wav";
    source.soundIndex = 1;
    tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    source.tick = 2;
    source.name = "weapons/missing.wav";
    for (int i = 0; i < 7; ++i) tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    source.tick = 3;
    source.name = "weapons/second.wav";
    source.soundIndex = 2;
    tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    source.tick = 4;
    source.soundIndex = 1;
    source.name = "weapons/first.wav";
    source.stop = true;
    tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    voices.reset(0);
    voices.advance(voiceTimeline, 3);
    check(openedVoices == 2 && resetVoices.empty() && voices.activeVoiceCount() == 2,
          "unresolved events do not cause an active voice to be cut off");
    voices.advance(voiceTimeline, 4);
    check(resetVoices == std::vector<HWAVEOUT>{reinterpret_cast<HWAVEOUT>(1)}
            && voices.activeVoiceCount() == 1,
          "a stop resets only the matching active voice");
    voices.setMasterVolume(0.0f);
    check(resetVoices == std::vector<HWAVEOUT>{reinterpret_cast<HWAVEOUT>(1),
              reinterpret_cast<HWAVEOUT>(2)} && voices.activeVoiceCount() == 0,
          "muting immediately stops voices already playing");
    voices.advance(voiceTimeline, 5);
    check(voices.lastTick() == 5, "muting keeps the audio cursor advancing");
    source.stop = false;
    source.tick = 6;
    tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    voices.advance(voiceTimeline, 6);
    check(openedVoices == 2 && voices.activeVoiceCount() == 0,
          "events arriving during mute do not open a WinMM voice");
    voices.setMasterVolume(1.0f);
    source.tick = 7;
    tf2::native::scheduleSoundEvent(voiceTimeline, source, 66.0);
    voices.advance(voiceTimeline, 7);
    check(openedVoices == 3 && voices.activeVoiceCount() == 1 && voices.lastTick() == 7,
          "unmute plays the next event without replaying sounds skipped during mute");
    tf2::native::DecodedSoundEvent update;
    update.tick = 8;
    update.soundIndex = static_cast<std::uint16_t>(source.soundIndex);
    update.resourceName = source.name;
    update.entityIndex = source.entityIndex;
    update.channel = source.channel;
    update.flags = 3;  // Source SND_CHANGE_VOL | SND_CHANGE_PITCH.
    update.volume = 0.25f;
    update.pitch = 150;
    tf2::native::SoundEventTimeline updateTimeline;
    tf2::native::buildSoundTimeline({update}, true, 0, 66.0, updateTimeline);
    voiceGains.clear();
    voiceRates.clear();
    voices.advance(updateTimeline, 8);
    check(openedVoices == 3 && voices.activeVoiceCount() == 1,
          "a volume and pitch change does not start a new voice");
    voices.setMasterVolume(0.5f);
    check(voiceGains == std::vector<DWORD>{0x40004000u, 0x20002000u},
          "recorded volume and master volume update the existing voice");
    check(voiceRates == std::vector<DWORD>{0x00018000u},
          "the existing voice receives the recorded playback rate");
  }
  tf2::native::installWinMmBackend(
    previousBackend == &tf2::native::productionWinMmBackend() ? nullptr : previousBackend);

  std::cout << "{\"status\":\"" << (ok == total ? kStatusOk : kStatusFailed) << "\""
            << ",\"mode\":\"self-test\""
            << ",\"assertions_ok\":" << ok << ",\"assertions_total\":" << total << "}\n";
  return ok == total ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
  std::string demoPath;
  bool wantSelfTest = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--self-test") { wantSelfTest = true; }
    else if (arg == "--demo" && i + 1 < argc) { demoPath = argv[++i]; }
    else {
      std::cout << "{\"status\":\"failed\",\"reason\":\"unknown argument: " << arg << "\"}\n";
      return 2;
    }
  }

  if (demoPath.empty()) {
    if (wantSelfTest) return selfTest();
    std::cout << "{\"status\":\"failed\",\"reason\":\"usage: --self-test | --demo <path.dem>\"}\n";
    return 2;
  }

  tf2::native::DemoHeader header;
  if (!tf2::native::parseDemoHeaderFile(demoPath, header)) {
    std::cout << "{\"status\":\"failed\",\"reason\":\"demo header parse failed\"}\n";
    return 1;
  }
  tf2::native::DemoIndex index;
  tf2::native::indexDemoFile(demoPath, header, index);
  tf2::native::DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  if (!tf2::native::scanKnownDemoMessages(demoPath, index, summary)) {
    std::cout << "{\"status\":\"failed\",\"reason\":\"demo scan failed\"}\n";
    return 1;
  }

  bool originFound = false;
  const std::int32_t origin = legacyOriginOf(index, originFound);
  // The production origin, from the shared definition in demo_header.cpp.
  bool packetOriginFound = false;
  const std::int32_t packetOrigin = tf2::native::firstRecordedPacketTick(index, packetOriginFound);

  // The entry index, because "the events precede the origin" is only meaningful
  // next to the ticks the entries themselves carry. Without this a reader cannot
  // tell a mis-tagged event from a mis-read entry tick.
  std::size_t pktEntries = 0;
  std::int32_t pktMin = 0, pktMax = 0, pktFirst = 0;
  bool pktFirstSet = false;
  std::vector<std::int32_t> pktTicks;
  std::size_t pktBelowOrigin = 0;
  std::size_t commandCounts[9] = {};
  std::string firstEntries;
  std::size_t entrySeen = 0;
  for (const auto& entry : index.entries) {
    if (entry.command < 9) ++commandCounts[entry.command];
    if (entrySeen < 12) {
      if (entrySeen) firstEntries += ',';
      firstEntries += std::to_string(entry.command) + ":" + std::to_string(entry.tick);
      ++entrySeen;
    }
    if (entry.command != 1 && entry.command != 2) continue;
    if (!pktFirstSet) { pktFirst = entry.tick; pktFirstSet = true; pktMin = pktMax = entry.tick; }
    if (pktTicks.size() < 16) pktTicks.push_back(entry.tick);
    if (entry.tick < 29368) ++pktBelowOrigin;
    pktMin = std::min(pktMin, entry.tick);
    pktMax = std::max(pktMax, entry.tick);
    ++pktEntries;
  }
  std::string pktTickList;
  for (std::size_t i = 0; i < pktTicks.size(); ++i) {
    if (i) pktTickList += ',';
    pktTickList += std::to_string(pktTicks[i]);
  }

  const auto& events = summary.decodedSoundEvents;
  std::map<std::int32_t, std::size_t> byTick;
  std::size_t beforeOrigin = 0, atOrigin = 0, resolved = 0, unresolved = 0;
  std::size_t nonDefaultVolume = 0, nonZeroOrigin = 0, validEvents = 0;
  std::int32_t minTick = 0, maxTick = 0;
  for (std::size_t i = 0; i < events.size(); ++i) {
    const auto& event = events[i];
    if (event.valid) ++validEvents;
    if (!event.resourceName.empty()) ++resolved; else ++unresolved;
    if (event.volume != 1.0f) ++nonDefaultVolume;
    if (event.origin[0] != 0.0f || event.origin[1] != 0.0f || event.origin[2] != 0.0f) ++nonZeroOrigin;
    if (i == 0) { minTick = maxTick = event.tick; }
    minTick = std::min(minTick, event.tick);
    maxTick = std::max(maxTick, event.tick);
    ++byTick[event.tick];
    if (event.tick < origin) ++beforeOrigin;
    else if (event.tick == origin) ++atOrigin;
  }

  // The first ten playback-relative ticks: the shape a batch flush shows up in.
  std::size_t firstTicks[10] = {};
  std::size_t clampedTotal = 0;
  for (const auto& [tick, count] : byTick) {
    const std::int32_t relative = std::max<std::int32_t>(0, tick - origin);
    if (relative < 10) firstTicks[relative] += count;
    if (relative == 0) clampedTotal += count;
  }

  // The same census against the packet-derived origin, using the production
  // helper. If this one stops collapsing onto tick 0, the signon tick was the
  // defect; if it does not, the event ticks themselves are the problem and the
  // origin is not the fix. `unplaceablePacketOrigin` is the count the product
  // refuses rather than clamps.
  std::size_t clampedPacket = 0, unplaceablePacket = 0, firstPacketTicks[10] = {};
  for (const auto& [tick, count] : byTick) {
    std::int32_t relative = 0;
    if (!tf2::native::soundEventRelativeTick(tick, packetOrigin, relative)) {
      unplaceablePacket += count;
      continue;
    }
    if (relative < 10) firstPacketTicks[relative] += count;
    if (relative == 0) clampedPacket += count;
  }


  // Everything above describes the raw decoded events. This block runs the same
  // chain main.cpp runs -- relative tick, delay folding, name/kind handling --
  // so the per-tick counts here are the numbers the player's `events_seen` must
  // match. Without it the two readings cannot be compared, and a scheduler that
  // scanned nothing looks the same as a timeline that holds nothing.
  std::size_t delayZero = 0, delayNegative = 0, delayPositive = 0;
  float delayMin = 0.0f, delayMax = 0.0f;
  for (const auto& event : events) {
    if (event.delaySeconds == 0.0f) ++delayZero;
    else if (event.delaySeconds < 0.0f) ++delayNegative;
    else ++delayPositive;
    delayMin = std::min(delayMin, event.delaySeconds);
    delayMax = std::max(delayMax, event.delaySeconds);
  }

  double tickRate = 66.6666667;
  if (header.playbackTime > 0.0f && header.ticks > 0) {
    tickRate = std::clamp(static_cast<double>(header.ticks)
      / static_cast<double>(header.playbackTime), 30.0, 128.0);
  }

  tf2::native::SoundEventTimeline timeline;
  std::size_t timelineUnresolved = 0, timelineUnplaceable = 0, timelineRefused = 0;
  for (const auto& source : events) {
    if (source.resourceName.empty()) { ++timelineUnresolved; continue; }
    std::int32_t relative = 0;
    if (!packetOriginFound
        || !tf2::native::soundEventRelativeTick(source.tick, packetOrigin, relative)) {
      ++timelineUnplaceable;
      continue;
    }
    tf2::native::ScheduledSound sound;
    sound.tick = relative;
    sound.soundIndex = source.soundIndex;
    sound.name = source.resourceName;
    sound.volume = source.volume;
    sound.delaySeconds = source.delaySeconds;
    sound.origin[0] = source.origin[0];
    sound.origin[1] = source.origin[1];
    sound.origin[2] = source.origin[2];
    if (!tf2::native::scheduleSoundEvent(timeline, std::move(sound), tickRate)) ++timelineRefused;
  }
  timeline.sortByTick();

  std::size_t timelineFirstTicks[10] = {};
  std::int32_t timelineMinTick = 0, timelineMaxTick = 0;
  bool timelineFirst = true;
  for (const auto& event : timeline.events()) {
    if (timelineFirst) { timelineMinTick = timelineMaxTick = event.tick; timelineFirst = false; }
    timelineMinTick = std::min(timelineMinTick, event.tick);
    timelineMaxTick = std::max(timelineMaxTick, event.tick);
    if (event.tick < 10) timelineFirstTicks[event.tick] += 1;
  }
  // Cumulative counts at the ticks a short capture run reaches, so a product
  // reading of `events_seen` has something to be compared against.
  const std::int32_t cumulativeTicks[] = {0, 6, 10, 60, 120, 300, 600, 1200, 3000};
  std::size_t cumulative[sizeof(cumulativeTicks) / sizeof(cumulativeTicks[0])] = {};
  for (const auto& event : timeline.events()) {
    for (std::size_t i = 0; i < sizeof(cumulativeTicks) / sizeof(cumulativeTicks[0]); ++i) {
      if (event.tick <= cumulativeTicks[i]) ++cumulative[i];
    }
  }

  // ---- drive the production scheduler over the timeline it just built -------
  // The player reports `events_seen`; this block reports what that number has to
  // be. Two instruments agreeing is what turns "the cursor advanced and lost
  // nothing" into a reading instead of a hope. The resolver is synthetic (no VPK,
  // no device) so every scheduled event reaches the outcome sink and is counted.
  tf2::native::AudioEventScheduler scheduler;
  scheduler.setResolver([](const std::string&, tf2::native::WavPcmData& wav) {
    wav = {};
    wav.encoding = tf2::native::WavEncoding::Pcm;
    wav.channels = 1;
    wav.sampleRate = 8000;
    wav.bitsPerSample = 16;
    wav.blockAlign = 2;
    wav.byteRate = 16000;
    wav.pcm = {0, 0, 0, 0};
    wav.valid = true;
    return true;
  });
  scheduler.setOutcomeSink([](const tf2::native::WavPcmData&, float, float) {
    return tf2::native::AudioEventScheduler::PlaybackOutcome::skipped;
  });
  const std::size_t sampleCount = sizeof(cumulativeTicks) / sizeof(cumulativeTicks[0]);
  scheduler.reset(0);
  std::size_t forwardSeen[sizeof(cumulativeTicks) / sizeof(cumulativeTicks[0])] = {};
  for (std::size_t i = 0; i < sampleCount; ++i) {
    // Ticks must strictly increase: a repeated tick is refused by design, and
    // that refusal is exactly what `duplicateTicks` counts.
    scheduler.advance(timeline, cumulativeTicks[i]);
    forwardSeen[i] = scheduler.stats().eventsSeen;
  }
  // The duplicate guard, exercised on purpose: re-presenting a consumed tick must
  // not add a single event.
  const std::size_t seenBeforeDuplicate = scheduler.stats().eventsSeen;
  scheduler.advance(timeline, cumulativeTicks[sampleCount - 1]);
  const std::size_t seenAfterDuplicate = scheduler.stats().eventsSeen;
  const std::size_t duplicateTicksAfter = scheduler.stats().duplicateTicks;

  // Reverse timing: re-seed the cursor behind where it has already been and
  // re-advance. The events seen on the way back must be exactly the events in
  // the replayed range, so a reverse run replays the right window and nothing
  // outside it. The window is chosen where the timeline is dense -- a window
  // that happens to hold no events would make the equality trivially true and
  // prove nothing.
  const std::int32_t backTo = cumulativeTicks[6];
  const std::int32_t forwardTo = cumulativeTicks[8];
  scheduler.reset(backTo);
  const std::size_t reverseRecoveriesAfter = scheduler.stats().reverseRecoveries;
  scheduler.advance(timeline, forwardTo);
  const std::size_t replaySeen = scheduler.stats().eventsSeen;
  // The range the reverse pass must have replayed, from the census alone.
  const std::size_t replayExpected = cumulative[8] - cumulative[6];

  std::cout << "{\"status\":\"" << kStatusOk << "\""
            << ",\"mode\":\"demo\""
            << ",\"demo\":\"" << std::filesystem::path(demoPath).filename().string() << "\""
            << ",\"entries\":" << index.entries.size()
            << ",\"packetEntries\":" << pktEntries
            << ",\"packetTickFirst\":" << pktFirst
            << ",\"packetTickMin\":" << pktMin
            << ",\"packetTickMax\":" << pktMax
            << ",\"packetBelow29368\":" << pktBelowOrigin
            << ",\"packetTicks\":\"" << pktTickList << "\""
            << ",\"commandCounts\":[";
  for (int i = 0; i < 9; ++i) {
    if (i) std::cout << ',';
    std::cout << commandCounts[i];
  }
  std::cout << "]"
            << ",\"firstEntries\":\"" << firstEntries << "\""
            << ",\"originFound\":" << (originFound ? "true" : "false")
            << ",\"firstPacketTick\":" << origin
            << ",\"soundEvents\":" << events.size()
            << ",\"validEvents\":" << validEvents
            << ",\"resolved\":" << resolved
            << ",\"unresolved\":" << unresolved
            << ",\"decodeFailures\":" << summary.decodedSoundEventFailures
            << ",\"minTick\":" << minTick
            << ",\"maxTick\":" << maxTick
            << ",\"distinctTicks\":" << byTick.size()
            << ",\"beforeOrigin\":" << beforeOrigin
            << ",\"atOrigin\":" << atOrigin
            << ",\"clampedToZero\":" << clampedTotal
            << ",\"nonDefaultVolume\":" << nonDefaultVolume
            << ",\"nonZeroOrigin\":" << nonZeroOrigin
            << ",\"packetOriginFound\":" << (packetOriginFound ? "true" : "false")
            << ",\"packetOrigin\":" << packetOrigin
            << ",\"clampedToZeroPacketOrigin\":" << clampedPacket
            << ",\"unplaceablePacketOrigin\":" << unplaceablePacket
            << ",\"firstTicksPacketOrigin\":[";
  for (int i = 0; i < 10; ++i) {
    if (i) std::cout << ',';
    std::cout << firstPacketTicks[i];
  }
  std::cout << "]"
            << ",\"firstTicks\":[";
  for (int i = 0; i < 10; ++i) {
    if (i) std::cout << ',';
    std::cout << firstTicks[i];
  }
  std::cout << "]"
            << ",\"delayZero\":" << delayZero
            << ",\"delayNegative\":" << delayNegative
            << ",\"delayPositive\":" << delayPositive
            << ",\"delayMin\":" << delayMin
            << ",\"delayMax\":" << delayMax
            << ",\"tickRate\":" << tickRate
            << ",\"timelineSize\":" << timeline.size()
            << ",\"timelineUnresolved\":" << timelineUnresolved
            << ",\"timelineUnplaceable\":" << timelineUnplaceable
            << ",\"timelineRefused\":" << timelineRefused
            << ",\"timelineMinTick\":" << timelineMinTick
            << ",\"timelineMaxTick\":" << timelineMaxTick
            << ",\"timelineFirstTicks\":[";
  for (int i = 0; i < 10; ++i) {
    if (i) std::cout << ',';
    std::cout << timelineFirstTicks[i];
  }
  std::cout << "]"
            << ",\"cumulativeTicks\":[";
  for (std::size_t i = 0; i < sizeof(cumulativeTicks) / sizeof(cumulativeTicks[0]); ++i) {
    if (i) std::cout << ',';
    std::cout << cumulativeTicks[i];
  }
  std::cout << "]"
            << ",\"cumulative\":[";
  for (std::size_t i = 0; i < sizeof(cumulative) / sizeof(cumulative[0]); ++i) {
    if (i) std::cout << ',';
    std::cout << cumulative[i];
  }
  std::cout << "]"
            << ",\"forwardSeen\":[";
  for (std::size_t i = 0; i < sampleCount; ++i) {
    if (i) std::cout << ',';
    std::cout << forwardSeen[i];
  }
  std::cout << "]"
            << ",\"seenBeforeDuplicate\":" << seenBeforeDuplicate
            << ",\"seenAfterDuplicate\":" << seenAfterDuplicate
            << ",\"duplicateTicksAfter\":" << duplicateTicksAfter
            << ",\"reverseRecoveriesAfter\":" << reverseRecoveriesAfter
            << ",\"replaySeen\":" << replaySeen
            << ",\"replayExpected\":" << replayExpected
            << ",\"replayFrom\":" << backTo
            << ",\"replayTo\":" << forwardTo
            << "}\n";
  return 0;
}
