// diagnostics.cpp -- G0-2b (2026-12-02): code motion only.
//
// The exit-summary block and the N12-C eye counters of wWinMain are copied here
// verbatim: same statements, same order, same trace text. Anonymous-namespace
// counters travel in ExitSummaryInputs; the shutdown-persistence call stays in
// main between the two, so the order it always ran in is unchanged.
#include "main_internal.h"

#include <string>
#include <vector>

#include "audio_player.h"
#include "camera_director.h"
#include "camera_script.h"
#include "main_camera.h"
#include "playback_state.h"
#include "spectate_target.h"

namespace tf2::native::main_internal {

void printExitSummaries(const ExitSummaryInputs& inputs) {
  const HWND window = inputs.window;
  const auto& soundScheduler = inputs.soundScheduler;
  const bool audioDisabled = inputs.audioDisabled;
  const int exitWParam = inputs.exitWParam;
  const auto& renderedFrames = inputs.renderedFrames;
  const bool captureRequested = inputs.captureRequested;
  const auto& renderer = inputs.renderer;
  const auto& captureDepthPath = inputs.captureDepthPath;
  const auto& metricsPath = inputs.metricsPath;
  const auto& metricsFile = inputs.metricsFile;
  const auto metricsWriteCalls = inputs.metricsWriteCalls;
  const auto& soundTimeline = inputs.soundTimeline;
  const auto soundEventsRead = inputs.soundEventsRead;
  const auto firstPacketTick = inputs.firstPacketTick;
  const auto soundOriginTick = inputs.soundOriginTick;
  const auto captureOvershootClamped = inputs.captureOvershootClamped;
  const auto g_cameraFollows = inputs.cameraFollows;
  const auto g_cameraHoldsNoTarget = inputs.cameraHoldsNoTarget;
  const auto g_cameraFreezeFrames = inputs.cameraFreezeFrames;
  const auto g_cameraModeApplies = inputs.cameraModeApplies;
  const auto g_spectateArgumentRejected = inputs.spectateArgumentRejected;
  const bool g_spectateShowCorpses = inputs.spectateShowCorpses;
  const auto g_spectateHiddenInstances = inputs.spectateHiddenInstances;
  const auto& g_spectateDirector = inputs.spectateDirector;
  const auto& g_followTarget = inputs.followTarget;
  const auto g_followState = inputs.followState;
  const auto g_followPicks = inputs.followPicks;
  const auto g_followIdempotent = inputs.followIdempotent;
  const auto g_followRejects = inputs.followRejects;
  const auto g_followFallbacks = inputs.followFallbacks;
  const auto g_followPinnedDeaths = inputs.followPinnedDeaths;
  const auto g_followNameMissing = inputs.followNameMissing;
  const auto g_followArgumentRejected = inputs.followArgumentRejected;
  const auto& g_followRejectByBucket = inputs.followRejectByBucket;
  const auto g_followQueueCount = inputs.followQueueCount;
  const auto g_followQueueOverflows = inputs.followQueueOverflows;
  const auto kFollowQueueMax = inputs.followQueueCapacity;
  {
    const bool windowAlive = window && IsWindow(window) != 0;
    const auto& audioStats = soundScheduler.stats();
    // `audio_device_opened` is the historical field (every waveOutOpen call, so
    // a failed attempt moves it too); the T3 acceptance added the attempts /
    // successes pair so "the device was asked for N times and N opened" and
    // "N attempts, not one succeeded" are different readings. Under
    // --audio-disabled all three are 0.
    traceFmt("mode: summary window_created=%d window_visible=%d audio_mode=%s audio_device_opened=%zu"
      " audio_device_open_attempts=%u audio_device_opens_ok=%u events_seen=%zu events_played=%zu events_skipped=%zu events_skipped_disabled=%zu events_missing=%zu drawn=%llu capture_written=%d capture_depth_written=%d capture_depth_bytes=%llu pass_depth_written=%d metrics_written=%d exit=%d audio_master_volume=%.4f audio_muted=%d",
      windowAlive ? 1 : 0,
      (windowAlive && IsWindowVisible(window)) ? 1 : 0,
      audioDisabled ? "disabled" : "device",
      tf2::native::waveOutOpenCalls(),
      tf2::native::audioDeviceOpenAttempts(),
      tf2::native::audioDeviceOpenedCount(),
      audioStats.eventsSeen, audioStats.eventsPlayed,
      // AUD-10: the voice and device-disabled skip classes are separate
      // readings now; folding them was the defect.
      audioStats.eventsSkippedVoice,
      audioStats.eventsSkippedDisabled,
      audioStats.eventsMissingResource,
      static_cast<unsigned long long>(renderedFrames),
      (captureRequested && renderer.lastFrameCaptureSucceeded()) ? 1 : 0,
      (!captureDepthPath.empty() && renderer.lastDepthCaptureSucceeded()) ? 1 : 0,
      renderer.lastDepthCaptureBytes(),
      renderer.passDepthWritten(),
      (!metricsPath.empty() && metricsFile.is_open() && metricsWriteCalls > 0) ? 1 : 0,
      static_cast<int>(exitWParam),
      static_cast<double>(g_nativeUi ? g_nativeUi->volume() : 1.0f),
      (g_nativeUi != nullptr && g_nativeUi->muted()) ? 1 : 0);
    // The eight fields the audio wiring is accepted on, on one line so a gate
    // reads them from a single place. `soundEventsRead` is what the decoder
    // produced, `soundEventsScheduled` what survived the origin/name filter and
    // entered the timeline, and the three scheduler counters are what the
    // scheduler did with them. `soundEventsSkippedVoice` is only meaningful
    // because voice events are kept in the timeline and flagged rather than
    // refused before `add` -- otherwise it would be a counter that can only ever
    // read zero. `duplicateTicks` proves the "same tick does not replay" guard
    // actually fired; `reverseRecoveries` counts resets that moved the cursor
    // backwards, which is what a reverse run has to do to replay anything.
    if (tf2::native::audioDeviceRecoverEnabled()) {
      traceFmt("audio: device-recover fallbackAttempts=%u fallbackOpened=%u",
        tf2::native::audioDeviceFallbackAttempts(), tf2::native::audioDeviceFallbackOpened());
    }
    traceFmt("audio: summary soundEventsRead=%zu soundEventsScheduled=%zu soundEventsPlayed=%zu"
      " soundEventsSkippedVoice=%zu soundEventsMissingResource=%zu firstPacketTick=%d"
      " soundOriginTick=%d reverseRecoveries=%zu duplicateTicks=%zu"
      " soundEventsMp3Seen=%zu soundEventsMp3Played=%zu soundEventsMp3Skipped=%zu"
      " soundEventsMp3Failed=%zu soundEventsMp3Inaudible=%zu soundEventsInaudible=%zu"
      " soundEventsSkippedDisabled=%zu",
      soundEventsRead, soundTimeline.size(), audioStats.eventsPlayed,
      audioStats.eventsSkippedVoice, audioStats.eventsMissingResource,
      static_cast<int>(firstPacketTick), static_cast<int>(soundOriginTick),
      audioStats.reverseRecoveries, audioStats.duplicateTicks,
      audioStats.mp3EventsSeen, audioStats.mp3EventsPlayed, audioStats.mp3EventsSkipped,
      audioStats.mp3EventsFailed, audioStats.mp3EventsInaudible, audioStats.eventsInaudible,
      audioStats.eventsSkippedDisabled);
    // The camera/HUD contract, on one line so camera-ui-check.sh can pin it:
    // the mode the run ended in, the double-click window the controller
    // advertises (a constant, so a drift shows up as a changed reading), the
    // key counters (0 in a gate run -- no input exists -- and the scene-side
    // follow/hold/freeze split, where a real demo with observe targets must
    // read follows>=1 and a run must never read holds as a clear.
    traceFmt("camera: summary mode=%s modeChanges=%u spacePresses=%u spaceSingles=%u"
      " spaceDoubles=%u doubleWindowMs=%u pauseToggles=%u follows=%u holdsNoTarget=%u"
      " freezeFrames=%u modeApplies=%u",
      tf2::native::cameraModeName(g_cameraMode.mode()),
      g_cameraMode.modeChangeCount(), g_cameraMode.spacePressCount(),
      g_cameraMode.spaceSingleCount(), g_cameraMode.spaceDoubleCount(),
      tf2::native::CameraModeController::doubleClickWindowMs(),
      g_pauseKey.toggles, g_cameraFollows, g_cameraHoldsNoTarget,
      g_cameraFreezeFrames, g_cameraModeApplies);
    // T66: the relay contract on its own line, so the readings above stay
    // untouched. A run over a demo with real deaths must read deaths>=1 and
    // handovers>=1, must never read notarget>0 while players are alive, and must
    // keep hidden<=the number of player rows it ever saw die.
    traceFmt("spectate: summary rejectedFlags=%u corpses=%d hiddenInstances=%u %s",
      g_spectateArgumentRejected, g_spectateShowCorpses ? 1 : 0,
      g_spectateHiddenInstances, g_spectateDirector.traceFields().c_str());
    // N13 step 1, design section 5.1: the follow counters. Both lines are gated on
    // "this run did something with follow", and that gate is the A8 guardrail in its
    // strictest form: a run that never mentioned a follow flag prints NEITHER line,
    // so its trace is byte-identical to what step 1 found -- not merely compatible
    // line by line. When they do print they print together, every reject bucket
    // present with its zeros: a gate asserts noSlot=0, it does not infer it from an
    // absent field.
    const bool followActivity = g_followPicks > 0 || g_followFallbacks > 0
      || g_followTarget.valid || g_followArgumentRejected > 0;
    if (followActivity) {
      traceFmt("follow: summary picks=%u idempotent=%u rejects=%u fallbacks=%u pinnedDeaths=%u"
        " nameMissing=%u rejectedFlags=%u state=%s target=%d serial=%u",
        static_cast<unsigned>(g_followPicks), static_cast<unsigned>(g_followIdempotent),
        static_cast<unsigned>(g_followRejects), static_cast<unsigned>(g_followFallbacks),
        static_cast<unsigned>(g_followPinnedDeaths), static_cast<unsigned>(g_followNameMissing),
        static_cast<unsigned>(g_followArgumentRejected),
        tf2::native::followStateName(g_followState),
        static_cast<int>(g_followTarget.entityIndex),
        static_cast<unsigned>(g_followTarget.serial));
      traceFmt("follow: rejects indexOutOfRange=%u noSlot=%u notObservable=%u isObserver=%u"
        " dead=%u noCandidates=%u noPovEye=%u",
        static_cast<unsigned>(g_followRejectByBucket[0]),
        static_cast<unsigned>(g_followRejectByBucket[1]),
        static_cast<unsigned>(g_followRejectByBucket[2]),
        static_cast<unsigned>(g_followRejectByBucket[3]),
        static_cast<unsigned>(g_followRejectByBucket[4]),
        static_cast<unsigned>(g_followRejectByBucket[5]),
        static_cast<unsigned>(g_followRejectByBucket[6]));
      traceFmt("follow: queue capacity=%u overflow=%u pending=%u",
        static_cast<unsigned>(kFollowQueueMax),
        static_cast<unsigned>(g_followQueueOverflows),
        static_cast<unsigned>(g_followQueueCount));
    }
    // T50: the contract this round adds, on its own line so the T4 gate's
    // readings above are untouched. `frozenFrames` counts main-loop iterations
    // that ran while paused with the tick holding; `violations` counts the ones
    // where it moved anyway, and must be 0 in every run without a defect.
    traceFmt("camera: director frozen=%u advanced=%u violations=%u tick=%d"
      " moves=%u movesWhilePaused=%u freeFlySteps=%u bookmarkApplies=%u"
      " resetToPlayer=%u/%u resetView=%u focusSuppressed=%u captures=%u",
      g_cameraDirector.frozenDemoFrames(), g_cameraDirector.advancedDemoFrames(),
      g_cameraDirector.pauseViolations(), static_cast<int>(g_cameraDirector.lastTick()),
      g_cameraDirector.cameraMoves(), g_cameraDirector.cameraMovesWhilePaused(),
      g_cameraDirector.freeFlySteps(), g_cameraDirector.bookmarkApplies(),
      g_cameraDirector.resetToPlayerRequests(), g_cameraDirector.resetToPlayerApplies(),
      g_cameraDirector.resetViewCount(), g_hotkeySuppressedByFocus, g_cameraCaptures);
    // D84-4: capture overshoot clamp counter. Separate line so all existing
    // T4/T70 gate readings above stay byte-identical on a default run.
    traceFmt("capture: overshootClamped=%llu",
      static_cast<unsigned long long>(captureOvershootClamped));
    traceFmt("camera: bookmarks saved=%zu of=%zu saves=%u deletes=%u jumps=%u refusals=%u",
      g_cameraBookmarks.savedCount(), tf2::native::kCameraBookmarkSlots,
      g_cameraBookmarks.saveCount(), g_cameraBookmarks.deleteCount(),
      g_cameraBookmarks.jumpCount(), g_cameraBookmarks.refusedCount());
    // T70: the transport ledger's exit summary. One line so a gate reads every
    // counter from a single place; "landings" counts scene resolves that
    // accepted the pending request, "unavailable" the ones that could not (the
    // frame status says which reason).
    {
      const tf2::native::PlaybackReadings playbackSummary = g_playbackControl.readings();
      traceFmt("playback: summary requests=%llu landings=%llu rejected=%llu clampedStart=%llu"
        " clampedEnd=%llu interruptedSeeks=%llu superseded=%llu staleLandings=%llu sameTick=%llu"
        " speedChanges=%llu advanceTicks=%llu stepsForward=%llu stepsBackward=%llu jumps1s=%llu"
        " jumps5s=%llu exact=%llu checkpoint=%llu unavailable=%llu focusSuppressed=%llu"
        " elapsedSeconds=%.6f maxFrameDelta=%d lastRequestedTick=%d lastLandedTick=%d"
        " lastStatus=%s lastFrameStatus=%s",
        static_cast<unsigned long long>(playbackSummary.requests),
        static_cast<unsigned long long>(playbackSummary.landings),
        static_cast<unsigned long long>(playbackSummary.rejected),
        static_cast<unsigned long long>(playbackSummary.clampedAtStart),
        static_cast<unsigned long long>(playbackSummary.clampedAtEnd),
        static_cast<unsigned long long>(playbackSummary.interruptedSeeks),
        static_cast<unsigned long long>(playbackSummary.superseded),
        static_cast<unsigned long long>(playbackSummary.staleLandings),
        static_cast<unsigned long long>(playbackSummary.sameTick),
        static_cast<unsigned long long>(playbackSummary.speedChanges),
        static_cast<unsigned long long>(playbackSummary.advanceTicks),
        static_cast<unsigned long long>(playbackSummary.stepsForward),
        static_cast<unsigned long long>(playbackSummary.stepsBackward),
        static_cast<unsigned long long>(playbackSummary.jumps1s),
        static_cast<unsigned long long>(playbackSummary.jumps5s),
        static_cast<unsigned long long>(playbackSummary.exact),
        static_cast<unsigned long long>(playbackSummary.checkpoint),
        static_cast<unsigned long long>(playbackSummary.unavailable),
        static_cast<unsigned long long>(playbackSummary.focusSuppressed),
        playbackSummary.elapsedSeconds,
        static_cast<int>(playbackSummary.maxFrameDelta),
        static_cast<int>(playbackSummary.lastRequestedTick),
        static_cast<int>(playbackSummary.lastLandedTick),
        tf2::native::PlaybackControl::statusName(playbackSummary.lastStatus),
        tf2::native::PlaybackControl::frameStatusName(playbackSummary.lastFrameStatus));
    }
    // Counters for the WHOLE shared table, so the same neutral prefix. The
    // action count in a merged build includes T51's three, and a gate that
    // pinned an exact 27 here would go red the moment the two features met --
    // a green gate that turns red on a CORRECT merge is worse than no
    // assertion, so the count is reported rather than pinned, and the pinned
    // 27 lives in camera_probe against the camera-only table.
    traceFmt("keys: table actions=%zu sets=%u conflicts=%u resets=%u dispatched=%u"
      " unbound=%u suppressed=%u last=%s",
      g_keyBinds.actions().size(), g_keyBinds.setCount(), g_keyBinds.conflictCount(),
      g_keyBinds.resetCount(), g_keyBinds.dispatchOkCount(),
      g_keyBinds.dispatchUnboundCount(), g_keyBinds.suppressedByFocusCount(),
      g_lastDispatchedAction.empty() ? "-" : g_lastDispatchedAction.c_str());
    // Every action and the chord it currently holds, one line per action. A
    // gate that has to prove "the binding a user set is the one that fires"
    // needs the table, not a summary of it.
    //
    // The prefix is `keys:`, NOT `camera:`, because this table is shared
    // (contract 1.2/2): T51's hud.* actions live in it too, so a line named
    // after one of the two features would be a lie for the other's rows. The
    // action id identifies a row -- a reader filters on that, not on the
    // prefix. This is the reading a second feature's gate should assert
    // against: the MERGED table, which is exactly where two features could
    // disagree about who owns a key.
    for (const auto& action : g_keyBinds.actions()) {
      traceFmt("keys: bind action=%s chord=%s", action.c_str(),
        tf2::native::formatChord(g_keyBinds.actionKey(action)).c_str());
    }
    for (std::size_t slot = 1; slot <= tf2::native::kCameraBookmarkSlots; ++slot) {
      const auto& bookmark = g_cameraBookmarks.at(slot);
      if (!bookmark.saved) {
        traceFmt("camera: bookmark slot=%zu saved=0", slot);
        continue;
      }
      traceFmt("camera: bookmark slot=%zu saved=1 name=%s mode=%s tick=%d %s",
        slot, bookmark.name.c_str(), bookmark.mode.c_str(),
        static_cast<int>(bookmark.tick),
        tf2::native::poseTraceFields(bookmark.pose).c_str());
    }
  }
}

void printCameraEyeSummary(const CameraEyeSummaryInputs& inputs) {
  const auto& g_cameraPovEyeStats = inputs.pov;
  const auto& g_cameraRelayEyeStats = inputs.relay;
  const auto& demoNetworkSummary = inputs.demoNetworkSummary;
  {
    const CameraEyeStats& pov = g_cameraPovEyeStats;
    const CameraEyeStats& relay = g_cameraRelayEyeStats;
    traceFmt("camera: eye summary trackEnabled=%d trackRows=%zu trackBytes=%zu trackOrdered=%d"
      " povQueries=%zu povExact=%zu povBackfill=%zu povBackfillMaxTicks=%d"
      " povFallbackNoSample=%zu povFallbackDistance=%zu povFallbackTickUnresolved=%zu"
      " povIdentityMismatch=%zu povRowMissingOrigin=%zu povRowMissingOffset=%zu"
      " povRowOffsetOutOfRange=%zu povRowIncomplete=%zu povRowDead=%zu povRowObserving=%zu"
      " povApplied=%zu povSnapshotFallbacks=%zu"
      " relayQueries=%zu relayExact=%zu relayBackfill=%zu relayBackfillMaxTicks=%d"
      " relayFallbackNoSample=%zu relayFallbackDistance=%zu relayFallbackTickUnresolved=%zu"
      " relayIdentityMismatch=%zu relayRowMissingOrigin=%zu relayRowMissingOffset=%zu"
      " relayRowOffsetOutOfRange=%zu relayRowIncomplete=%zu relayRowDead=%zu relayRowObserving=%zu"
      " relayApplied=%zu relaySnapshotFallbacks=%zu",
      demoNetworkSummary.cameraTrackLimits.enabled ? 1 : 0,
      demoNetworkSummary.cameraTickSamples.size(),
      demoNetworkSummary.cameraTickSamples.size() * sizeof(tf2::native::CameraTickSample),
      tf2::native::cameraTickOrderingHolds(demoNetworkSummary, nullptr) ? 1 : 0,
      pov.queries, pov.exact, pov.backfill, static_cast<int>(pov.backfillMaxTicks),
      pov.fallbackNoSample, pov.fallbackDistance, pov.fallbackTickUnresolved,
      pov.identityMismatch, pov.rowMissingOrigin, pov.rowMissingOffset,
      pov.rowOffsetOutOfRange, pov.rowIncomplete, pov.rowDead, pov.rowObserving,
      pov.applied, pov.snapshotFallbacks,
      relay.queries, relay.exact, relay.backfill, static_cast<int>(relay.backfillMaxTicks),
      relay.fallbackNoSample, relay.fallbackDistance, relay.fallbackTickUnresolved,
      relay.identityMismatch, relay.rowMissingOrigin, relay.rowMissingOffset,
      relay.rowOffsetOutOfRange, relay.rowIncomplete, relay.rowDead, relay.rowObserving,
      relay.applied, relay.snapshotFallbacks);
  }
}

}  // namespace tf2::native::main_internal
