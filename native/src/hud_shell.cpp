// hud_shell.cpp -- G0-3 (2026-12-02): code motion only.
//
// The per-frame HUD/camera block of wWinMain is copied here verbatim: same
// statements, same order, same trace text. The writeMetrics lambda stays in
// main; its call follows this function, so the order it always ran in is kept.
#include "main_internal.h"

#include <commctrl.h>

#include <string>
#include <vector>

#include "camera_script.h"
#include "main_camera.h"
#include "logstf_panel.h"
#include "main_hud.h"
#include "minimap.h"
#include "playback_state.h"
#include "spectate_target.h"
#include "ui_shell.h"

namespace tf2::native::main_internal {

void pushFramePanels(FramePanels& panels) {
  const HWND window = panels.window;
  auto& nativeUi = panels.nativeUi;
  auto& hudState = panels.hudState;
  auto& currentEntityStates = panels.currentEntityStates;
  auto& demoNetworkSummary = panels.demoNetworkSummary;
  const auto& demoHeader = panels.demoHeader;
  auto& g_spectateDirector = panels.spectateDirector;
  const bool hudOffCli = panels.hudOff;
  const bool hudLiveCli = panels.hudLive;
  const auto& captureFramePath = panels.captureFramePath;
  const auto spectateSceneTick = panels.spectateSceneTick;
  const bool cameraTraceReady = panels.cameraTraceReady;
  const bool cameraTraceDeferred = panels.cameraTraceDeferred;
  const char* cameraTraceMode = panels.cameraTraceMode;
  const bool cameraTraceHasTarget = panels.cameraTraceHasTarget;
  const auto& cameraTraceEye = panels.cameraTraceEye;
  const float cameraTracePitch = panels.cameraTracePitch;
  const float cameraTraceYaw = panels.cameraTraceYaw;
  const char* cameraTraceSource = panels.cameraTraceSource;
  auto& uiUpdateCalls = panels.uiUpdateCalls;
  const auto& g_cameraFollows = panels.cameraFollows;
  auto& g_cameraHoldsNoTarget = panels.cameraHoldsNoTarget;
  const auto& g_cameraFreezeFrames = panels.cameraFreezeFrames;
  auto& g_spectateLastTarget = panels.spectateLastTarget;
  auto& g_spectateLastTransitioning = panels.spectateLastTransitioning;
  auto& g_spectateLastProgress = panels.spectateLastProgress;
  auto& g_spectateManualTarget = panels.spectateManualTarget;
  const bool g_spectateShowCorpses = panels.spectateShowCorpses;
  auto& minimapPoseValid = panels.minimapPoseValid;
  auto& minimapPoseMap = panels.minimapPoseMap;
  auto& minimapPoseEyeX = panels.minimapPoseEyeX;
  auto& minimapPoseEyeY = panels.minimapPoseEyeY;
  auto& minimapPoseYaw = panels.minimapPoseYaw;
  const auto refreshWindowTitle = panels.refreshWindowTitle;
  auto& titleUpdateCalls = panels.titleUpdateCalls;
  const bool hudMinimapCli = panels.hudMinimapCli;
  const bool hudBroadcastCli = panels.hudBroadcastCli;
  const auto& g_gameplayFxReading = panels.gameplayFxReading;
  const bool g_gameplayFxReadingValid = panels.gameplayFxReadingValid;
  const int g_cliHudTimelineEntity = panels.hudTimelineEntity;
    // T79/T84: the frame's camera, printed after every site that can move it and
    // before the capture is armed. The eye/pitch/yaw/src here are the ones the
    // draw below uses; on a SourceTV recording that is the relay's placement
    // (src=follow), not the demo view the decision site could not find.
    if (cameraTraceReady) {
      // The deferred hold is resolved here: the relay had a target when the
      // decision was taken but did not place the camera (unreadable facing or no
      // focus), so the frame really is a hold.
      if (cameraTraceDeferred) ++g_cameraHoldsNoTarget;
      traceFmt("scene: camera mode=%s target=%d follows=%u holds=%u freeze=%u"
        " eye=%.1f,%.1f,%.1f pitch=%.2f yaw=%.2f src=%s",
        cameraTraceMode, cameraTraceHasTarget ? 1 : 0,
        g_cameraFollows, g_cameraHoldsNoTarget, g_cameraFreezeFrames,
        cameraTraceEye[0], cameraTraceEye[1], cameraTraceEye[2],
        cameraTracePitch, cameraTraceYaw, cameraTraceSource);
    }
    // Printed on change, not per frame: the trace of a long run must stay
    // readable, and a line per frame is exactly the sort of noise that made a
    // previous 500 MB trace impossible to inspect. A progress step is a change,
    // though -- that is how the paused handover shows its intermediate positions.
    const double spectateProgress = g_spectateDirector.transitionProgress();
    const bool spectateProgressStep = g_spectateDirector.transitioning()
      && spectateProgress - g_spectateLastProgress >= 0.05;
    if (g_spectateDirector.targetIndex() != g_spectateLastTarget
        || (g_spectateDirector.transitioning() ? 1 : 0) != g_spectateLastTransitioning
        || spectateProgressStep) {
      g_spectateLastTarget = g_spectateDirector.targetIndex();
      g_spectateLastTransitioning = g_spectateDirector.transitioning() ? 1 : 0;
      g_spectateLastProgress = spectateProgress;
      std::string deadList;
      for (const std::int32_t deadIndex : g_spectateDirector.deadIndices()) {
        if (!deadList.empty()) deadList.push_back(',');
        deadList += std::to_string(deadIndex);
      }
      traceFmt("spectate: tick=%d dead=%s corpses=%d %s", static_cast<int>(spectateSceneTick),
        deadList.empty() ? "-" : deadList.c_str(), g_spectateShowCorpses ? 1 : 0,
        g_spectateDirector.traceFields().c_str());
    }
    nativeUi.setPlaybackState(g_playback.tick, g_playback.enabled && !g_playback.paused,
      g_playback.reverse, g_playback.speed);
    // All three are called every iteration on purpose -- the cheap part of each
    // is the state comparison, and that comparison is what lets the expensive
    // part (SendMessageW, SetWindowTextW, GetProcessMemoryInfo) run only when
    // the state behind it has moved. Both updaters return whether they pushed,
    // so the counters read "work done", not "calls made"; that is the number a
    // gate can distinguish "the cache works" with, because a counter that
    // incremented on every call would be identical to main_loop_iterations.
    // T54: advance the panel's asynchronous work once per frame. Inert while
    // the panel is closed (the controller returns immediately).
    tf2::native::logsPanelPump(window);
    if (updateNativeUiControls(window)) ++uiUpdateCalls;
    // I3c: --ui-list-click is the mouse path's test hook. The select comes first
    // because LBN_DBLCLK is sent for an item the user already selected on the first
    // click; posting it alone would read LB_GETCURSEL, find nothing, and "pass" by
    // doing nothing.
    if (g_uiListClickCli >= 0 && g_uiResultsList) {
      const int itemCount =
        static_cast<int>(SendMessageW(g_uiResultsList, LB_GETCOUNT, 0, 0));
      if (itemCount > g_uiListClickCli) {
        SendMessageW(g_uiResultsList, LB_SETCURSEL,
          static_cast<WPARAM>(g_uiListClickCli), 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(kUiResultsList, LBN_DBLCLK),
          reinterpret_cast<LPARAM>(g_uiResultsList));
        g_uiListClickCli = -1;
      }
    }
    if (refreshWindowTitle()) ++titleUpdateCalls;
    // T97: the live readout. The one line this task adds to main.cpp, placed here
    // because the frame state above is final and the draw below has not happened.
    // The first three arguments are the run's mode, decided from parsed flags only:
    // evidenceRun (a --capture-frame run), --hud-off, --hud-live. main_hud.cpp holds
    // the three-state rule and the reason an evidence frame is suppressed by default.
    // T126: the relay's decision rides along, because the name belongs to the
    // player the camera is behind, not to the signon svc_SetView entity that
    // summary.lastViewEntity holds. Both are passed even with no target so the
    // fallback is a reading in the trace (nameFallback=1) rather than a guess.
    // E9: hand the panel the pose of the frame it is about to be drawn on. Only a
    // run that asked for the panel pays for this; without the switch the HUD's
    // minimapHudFramePushed() answers false and nothing is composed or printed.
    // cameraTraceEye/cameraTraceYaw are this frame's camera readings (declared with
    // the rest of the frame state above), and the map is the one the DEMO names --
    // not a launch default -- so the panel and the demo cannot disagree about where
    // the player is standing.
    if (cameraTraceReady) {
      minimapPoseValid = true;
      minimapPoseMap = demoHeader.mapName;
      minimapPoseEyeX = cameraTraceEye[0];
      minimapPoseEyeY = cameraTraceEye[1];
      minimapPoseYaw = cameraTraceYaw;
    }
    if (hudMinimapCli) {
      tf2::native::MinimapHudFrame minimapFrame;
      // A frame with no camera reading still has a camera: the one the last frame
      // was drawn with, on a stopped clock. Reuse it when it belongs to this map,
      // and draw nothing only when no pose has ever been produced for this map.
      const bool reusePose = !cameraTraceReady && minimapPoseValid
        && minimapPoseMap == demoHeader.mapName;
      minimapFrame.valid = cameraTraceReady || reusePose;
      minimapFrame.mapName = demoHeader.mapName;
      // Read only a pose a frame actually produced. The locals below carry
      // whatever the last branch left, so this frame's reading is used when it has
      // one, the tracked last pose of this map when it does not, and nothing else.
      minimapFrame.eyeX = cameraTraceReady ? cameraTraceEye[0]
        : (reusePose ? minimapPoseEyeX : 0.0f);
      minimapFrame.eyeY = cameraTraceReady ? cameraTraceEye[1]
        : (reusePose ? minimapPoseEyeY : 0.0f);
      minimapFrame.yawDegrees = cameraTraceReady ? cameraTraceYaw
        : (reusePose ? minimapPoseYaw : 0.0f);
      minimapFrame.tick = g_playback.tick;
      tf2::native::minimapHudSetFrame(minimapFrame);
    }
    // A4 (section 9.2 items 1 and 3): who the two follow-only layers describe, pushed
    // once per frame so switching player switches the bar and the curve. The CLI pin wins
    // over the camera's own target so a gate can photograph a named player; with neither,
    // -1 draws neither layer -- a strip must never claim "alive" for a player nobody is
    // following.
    {
      std::int32_t timelineEntity = -1;
      if (g_cliHudTimelineEntity >= 0) {
        timelineEntity = g_cliHudTimelineEntity;
      } else if (g_spectateDirector.focusValid()) {
        timelineEntity = static_cast<std::int32_t>(g_spectateDirector.targetIndex());
      } else if (const auto* rec = tf2::native::main_internal::hudRecordingClassification();
          rec != nullptr && rec->kind == tf2::native::DemoRecordingKind::Pov
          && rec->recorderEntityIndex > 0) {
        timelineEntity = rec->recorderEntityIndex;
      }
      tf2::native::main_internal::hudSetTimelineFollowEntity(timelineEntity);
    }
    // H1 (2026-11-23, UI shell design section 7): the broadcast overlay's two
    // inputs, pushed once per frame. The FX pointer is THIS frame's gameplay reading
    // -- the same object the world pass consumed -- or null when the recording gave
    // no reading at all, in which case the overlay draws its rows without charge
    // numbers instead of inventing zeroes.
    tf2::native::main_internal::hudSetBroadcast(
      tf2::native::main_internal::uiShellAutoBroadcastEnabled(hudBroadcastCli));
    tf2::native::main_internal::hudSetBroadcastFx(
      g_gameplayFxReadingValid ? &g_gameplayFxReading : nullptr);
    // I3b (design sections 9.1/9.4): a click on one result row lands the workspace three
    // seconds before that anomaly and plays. Queued rather than applied where the rows
    // are built, because a seek request is refused until the session is bound. The
    // trace reports what the request API answered, not what this code intended.
    if (g_resultsSelectPending >= 0) {
      const tf2::native::UiResultActivation activation = tf2::native::activateResultRow(
          g_analysisResultRows, static_cast<std::size_t>(g_resultsSelectPending));
      if (activation.valid) {
        tf2::native::PlaybackRequest seek;
        seek.kind = tf2::native::PlaybackRequestKind::JumpTicks;
        seek.tick = activation.row.seekTick;
        seek.source = "results";
        const tf2::native::PlaybackResult seekResult = applyPlaybackRequest(seek);
        tf2::native::PlaybackRequest resume;
        resume.kind = tf2::native::PlaybackRequestKind::SetPaused;
        resume.paused = false;
        resume.source = "results";
        const tf2::native::PlaybackResult resumeResult = applyPlaybackRequest(resume);
        const bool seekAccepted =
            seekResult.status == tf2::native::PlaybackRequestStatus::Applied
            || seekResult.status == tf2::native::PlaybackRequestStatus::SameTick;
        const bool resumeAccepted =
            resumeResult.status == tf2::native::PlaybackRequestStatus::Applied;
        if (activation.row.switchesPlayer && activation.row.entity >= 0) {
          // Rules 4 and 5 in spectate_target.h: a manual pick applies the same frame
          // and wins over the recording's own director -- that is what "switch to that
          // player" means for a teleport or a sharp turn.
          g_spectateManualTarget = activation.row.entity;
        }
        traceFmt("analysis: results click index=%d start=%d seek=%d kind=%s entity=%d switch=%d seeked=%d playing=%d tick=%d",
            activation.row.index, static_cast<int>(activation.row.startTick),
            static_cast<int>(activation.row.seekTick),
            tf2::native::uiMotionAnomalyKindName(activation.row.kind),
            static_cast<int>(activation.row.entity), activation.row.switchesPlayer ? 1 : 0,
            seekAccepted ? 1 : 0, resumeAccepted ? 1 : 0, static_cast<int>(g_playback.tick));
      } else {
        traceFmt("analysis: results click index=%d refused rows=%zu", g_resultsSelectPending,
            g_analysisResultRows.size());
      }
      g_resultsSelectPending = -1;
    }
    const bool useObserved = panels.hudObservedValid && panels.hudObservedEntity >= 1;
    const std::int32_t liveTargetEntity = useObserved
      ? panels.hudObservedEntity
      : g_spectateDirector.targetIndex();
    const bool liveTargetValid = useObserved ? true : g_spectateDirector.focusValid();
    updateUiShellPlayers(currentEntityStates, demoNetworkSummary, demoHeader.mapName,
      g_playback.tick, g_playback.tickRate,
      liveTargetValid ? liveTargetEntity : -1);
    if (g_cliUiShellSelectPlayer >= 0 && uiShellActive() && uiShellPlayerPanelWindow()) {
      NMITEMACTIVATE click{};
      click.hdr.hwndFrom = uiShellPlayerPanelWindow();
      click.hdr.idFrom = static_cast<UINT_PTR>(tf2::native::kUiShellPlayerPanel);
      click.hdr.code = NM_CLICK;
      click.iItem = g_cliUiShellSelectPlayer;
      click.iSubItem = 0;
      SendMessageW(window, WM_NOTIFY, static_cast<WPARAM>(click.hdr.idFrom),
        reinterpret_cast<LPARAM>(&click));
      g_cliUiShellSelectPlayer = -1;
    }
    hudApplyLive(window, !captureFramePath.empty(), hudOffCli, hudLiveCli,
      demoHeader.mapName,
      g_playback, hudState, currentEntityStates, demoNetworkSummary,
      liveTargetEntity, liveTargetValid, spectateSceneTick);
}

}  // namespace tf2::native::main_internal
