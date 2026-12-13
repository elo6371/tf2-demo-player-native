// capture_export.cpp -- G0-2a (2026-12-01): code motion only.
//
// The capture arm block and the capture report/exit block of wWinMain are copied
// here verbatim: same statements, same order, same trace text. The only changes
// are this header, the includes, the local aliases, and the two loop-control
// sites: PostQuitMessage+continue cannot cross a function boundary, so the
// report returns CaptureOutcome::Exit and the caller keeps PostQuitMessage and
// continue. captureExitCode() is the same depth/pass/range check the exit block
// always performed; it is a named function only so the two callers cannot drift.
#include "main_internal.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "main_hud.h"
#include "native_renderer.h"
#include "playback_state.h"

namespace tf2::native::main_internal {

void armCapture(CapturePlan& plan) {
  auto& renderer = plan.renderer;
  const HWND window = plan.window;
  auto& captureArmed = plan.captureArmed;
  auto& captureRequested = plan.captureRequested;
  auto& captureFramePath = plan.captureFramePath;
  const auto& captureDepthPath = plan.captureDepthPath;
  const auto& capturePassDepthPrefix = plan.capturePassDepthPrefix;
  const auto& captureRangeDepthPrefix = plan.captureRangeDepthPrefix;
  const auto& captureRangeWindow = plan.captureRangeWindow;
  const int captureRangeSkip = plan.captureRangeSkip;
  const auto& captureSequenceDir = plan.captureSequenceDir;
  auto& captureSequenceIndex = plan.captureSequenceIndex;
  auto& captureTick = plan.captureTick;
  const auto& captureSequenceCount = plan.captureSequenceCount;
  const auto& renderedFrames = plan.renderedFrames;
  const auto& entityTintWhiteInstances = plan.entityTintWhiteInstances;
  const auto& entityTintFallbackInstances = plan.entityTintFallbackInstances;
  const auto& entityTintDeferredInstances = plan.entityTintDeferredInstances;
  const auto& entityTintMutation = plan.entityTintMutation;
  const auto& entityBindPoseMutation = plan.entityBindPoseMutation;
  const auto& entityBindPoseMutationInstances = plan.entityBindPoseMutationInstances;
  const auto& entityBodyMutationInstances = plan.entityBodyMutationInstances;
  const auto& entityTintFallbackKeyCounts = plan.entityTintFallbackKeyCounts;
      if (captureArmed && g_renderer) hudApplyRects(window);
      // D78: only an explicit --capture-tick gates the frame. Without one the
      // sentinel is -1 and the capture still fires on the first draw, which is
      // what --capture-frame alone has always meant (frame-capture-check.sh,
      // minimap-hud-check.sh).
      if (g_renderer && captureArmed
          && (captureTick < 0 || g_playback.tick >= captureTick)) {
        // R1: the pass family is armed beside the frame it describes, so both are
        // consumed by the same draw. Cleared inside the renderer when it writes.
        renderer.setPassDepthPrefix(capturePassDepthPrefix.wstring());
        // R1b: the range probe rides the same capture frame as the pass probe.
        renderer.setRangeDepthPrefix(captureRangeDepthPrefix.wstring());
        renderer.setRangeDepthWindow(captureRangeWindow[0], captureRangeWindow[1],
          captureRangeWindow[2], captureRangeWindow[3]);
        renderer.setRangeDepthSkip(captureRangeSkip);
        // N27: frames are numbered from zero, not named after their tick, because
        // that is the name mf_export_probe reads ("frame_%03d.bmp"). The tick of
        // each frame is traced on the line below instead.
        if (!captureSequenceDir.empty()) {
          wchar_t sequenceName[32] = {};
          swprintf_s(sequenceName, L"frame_%03lld.bmp",
            static_cast<long long>(captureSequenceIndex));
          captureFramePath = captureSequenceDir / sequenceName;
        }
        renderer.requestFrameCapture(captureFramePath.wstring(), captureDepthPath.wstring());
        captureArmed = false;
        if (!captureSequenceDir.empty()) {
          traceFmt("capture: sequence frame index=%lld tick=%d",
            static_cast<long long>(captureSequenceIndex), static_cast<int>(g_playback.tick));
          ++captureSequenceIndex;
        }
        // T105/task-37 Half B: the per-instance lighting trace was armed for the
        // frame above and has already printed by now, so close the gate. Without
        // this the trace would keep printing on every later frame of the run and
        // the report would mix instances from frames the capture never showed.
        traceFmt("lighting-trace: gate closed tick=%d printed=%zu skipped=%zu",
          static_cast<int>(renderer.leafAmbientTraceTick()),
          renderer.leafAmbientTracePrinted(), renderer.leafAmbientTraceSkipped());
        renderer.disarmModelLightingTrace();
        // N27: only the LAST sequence frame takes the one-shot exit path; the ones
        // before it must leave the loop running so the next tick can be armed.
        captureRequested = captureSequenceDir.empty() || captureSequenceIndex >= captureSequenceCount;
        // T26: which tick the captured frame actually belongs to. The arm fires
        // on the first draw at or after the requested tick, and a run that
        // skips a tick captures a LATER camera than its neighbours -- measured:
        // a `world-ids` run drew 1999 then 2002, and its frame disagreed with
        // the matrix by ~15k pixels. A cross-frame account that mixes ticks is
        // comparing two cameras, so the tick travels with the frame instead of
        // being assumed from the flag.
        traceFmt("capture: armed requested=%d frame_tick=%d frames=%llu",
          static_cast<int>(captureTick), static_cast<int>(g_playback.tick),
          static_cast<unsigned long long>(renderedFrames));
        // D84-5: wrote/requested guard. This is traced at the arm site, in the
        // SAME iteration and draw that writes the frame (arm and write are
        // adjacent: requestFrameCapture only stores the path and the renderer
        // writes before Present in drawPaneInternal, no continue/return in
        // between). "wrote" is therefore the tick this frame is drawn and
        // written at; "requested" is the --capture-tick pin. This is a GUARD
        // that the two match, NOT a determinism proof: D-84 nondeterminism is
        // state accumulated over drawn ticks (00:10 owner ruling).
        traceFmt("capture: wrote tick=%d requested=%d",
          static_cast<int>(g_playback.tick), static_cast<int>(captureTick));
        // T105: the tint account travels with the frame it belongs to. white>0
        // and fallback==0 is the fixed reading; fallback>0 means some instance
        // in this frame had no painted texture and is still being colour-washed.
        traceFmt("gpu: entity tint white=%zu fallback=%zu deferred=%zu mutation=%d",
          entityTintWhiteInstances, entityTintFallbackInstances,
          entityTintDeferredInstances, entityTintMutation ? 1 : 0);
        // T105 draw stage: printed only when the switch is on, so a default run's
        // trace stays byte-identical, and a control run can be shown to have fired on
        // N instances rather than merely to have been asked for.
        if (entityBindPoseMutation) {
          traceFmt("gpu: entity bindPoseMutation forced=%zu",
            entityBindPoseMutationInstances);
        }
        // N17 item 3: the control's own receipt. Printed only when the environment
        // named a value, so a natural trace keeps its old bytes, and the value that
        // was forced is repeated here because the reader of the frame may not be the
        // reader of the command line.
        if (entityBodyMutationInstances > 0) {
          traceFmt("gpu: entity bodyMutation forced=%zu body=%s",
            entityBodyMutationInstances,
            std::getenv("TF2_NATIVE_BODY_MUTATION") != nullptr ? std::getenv("TF2_NATIVE_BODY_MUTATION") : "-");
        }
        // T105: a nonzero fallback is a number until it names the models behind
        // it. Sorted by count, bounded at eight, so a frame that keeps tinting
        // something says WHAT instead of only how many.
        if (!entityTintFallbackKeyCounts.empty()) {
          std::vector<std::pair<std::size_t, std::string>> fallbackRows;
          fallbackRows.reserve(entityTintFallbackKeyCounts.size());
          for (const auto& row : entityTintFallbackKeyCounts) {
            fallbackRows.emplace_back(row.second, row.first);
          }
          std::sort(fallbackRows.begin(), fallbackRows.end(),
            [](const std::pair<std::size_t, std::string>& left,
               const std::pair<std::size_t, std::string>& right) {
              return left.first != right.first ? left.first > right.first : left.second < right.second;
            });
          std::size_t fallbackRowsPrinted = 0;
          for (const auto& row : fallbackRows) {
            if (fallbackRowsPrinted >= 8) break;
            traceFmt("gpu: entity tint fallback-key key=%s instances=%zu",
              row.second.c_str(), row.first);
            ++fallbackRowsPrinted;
          }
        }
      }
}

CaptureReportResult reportCapture(CapturePlan& plan) {
  auto& renderer = plan.renderer;
  auto& captureArmed = plan.captureArmed;
  const auto& captureRequested = plan.captureRequested;
  auto& captureSequenceFailed = plan.captureSequenceFailed;
  const auto& captureSequenceDir = plan.captureSequenceDir;
  auto& captureSequenceIndex = plan.captureSequenceIndex;
  const auto& captureSequenceCount = plan.captureSequenceCount;
  const auto& captureSequenceStartTick = plan.captureSequenceStartTick;
  auto& captureTick = plan.captureTick;
  const auto& renderedFrames = plan.renderedFrames;
  const auto& readings = plan.readings;
      if (captureRequested && g_renderer) {
        // The RESOLVER's union is printed on the same line as the RENDERER's
        // region, and that is not decoration: the startup publish happens before
        // the capture-time re-resolution (hudApplyRects above), so a window whose
        // client size settled after startup would make a startup union and a
        // capture region differ for a reason that is not a defect. Two numbers
        // that describe the same bitmap can be compared; two that describe
        // different ones cannot, and the gate's cross-check depends on it.
        const auto hudUnion = g_hud.unionRect();
        traceFmt("hud: draw drawn=%zu rects=%zu ordinal=%zu scissor=%d"
          " region=%d,%d,%d,%d union=%d,%d,%d,%d",
          g_renderer->hudDrawnRects(), g_renderer->hudRectCount(),
          g_renderer->hudPassOrdinal(), g_renderer->hudScissorApplied() ? 1 : 0,
          g_renderer->hudLastRegion().x, g_renderer->hudLastRegion().y,
          g_renderer->hudLastRegion().w, g_renderer->hudLastRegion().h,
          hudUnion.x, hudUnion.y, hudUnion.w, hudUnion.h);
        // T67: the text readings, on the same captured frame as the pixels.
        traceFmt("hudtext: primitives=%zu drawn=%zu textQuads=%zu glyphs=%zu unmapped=%zu"
          " region=%d,%d,%d,%d passOrdinal=%zu",
          g_renderer->hudPrimitiveCount(), g_renderer->hudDrawnPrimitives(),
          g_renderer->hudTextQuads(), g_renderer->hudGlyphCount(),
          g_renderer->hudUnmappedGlyphs(),
          g_renderer->hudLastRegion().x, g_renderer->hudLastRegion().y,
          g_renderer->hudLastRegion().w, g_renderer->hudLastRegion().h,
          g_renderer->hudPassOrdinal());
      }
      if (captureRequested) readings.viewModel();
      // T21: the face trace is taken on the same frame, after the draw. Its
      // screen points are pixels of the bitmap the capture just wrote.
      if (captureRequested) readings.worldFaces();
      // N05 step 3: the clip-space capture and its control, on the same frame as
      // the bitmap. Emitted beside the face trace because the two are one
      // instrument: the face trace predicts a screen point from the matrix, this
      // reads what the GPU produced with that matrix.
      if (captureRequested) readings.worldClipCapture(renderedFrames);
      // T26: the same frame, the other question. Emitted after the capture so
      // `frameDepth` is the depth buffer of the frame on disk.
      if (captureRequested) readings.worldHoles();
      traceFmt("draw: end frames=%llu pending=%d", static_cast<unsigned long long>(renderedFrames),
        renderer.frameCapturePending() ? 1 : 0);
      // N27: the renderer writes a requested frame on the FOLLOWING draw, so the
      // next tick is armed only once the pending one has landed -- arming earlier
      // would overwrite the request. The hold at the top of the loop then pins the
      // cursor onto the armed tick, which is what makes the sequence consecutive
      // regardless of how many ticks a loaded machine draws per frame.
      if (!captureSequenceDir.empty() && !captureArmed && g_renderer
          && !captureSequenceFailed && captureSequenceIndex < captureSequenceCount
          && !renderer.frameCapturePending()) {
        if (captureSequenceIndex > 0 && !renderer.lastFrameCaptureSucceeded()) {
          // A missing frame in the middle is a failed sequence, not a gap: the
          // encoder downstream would silently repeat or drop a tick.
          captureSequenceFailed = true;
          traceFmt("capture: sequence failed index=%lld",
            static_cast<long long>(captureSequenceIndex - 1));
          return {CaptureOutcome::Exit, 16};
        }
        captureTick = captureSequenceStartTick + captureSequenceIndex;
        captureArmed = true;
      }
      if (captureRequested && !renderer.frameCapturePending()) {
        if (!captureSequenceDir.empty()) {
          traceFmt("capture: sequence done written=%lld count=%lld ok=%d",
            static_cast<long long>(captureSequenceIndex),
            static_cast<long long>(captureSequenceCount),
            renderer.lastFrameCaptureSucceeded() ? 1 : 0);
        }
        // T61.1 review 2, P1: an id frame whose bodies could not all be named is
        // not a reading, so it leaves through its own code instead of 0 or 16.
        // 17 is unused: 0 success, 2/3/4 device loss, 13 argument refusals,
        // 16 capture failed.
        // A depth plane that was asked for and not written is a failed capture:
        // the caller reads a PGM next, and a missing file must not exit 0.
        return {CaptureOutcome::Exit, captureExitCode(plan)};
      }
  return {};
}

int captureExitCode(const CapturePlan& plan) {
  const auto& renderer = plan.renderer;
  const auto& captureDepthPath = plan.captureDepthPath;
  const auto& capturePassDepthPrefix = plan.capturePassDepthPrefix;
  const auto& captureRangeDepthPrefix = plan.captureRangeDepthPrefix;
  const bool depthFailed = !captureDepthPath.empty() && !renderer.lastDepthCaptureSucceeded();
  const bool passDepthFailed = !capturePassDepthPrefix.empty()
    && (renderer.passDepthWritten() == 0 || !renderer.lastPassDepthSucceeded());
  const bool rangeDepthFailed = !captureRangeDepthPrefix.empty()
    && (renderer.rangeDepthWritten() == 0 || !renderer.lastRangeDepthSucceeded());
  return plan.entityIdOverflow ? 17
    : ((renderer.lastFrameCaptureSucceeded() && !depthFailed && !passDepthFailed
        && !rangeDepthFailed) ? 0 : 16);
}

}  // namespace tf2::native::main_internal
