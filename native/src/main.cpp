#include "native_renderer.h"
#include "launcher_surface.h"
#include "main_launcher_import.h"
#include "frame_pacing.h"
#include <deque>
#include <limits>
#include "asset_root.h"
#include "map_lookup.h"
#include "map_catalog.h"
#include "map_audit.h"
#include "settings_store.h"
#include "vpk_archive.h"
#include "asset_lookup.h"
#include "vtf_texture.h"
#include "world_material.h"
#include "world_material_features.h"
#include "world_lighting.h"
#include "vmt_material.h"
#include "bsp_map.h"
#include "collision_world.h"
#include "demo_header.h"
#include "demo_motion_detect.h"
#include "demo_match_timeline.h"
#include "demo_tick_audit.h"
#include "audio_player.h"
#include "effects_timeline.h"
#include "bullet_tracer.h"
#include "gameplay_effects.h"
#include "playback_hud.h"
#include "model_loader.h"
// T60: the one material-slot resolver the audit probe also calls, so the pixels
// and the published reading cannot disagree.
#include "material_slot_resolution.h"
#include "viewmodel.h"
#include "viewmodel_switch.h"
#include "pov_weapon_sim.h"
#include "entity_model.h"
#include "entity_dormant.h"
#include "entity_interp_view.h"
#include "entity_transform_track.h"
#include "entity_overlay.h"
// T61.1 review 2, P1: the id->colour mapping and its 255 ceiling live in one
// place so the product and the gate cannot disagree about the encoding.
#include "entity_id_color.h"
// T53: the trajectory overlay builder and its retained-row query.
#include "projectile_track.h"
#include "projectile_overlay.h"
#include "animation_binding.h"
// pose_upright.h has a helper named `near`; minwindef.h (reached through the
// Windows headers) defines `near` as an empty legacy macro that would mangle
// that declaration. Give the header its name for this TU only and restore the
// host macro state afterwards, so nothing else in the file changes meaning.
#pragma push_macro("near")
#undef near
#include "pose_upright.h"
#pragma pop_macro("near")
#include "animation_sequence_match.h"
#include "player_air_animation.h"
// T61: the pure animation clock. In the product rather than inlined because the
// probe and the gate drive the same arithmetic (see animation_clock.h).
#include "animation_clock.h"
// §17.4: the workspace free camera's step arithmetic, shared by both panes. The
// numbers were moved out of the WM_MOUSEMOVE handler and the per-frame free
// camera block below (see the header's provenance note); the probe and the gate
// drive the same lines, and pane 0 alone is behaviourally unchanged.
#include "free_camera_step.h"
#include "freecam_mouse_lock.h"
#include "popout_dual_pane.h"
#include "world_trace_diag.h"
#include "frame_trace_diag.h"
#include "dynamic_brush_pose.h"
#include "map_prepare.h"
#include "camera_eye_resolve.h"
#include "animation_blend.h"
#include "animation_gesture.h"
#include "player_action_resolve.h"
#include "animation_foot_yaw.h"
#include "animation_move_blend.h"
#include "animation_pose_family.h"
// D84-1: stable per-instance digest for the default-off --trace-instance-digest
// capture-frame diagnostic.
#include "instance_digest.h"
// D84-3/X1: the tick-pure animation phase. Default off; when armed the cycle is a
// pure function of the tick instead of an accumulator over the ticks that were drawn.
#include "animation_phase_tick_pure.h"
// D-26: the runtime phase track shared with the phase-seek gate. Used only when
// --tick-phase-pure is armed; the OFF path keeps the legacy clock above.
#include "animation_phase_for_tick.h"
#include "item_schema.h"
#include "wearable_instance.h"
#include "wearable_pose.h"
#include "grenade_barrel.h"
#include "native_ui.h"
#include "pane_input.h"
// T70: the request/landing ledger. Pure logic (no Win32/D3D) so the probe
// that checks the transport rules links the same translation unit the product
// runs.
#include "playback_control.h"
#include "hud_import.h"
#include "hud_state.h"
#include "map_basemap.h"
#include "map_overview.h"
#include "hud_panel.h"
// wideToUtf8 / utf8ToWide: the narrow/wide bridge the HUD document path needs,
// shared with T50's settings layer rather than re-implemented here.
#include "ini_section.h"
#include "keybinds.h"
#include "install_lifecycle.h"
// T50: the camera contract. The director owns the freeze rule and the camera
// operations, the store owns the named bookmarks, the table owns every key the
// product binds. All three are in the product (not only in the probe) for the
// same reason the rest of this file's collaborators are: a probe with its own
// copy would only prove that two copies agree.
#include "camera_director.h"
#include "chase_camera.h"
// T66: the SourceTV relay camera -- who is being watched, when a death hands the
// view over, and which dead bodies must not be drawn. Pure logic, no D3D.
#include "spectate_target.h"
#include "camera_bookmarks.h"
#include "keybinds.h"
// T50: wideToUtf8, so a name typed into the bookmark field reaches the store in
// the same encoding the settings file uses.
#include "ini_section.h"
#include "logstf_panel.h"
#include "logstf_viewer.h"
// T71/T72: the review workspace + bookmark session, so the product (not only a
// probe) can open a workspace, remember the camera and list bookmarks.
#include "review_session.h"
#include "ui_shell.h"
#include "ui_strings.h"
// D2D step 2 (owner 2026-12-03): the startup shell's pure model and its
// device-bound runtime. The wiring below is the only main.cpp surface it needs.
#include "ui_d2d.h"
#include "ui_theme.h"

// T76 (2026-10-29): the T37 installer lifecycle and the TF2_NATIVE_TRACE
// channel moved out of this file -- src/main_lifecycle.cpp and
// src/main_trace.cpp respectively. Their declarations are in main_internal.h,
// and the using-directive below keeps every call site spelled exactly as it
// was: this was a move, not a rewrite.
#include "main_internal.h"
#include "player_resources.h"
#include "player_bodygroups.h"
#include "main_frame_wait.h"
#include "main_entity_snapshot.h"
#include "main_world_textures.h"
#include "main_world_visibility.h"
#include "main_static_props.h"
#include "main_mesh_staging.h"
#include "main_cli.h"
#include "playback_state.h"
#include "main_hud.h"
#include "main_viewmodel.h"
#include "crosshair_overlay.h"
#include "target_identity.h"
// SET-1 (wiring for F): the owned settings panel and its runtime bindings.
#include "settings_panel.h"
// E9: the minimap panel's tables, projection and frame hand-off. Header-only by
// design -- the product does not link src/minimap.cpp (that object belongs to the
// probe target), so the drawing half calls the inline rules the header carries.
#include "minimap.h"
#include "main_camera.h"
// T76 stage 4 (2026-11-13): the camera-script driver is a second translation
// unit now (src/camera_script.cpp). Declarations only; the using-directive
// below keeps every call site in this file spelled exactly as it was.
#include "camera_script.h"

using namespace tf2::native::main_internal;

#include <Windows.h>
#include <Psapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <bcrypt.h>
#include <dxgi.h>
#include <psapi.h>
#include <algorithm>
#include <charconv>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <exception>
#include <fstream>
#include <future>
#include <mutex>
#include <shellapi.h>
// T51: SHBrowseForFolderW / SHGetPathFromIDListW. The folder picker is a shell
// dialog, not a common-item one: GetOpenFileNameW cannot return a directory, and
// a HUD is a directory.
#include <shlobj.h>
#include <new>
#include <string>
#include <sstream>
#include <thread>
#include <tuple>
#include <vector>
#include <memory>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

// T76 (2026-10-29): the renderer pointer, the HUD tray handles and the T50/T51
// shared key table live in tf2::native::main_internal, not in the anonymous
// namespace below. src/main_hud.cpp is a second translation unit now and the HUD
// layer reads these same objects; an anonymous-namespace definition has no name
// another file could declare, so these five are defined here instead.
#include "main_app_controls.h"

#include "main_window_proc.h"

int WINAPI wWinMain(HINSTANCE processInstance, HINSTANCE, PWSTR, int showCommand) {
  tf2::native::main_internal::installCrashHandler();
  try {
  #include "main_startup_init.h"
  #include "main_cli_parse.h"
  for (;;) {
  #include "main_session_setup.h"
  #include "main_attach_supply.h"
  const double stage2BspVpkStartMs = tf2::native::main_internal::traceNowMs();
  #include "main_map_load_stage.h"
  #include "main_scene_setup.h"
  #include "main_viewmodel_init.h"
  #include "main_gpu_reload.h"
  stage2AudioUiMs = tf2::native::main_internal::traceNowMs() - stage2AudioUiStartMs;
  const double stage2GpuStartMs = tf2::native::main_internal::traceNowMs();
  if (!reloadGpuResources()) {
    renderer.shutdown();
    g_renderer = nullptr;
    DestroyWindow(window);
    return 14;
  }
  stage2GpuReloadMs = tf2::native::main_internal::traceNowMs() - stage2GpuStartMs;
  // T8 (2026-10-16) diagnostic: the device-error policy at the bottom of the
  // loop reads `lastError()` without asking what set it. A load-time refusal that
  // the product deliberately degraded (a cubemap or texture it could not upload)
  // therefore still reaches the policy and ends the program with code 3, which
  // reads as "the device failed" when nothing has drawn yet. Print the error
  // here -- after the load, before any draw -- so "already set when the loop
  // began" and "returned by Present" are two different readings.
  traceFmt("gpu: post-reload lastError=0x%08lX",
    static_cast<unsigned long>(renderer.lastError()));
  renderer.clearLastError();
  std::vector<std::size_t> worldVisKeptIndices;
  StaticPropVisibility staticPropVisibility(displayMap);
  struct StaticPropLighting {
    tf2::native::BspLeafAmbientCube cube;
    bool sunVisible = false;
    bool resolved = false;
  };
  std::vector<StaticPropLighting> staticPropLighting;
  if (g_cliLightingPresetDa) staticPropLighting.resize(displayMap.staticProps.size());
  std::array<int, 2> worldVisAppliedClusters{-2, -2};
  bool worldDrawTraceEmitted = false;
  #include "main_metrics_diag.h"

  AsyncAttachCoordinator asyncAttach;
  const bool interactivePacing = interactivePlayback && captureFramePath.empty()
    && captureSequenceDir.empty();
  FrameWaiter frameWaiter(interactivePacing || (interactivePlayback && g_playback.enabled));
  double displayCheckAt = 0.0;
  double displayFrameSeconds = kTargetFrameSeconds;
  LARGE_INTEGER lastLoopSample = lastFrame;
  tf2::native::PlaybackFrameSmoother playbackFrameClock;
  double lastPlaybackClockSpeed = g_playback.speed;
  bool minimizedAudioStopped = false;
  while (running && !g_returnToLauncherRequested) {
    #include "main_frame_playback.h"
      #include "main_frame_entities.h"
      // ---- First-person ViewModel animation input (companion proof) --------
      // Resolved on every scene update, because the state it reads is only
      // available here: a ViewModel's sequence changes with the tick, and the
      // model the entity names as its own is only known once a demo packet has
      // been read.
      //
      // WHAT THIS DOES. The entity's m_nSequence indexes the entity's OWN model
      // -- `models/weapons/c_models/c_<class>_arms.mdl` -- and not the
      // `v_<weapon>.mdl` T2 drew, so the pass is switched to that model here. The
      // contract then proves the switch took: owner, model index, path equality,
      // table membership and bone count are each re-derived from what the
      // snapshot said, and a failure in any of them leaves the bind pose in place
      // rather than a half-applied pose. viewmodel.h carries the order.
      #include "main_frame_viewmodel.h"
      #include "main_frame_effects.h"
    }
    #include "main_frame_present.h"
  }
  if (asyncAttach.worker.valid()) asyncAttach.worker.wait();
  if (g_returnToLauncherRequested && IsWindow(window)) {
    g_returnToLauncherRequested = false;
    ++g_demoSessionGeneration;
    g_analysisResultRows.clear();
    tf2::native::AudioPlayer::stopAllRealTimeVoices();
    soundScheduler.stop();
    soundTimeline.clear();
    if (g_paneSplit) closePopoutWindow(false);
    const int savedRecent = g_d2dRuntime.selectedRecent();
    g_d2dRuntime.disable();
    renderer.shutdown();
    g_d2dRuntime.enable(d2dCallbacks, window);
    g_d2dRuntime.setSelectedRecent(savedRecent);
    g_d2dDemoSession = nullptr;
    g_playback = {};
    g_playbackControl = {};
    g_spectateDirector = {};
    g_followTarget = {};
    g_followState = {};
    g_recordingClassification = {};
    g_entityHistoryGapCount = 0;
    tf2::native::main_internal::hudClearRecordingClassification();
    tf2::native::resetEntityHistoryArchiveWriteFailed();
    g_scenePovEye = {};
    g_povDesiredTargetEntity = -1;
    g_povTargetLeftPvs = false;
    g_povHoldCamera = {};
    tf2::native::setSettingsPanelPovLodLocked(false);
    g_launcherImport = {};
    g_timelineReview.stop();
    g_freeCamPath.clear();
    g_activeDemoFilePath.clear();
    commandDemo.clear();
    if (!tf2::native::main_internal::g_cliExplicitViewModel) {
      commandViewModel.clear();
    }
    g_firstPersonSuppressed = false;
    g_firstPersonHeldState = {};
    continue;
  }
  LARGE_INTEGER metricsEnd{};
  if (QueryPerformanceCounter(&metricsEnd)) writeMetrics(metricsEnd, true);
  // The quiet-capture contract, read at the last point where everything it
  // names is still alive: a capture exit does not destroy the window, the
  // scheduler still holds its final counters, and the capture result is the
  // same value the exit code was chosen from. `audio_device_opened` is the
  // process-wide waveOutOpen call count -- 0 means no device was opened or
  // even asked for, which is the reading that separates "--audio-disabled
  // works" from "the flag was ignored". AUD-10: `events_skipped` counts the voice
  // class only and `events_skipped_disabled` is printed beside it -- one folded
  // number made "--audio-disabled skipped everything" read exactly like "the sound
  // was lost". The contract still cares that nothing played.
  {
    const ExitSummaryInputs exitSummaryInputs{window, soundScheduler, audioDisabled,
      static_cast<int>(message.wParam), renderedFrames, captureRequested, renderer,
      captureDepthPath, metricsPath, metricsFile, metricsWriteCalls, soundTimeline,
      soundEventsRead, firstPacketTick, soundOriginTick, captureOvershootClamped,
      g_cameraFollows, g_cameraHoldsNoTarget, g_cameraFreezeFrames, g_cameraModeApplies,
      g_spectateArgumentRejected, g_spectateShowCorpses, g_spectateHiddenInstances,
      g_spectateDirector, g_followTarget, g_followState, g_followPicks, g_followIdempotent,
      g_followRejects, g_followFallbacks, g_followPinnedDeaths, g_followNameMissing,
      g_followArgumentRejected, g_followRejectByBucket, g_followQueueCount,
      g_followQueueOverflows, kFollowQueueMax};
    printExitSummaries(exitSummaryInputs);
  }
  if (framePacingMonitor.enabled() && framePacingMonitor.summarize().totalFrames > 0u) {
    const std::string line = framePacingMonitor.formatSummaryLine("final");
    OutputDebugStringA((line + "\n").c_str());
    std::fprintf(stderr, "%s\n", line.c_str());
    std::fflush(stderr);
    traceFmt("%s", line.c_str());
  }
  // N24 B2-1 (2026-11-20): the exit-path persistence and teardown tail moved to
  // src/main_shutdown.cpp as pure code motion -- the seven steps, their order and
  // every trace line are unchanged. g_renderer = nullptr stays below because the
  // N12-C eye counters between them are a reading, not teardown.
  {
    ShutdownPersistenceInputs shutdownInputs{renderer, persistent, assets,
      hudConfigRequested, hudRoot, hudLayout};
    runShutdownPersistence(shutdownInputs);
  }

  // N12-C step 2: the eye counters, once, on the same exit path as the other
  // summaries. The eyes themselves are three floats in the trace; this is the
  // account of where each one came from, and it is the only reading that can tell
  // "the camera track answered every scene tick" from "the snapshot answered and
  // the track was never consulted".
  {
    const CameraEyeSummaryInputs eyeSummaryInputs{g_cameraPovEyeStats, g_cameraRelayEyeStats,
      demoNetworkSummary};
    printCameraEyeSummary(eyeSummaryInputs);
  }
  g_renderer = nullptr;
  // A scripted run reports its own failures through this code; every other run
  // keeps the historical WM_QUIT code.
  if (g_cameraScriptExitCode >= 0) return g_cameraScriptExitCode;
  return static_cast<int>(message.wParam);
  }
  } catch (const std::exception& ex) {
    tf2::native::main_internal::traceFmt("FATAL std::exception: %s", ex.what());
    std::terminate();
  } catch (...) {
    tf2::native::main_internal::traceCheckpoint("FATAL unknown C++ exception");
    std::terminate();
  }
}
