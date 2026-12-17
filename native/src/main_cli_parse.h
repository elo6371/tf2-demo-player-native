// Modularized from main.cpp: CLI argument parsing loop
  if (arguments) {
    for (int i = 1; i < argumentCount; ++i) {
      if (parseFeatureArgument(i)) continue;
      // D-23: flags that need no value and no ordering are consumed here, before the
      // ladder, because the ladder below already sits at MSVC's block-nesting limit
      // (C1061). Moving them out changes no behaviour: each one only set a flag, and
      // none of them reads another argument.
      if (wcscmp(arguments[i], L"--capture-warp") == 0) { captureWarp = true; continue; }
      if (wcscmp(arguments[i], L"--hidden-window") == 0) { hiddenWindow = true; continue; }
      if (wcscmp(arguments[i], L"--tick-audit") == 0) { demoTickAuditRequested = true; continue; }
      if (wcscmp(arguments[i], L"--analysis-scan") == 0) { analysisScanRequested = true; continue; }
      if (wcscmp(arguments[i], L"--player-air-animation") == 0) { captureAirAnimation = true; continue; }
      if (wcscmp(arguments[i], L"--launcher-import") == 0) { launcherImport = true; continue; }
      // D84-1: no value. Emit one digest line per drawn animated instance on the
      // capture frame only; default off so no trace line moves.
      if (wcscmp(arguments[i], L"--trace-instance-digest") == 0) { traceInstanceDigest = true; continue; }
      // D84-3/X1: no value. Replace every drawn body's animation cycle with the
      // tick-pure phase; default off so no cycle and no pixel moves.
      if (wcscmp(arguments[i], L"--tick-phase-pure") == 0) { tickPhasePure = true; continue; }
      // I3b: --results-select <index> acts as if the user clicked that row on the
      // analysis screen. A row index nobody can click is answered in the trace
      // ("refused"), not silently ignored, so a typo cannot look like a no-op.
      if (wcscmp(arguments[i], L"--results-select") == 0) {
        if (i + 1 < argumentCount) resultsSelectCli = static_cast<int>(wcstol(arguments[++i], nullptr, 10));
        continue;
      }
      // P0 (2026-12-05): the grenade launcher's procedural drum, A/B control.
      // Consumed here for the same reason D-23 hoisted the flags above: the ladder
      // is already at MSVC's block-nesting limit (C1061) and one more link in it
      // stops the whole translation unit compiling. Taking its value from the next
      // argument means it advances `i` itself, which is why it is a block and not
      // a one-liner like its neighbours above.
      //
      // `on` and `off` and nothing else, and a missing or mistyped value is a
      // refusal: a switch that accepts a typo silently runs the default, and the
      // gate then compares a frame against itself.
      if (wcscmp(arguments[i], L"--viewmodel-barrel") == 0) {
        if (i + 1 < argumentCount && wcscmp(arguments[i + 1], L"on") == 0) {
          ++i;
          viewModelBarrelEnabled = true;
        } else if (i + 1 < argumentCount && wcscmp(arguments[i + 1], L"off") == 0) {
          ++i;
          viewModelBarrelEnabled = false;
        } else {
          viewModelArgumentRejected = true;
        }
        continue;
      }
      // I3c: --ui-list-click <index> drives the MOUSE path -- select that row in the
      // list control and post the notification a double-click sends. --results-select
      // skips the control entirely, so without this a scripted run could not tell a
      // working handler from one that was never reached.
      if (wcscmp(arguments[i], L"--ui-list-click") == 0) {
        if (i + 1 < argumentCount) g_uiListClickCli = static_cast<int>(wcstol(arguments[++i], nullptr, 10));
        continue;
      }
      if (wcscmp(arguments[i], L"--audio-disabled") == 0) {
        audioDisabled = true;
        g_d2dRelaunchAudioDisabled = true;
        continue;
      }
      // GATE-T62-2 R1 (2026-11-26): chase camera switches are consumed here,
      // before the else-if ladder. The ladder already sits at MSVC's block-nesting
      // limit (C1061; same reason as the D-23 flags above), so the two switches
      // cannot be two more `else if` branches. Behaviour is unchanged.
      if (wcscmp(arguments[i], L"--chase-camera") == 0) {
        g_chaseCamera = true;
        continue;
      }
      if (wcscmp(arguments[i], L"--chase-camera-distance") == 0) {
        if (i + 1 >= argumentCount) {
          g_chaseCameraDistanceRejected = true;
          continue;
        }
        // Test-only (GATE-T62-2 N2): min = max = this value. Values outside
        // (0, 512] are refused, never silently clamped.
        const double overrideValue = _wtof(arguments[++i]);
        if (std::isfinite(overrideValue) && overrideValue > 0.0
            && overrideValue <= 512.0) {
          g_chaseCameraDistanceOverride = static_cast<float>(overrideValue);
        }
        continue;
      }
      // N21(a2): --audio-spatial takes a word. A bare switch or an unknown one
      // is refused below rather than read as the default, because the point of
      // the switch is to A/B two models and "the flag did nothing" must not be
      // indistinguishable from "this build only has one model".
      if (wcscmp(arguments[i], L"--audio-spatial") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* spatialMode = arguments[++i];
          if (wcscmp(spatialMode, L"linear") == 0) audioSpatialReference = false;
          else if (wcscmp(spatialMode, L"reference") == 0) audioSpatialReference = true;
          else audioSpatialRejected = true;
        } else {
          audioSpatialRejected = true;
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--start-paused") == 0) { startPaused = true; continue; }
      if (wcscmp(arguments[i], L"--camera-interp") == 0) {
        const std::wstring value = i + 1 < argumentCount ? arguments[i + 1] : L"";
        if (value == L"on" || value == L"off") {
          cameraInterpOverride = value == L"on";
          ++i;
        } else {
          cameraInterpRejected = true;
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--vsync") == 0) { persistent.render.vsync = true; continue; }
      if (wcscmp(arguments[i], L"--no-vsync") == 0) { persistent.render.vsync = false; continue; }
      // I5: consumed before the ladder for the C1061 reason above -- it only sets a
      // flag and reads no argument.
      if (wcscmp(arguments[i], L"--world-sky-3d-fog") == 0) { worldSky3dFogGiven = true; continue; }
      // T105: --window-size is honoured before this loop runs -- it is pre-scanned
      // above CreateWindowExW (main.cpp:3169-3197) because the window has to exist
      // with that rect, and a WxH that will not parse or is out of range has
      // already returned 13 there. The loop must still CLAIM the switch and eat
      // its value: the unknown-switch rule after this loop refuses every `--`
      // argument nobody parsed, and a switch the product actually honours must
      // not be counted among them. Without this claim the merged tree refused a
      // run whose window had already been created with the requested size
      // (`args: refused switch count=1 first=--window-size`, exit 13), which is
      // why map-overview-check.sh went red there and green before the merge.
      // A dangling `--window-size` with no value is deliberately left unclaimed:
      // that run pinned nothing, so its command line really was not understood.
      if (wcscmp(arguments[i], L"--window-size") == 0 && i + 1 < argumentCount) { ++i; continue; }
      // T101: the fog switches, in the same pre-ladder block and for the same
      // reason -- each one only sets a local. Two of them take a value, which the
      // note above did not anticipate; they are consumed here rather than in the
      // ladder because the ladder is where the next reader will be editing, and
      // a flag that is not consumed anywhere is an unrecognised argument (pushed
      // at main.cpp:3133, refused by --strict-args at main.cpp:3173).
      if (wcscmp(arguments[i], L"--world-fog") == 0) { worldFogGiven = true; continue; }
      if (wcscmp(arguments[i], L"--world-fov") == 0) {
        // C2 (2026-11-18): the world projection had no CLI entry -- only
        // settings.ini's [renderer] worldFov. It lives on this ladder rather than
        // in the else-if chain below because that chain is already at the
        // compiler's block-nesting limit (C1061), and because an explicit
        // override of one stored number is exactly what the ladder is for.
        if (i + 1 < argumentCount) {
          wchar_t* end = nullptr;
          const double parsed = std::wcstod(arguments[++i], &end);
          // Same rule as --viewmodel-fov: a non-numeric or non-finite FOV is
          // refused rather than silently becoming the stored value, so "the gate
          // asked for 100" and "the gate asked for nothing" cannot read the same.
          if (end && *end == L'\0' && std::isfinite(parsed)) {
            worldFovCli = static_cast<float>(parsed);
            worldFovGiven = true;
          } else {
            worldFovArgumentRejected = true;
          }
        } else {
          worldFovArgumentRejected = true;
        }
        continue;
      }

      // N21: --world-lights on|off. A ladder arm rather than an else-if arm for
      // the reason the FOV block above states: the else-if chain is already at
      // the compiler's nesting limit (C1061). The tail of the run prints
      // `lights: requested=... source=bsp`, and every capture states
      // `capture: lights enabled=...`, so the two claims -- what was asked for
      // and what the shader read -- travel with the frame.
      if (wcscmp(arguments[i], L"--world-lights") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0) {
            worldLightsRequested = true;
            worldLightsGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            worldLightsRequested = false;
            worldLightsGiven = true;
            ++i;
          } else {
            worldLightsArgumentRejected = true;
          }
        } else {
          worldLightsArgumentRejected = true;
        }
        continue;
      }

      // T105: --world-sky-3d on|off. A ladder arm for the reason the block above
      // states (C1061). Off is the default because every pinned capture was
      // taken without the pass: the switch that adds a draw must not be able to
      // change a frame that did not ask for it.
      // DB-2: --world-dynamic-brush on|off. A ladder arm for the reason the
      // switches around it are (C1061). The value is passed to BspParser::parse
      // and decides whether the moving models leave the static buffer at all;
      // with off the parse follows the pre-DB-2 path branch for branch.
      if (wcscmp(arguments[i], L"--world-dynamic-brush") == 0) {
        worldDynamicBrushGiven = true;
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0) {
            worldDynamicBrushRequested = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            worldDynamicBrushRequested = false;
            ++i;
          } else {
            worldDynamicBrushArgumentRejected = true;
          }
        } else {
          worldDynamicBrushArgumentRejected = true;
        }
        continue;
      }


      if (wcscmp(arguments[i], L"--world-sky-3d") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0) {
            worldSky3dRequested = true;
            worldSky3dGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            worldSky3dRequested = false;
            worldSky3dGiven = true;
            ++i;
          } else {
            worldSky3dArgumentRejected = true;
          }
        } else {
          worldSky3dArgumentRejected = true;
        }
        continue;
      }

      // CA-04 (task-25): --vm-fov-source on|off. A ladder arm for the reason the
      // block above states (C1061). On reinterprets --viewmodel-fov / the stored
      // value as the [S] demo HORIZONTAL 4:3 angle ([S]
      // game/client/tf/clientmode_tf.cpp:622 viewmodel_fov_demo = "54") and
      // converts it to the vertical angle exactly once ([S]
      // game/client/view.cpp:1127 aspectRatio = ... * 0.75f, :1136
      // ScaleFOVByWidthRatio); off keeps the historical vertical reading, so a
      // frame that did not ask for the switch is unchanged.
      if (wcscmp(arguments[i], L"--vm-fov-source") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0) {
            viewModelSourceFovRequested = true;
            viewModelSourceFovGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            viewModelSourceFovRequested = false;
            viewModelSourceFovGiven = true;
            ++i;
          } else {
            viewModelSourceFovArgumentRejected = true;
          }
        } else {
          viewModelSourceFovArgumentRejected = true;
        }
        continue;
      }

      // N18 (task-25): --vm-unified-projection on|off. A ladder arm for the same
      // reason. On makes the arms pass and the weapon-body pass build their
      // projection from ONE near/far pair (the union of both bounding spheres),
      // so the two passes write depth with the same function instead of two
      // different ones; off keeps the historical split pair.
      if (wcscmp(arguments[i], L"--vm-unified-projection") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0) {
            viewModelUnifiedProjectionRequested = true;
            viewModelUnifiedProjectionGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            viewModelUnifiedProjectionRequested = false;
            viewModelUnifiedProjectionGiven = true;
            ++i;
          } else {
            viewModelUnifiedProjectionArgumentRejected = true;
          }
        } else {
          viewModelUnifiedProjectionArgumentRejected = true;
        }
        continue;
      }

      // T105: --lighting off|basic. The model/prop lighting arm: an ambient
      // cube plus a Half-Lambert sun on entity and prop instances and on the
      // viewmodel, instead of the hardcoded direction those three pixel
      // shaders have always carried. A ladder arm for the reason the switches
      // above are: the else-if chain is at the compiler's nesting limit.
      //
      // Capture runs default to off. Interactive playback defaults to basic.
      if (wcscmp(arguments[i], L"--lighting") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"basic") == 0) {
            modelLightingRequested = true;
            modelLightingGiven = true;
            ++i;
          } else if (wcscmp(value, L"leaf") == 0) {
            // Half B: basic PLUS the per-leaf ambient override. Both flags on
            // purpose -- see the declaration comment above and the apply block
            // below for why this is not a third alternative to basic.
            modelLightingRequested = true;
            modelLightingLeafRequested = true;
            modelLightingGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            modelLightingRequested = false;
            modelLightingGiven = true;
            ++i;
          } else {
            modelLightingArgumentRejected = true;
          }
        } else {
          modelLightingArgumentRejected = true;
        }
        continue;
      }

      // T105: --lighting-trace. Writes each entity/prop instance's world-space
      // normal out as colour instead of shading it.
      if (wcscmp(arguments[i], L"--lighting-trace") == 0) {
        modelLightingTrace = true;
        continue;
      }

      // task-41/A16: --cosmetics on|basic|off. A ladder arm for the reason the
      // blocks above state: the else-if chain is at the compiler nesting limit
      // (C1061). `on` is an alias of the historical `basic`; both draw the
      // wearables, and the two spellings stay accepted so existing gates and
      // scripts keep working unchanged.
      //
      // A value is REQUIRED and an unreadable one is REFUSED, not defaulted. A
      // silent fallback would make a mistyped `--cosmetics basik` measure a
      // default instead of the arm the caller asked for, and an on/off
      // comparison would then compare nothing.
      if (wcscmp(arguments[i], L"--cosmetics") == 0) {
        if (i + 1 < argumentCount) {
          const wchar_t* value = arguments[i + 1];
          if (wcscmp(value, L"on") == 0 || wcscmp(value, L"basic") == 0) {
            tf2::native::main_internal::g_cliCosmetics = true;
            cosmeticsCliGiven = true;
            ++i;
          } else if (wcscmp(value, L"off") == 0) {
            tf2::native::main_internal::g_cliCosmetics = false;
            cosmeticsCliGiven = true;
            ++i;
          } else {
            cosmeticsArgumentRejected = true;
          }
        } else {
          cosmeticsArgumentRejected = true;
        }
        continue;
      }

      // N18 P2: --viewmodel-weapon-attach attachment|bone. A ladder arm rather
      // than an else-if arm for the reason the blocks above state: that chain is
      // already at the compiler nesting limit (C1061). This flag reads at most
      // one following argument and only sets a local, which is what the ladder
      // is for. It was tried in the chain first and main.cpp:4552 refused it.
      //
      // An unknown value is a refused argument, not a silent fallback.
      // attachment is the default AND the A/B baseline this round compares
      // against, so a run whose bone spelling fell back to attachment would make
      // the two frames identical and a 0 px difference read as a pass.
      if (wcscmp(arguments[i], L"--viewmodel-weapon-attach") == 0 && i + 1 < argumentCount) {
        const wchar_t* attachValue = arguments[++i];
        if (wcscmp(attachValue, L"attachment") == 0) {
          viewModelWeaponAttachMode = ViewModelWeaponAttachMode::Attachment;
        } else if (wcscmp(attachValue, L"bone") == 0) {
          viewModelWeaponAttachMode = ViewModelWeaponAttachMode::Bone;
        } else {
          viewModelArgumentRejected = true;
        }
        continue;
      }
      // The plan writes the flag with =, and a gate may copy that spelling; the
      // prefix compare makes both spellings one switch instead of two names.
      if (std::wstring(arguments[i]).compare(0, 26, L"--viewmodel-weapon-attach=") == 0) {
        const wchar_t* attachValue = arguments[i] + 26;
        if (wcscmp(attachValue, L"attachment") == 0) {
          viewModelWeaponAttachMode = ViewModelWeaponAttachMode::Attachment;
        } else if (wcscmp(attachValue, L"bone") == 0) {
          viewModelWeaponAttachMode = ViewModelWeaponAttachMode::Bone;
        } else {
          viewModelArgumentRejected = true;
        }
        continue;
      }
      // A bare switch pins nothing and must be refused rather than eaten: the
      // unknown-switch rule after the loop would otherwise report a command line
      // the product half-understood.
      if (wcscmp(arguments[i], L"--viewmodel-weapon-attach") == 0) {
        viewModelArgumentRejected = true;
        continue;
      }

      if (wcscmp(arguments[i], L"--world-atlas-no-translucent-rescue") == 0) {
        worldAtlasTranslucentRescue = false; continue;
      }
      if (wcscmp(arguments[i], L"--fog-start") == 0 && i + 1 < argumentCount) {
        worldFogStartOverride = static_cast<float>(_wtof(arguments[++i]));
        worldFogStartGiven = true;
        continue;
      }
      if (wcscmp(arguments[i], L"--fog-end") == 0 && i + 1 < argumentCount) {
        worldFogEndOverride = static_cast<float>(_wtof(arguments[++i]));
        worldFogEndGiven = true;
        continue;
      }
      // U4 step 2b: the two-pane switches. --pane1-orbit takes the three numbers
      // orbitCamera/zoomCamera would have produced (yaw, pitch, distance) and
      // writes them into pane 1's camera only; pane 0 keeps taking its camera from
      // the existing observer/orbit path. Without --pane1-orbit the two panes show
      // the same camera, which is the control frame for "the panes are
      // independent": the two halves must then be the same picture.
      // g_paneSplit is the file-scope switch the window procedure and the tick block
      // read, and it is latched HERE rather than after the parse loop: a command
      // line is read left to right, so --pane-split --pane-cycle has to cycle pane 0
      // (no split yet) and --pane-split first has to be visible to everything that
      // follows it. Leaving the latch to the end of the loop is what made a
      // --pane-activate trace say split=0 on a run that was split.
      if (wcscmp(arguments[i], L"--pane-split") == 0) { g_paneSplit = true; continue; }
      // N16 (2026-11-23): --pane-split says there ARE two panes; --pane-layout says
      // how they share the client. Inset is picture in picture: pane 0 keeps the
      // whole client and pane 1 is a smaller rectangle in the bottom-right corner.
      // Parsed in command-line order like the switch above, so a run that puts
      // --pane-layout before --pane-split still gets its layout, and the trace says
      // whether the split was already in effect when the flag was read.
      if (wcscmp(arguments[i], L"--pane-layout") == 0 && i + 1 < argumentCount) {
        const wchar_t* layoutArg = arguments[++i];
        char layoutNameUtf8[16]{};
        WideCharToMultiByte(CP_UTF8, 0, layoutArg, -1, layoutNameUtf8,
          static_cast<int>(std::size(layoutNameUtf8)) - 1, nullptr, nullptr);
        std::string appliedLayout;
        if (!tf2::native::main_internal::setPaneLayoutNamed(layoutNameUtf8, "cli", &appliedLayout)) {
          traceFmt("paneLayout: layout rejected=%s", layoutNameUtf8);
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--pane1-orbit") == 0 && i + 3 < argumentCount) {
        const float pane1Yaw = static_cast<float>(_wtof(arguments[++i]));
        const float pane1Pitch = static_cast<float>(_wtof(arguments[++i]));
        const float pane1Distance = static_cast<float>(_wtof(arguments[++i]));
        renderer.setPaneCameraOrbit(1u, pane1Yaw, pane1Pitch, pane1Distance);
        continue;
      }
      // U4 step 3: the interaction switches. --pane-click runs the SAME hit test
      // the window procedure runs (paneForClientX) on the client width the caller
      // states, so a command line proves which pane a given x selects without a
      // synthetic mouse message; --pane-activate sets the selection directly for
      // runs that only need the input routed. Both are inert without --pane-split,
      // exactly like the mouse path.
      if (wcscmp(arguments[i], L"--pane-activate") == 0 && i + 1 < argumentCount) {
        const long pane = std::wcstol(arguments[++i], nullptr, 10);
        if (pane >= 0 && pane < static_cast<long>(tf2::native::kPaneMaxPanes)) {
          g_activePane = static_cast<std::uint32_t>(pane);
          traceFmt("paneActivate: pane=%ld active=%u source=cli split=%d", pane,
            g_activePane, g_paneSplit ? 1 : 0);
        } else {
          traceFmt("pane: activate rejected=%ld", pane);
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--pane-click") == 0 && i + 2 < argumentCount) {
        const long clickX = std::wcstol(arguments[++i], nullptr, 10);
        const long clickWidth = std::wcstol(arguments[++i], nullptr, 10);
        const int hit = tf2::native::paneForClientX(static_cast<int>(clickX),
          static_cast<int>(clickWidth), tf2::native::kPaneMaxPanes);
        if (hit >= 0) {
          g_activePane = static_cast<std::uint32_t>(hit);
          traceFmt("paneActivate: pane=%d x=%ld width=%ld active=%u source=click", hit,
            clickX, clickWidth, g_activePane);
        } else {
          traceFmt("pane: click rejected x=%ld width=%ld", clickX, clickWidth);
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--pane-cycle") == 0) {
        // Exactly the edge the SPACE arm dispatches, so the CLI cannot take a
        // different path through the interaction than a key press does.
        const bool moved =
          cycleActivePaneCameraMode(static_cast<std::uint32_t>(GetTickCount64()));
        traceFmt("paneCycle: active=%u moved=%d mode0=%s mode1=%s source=cli", g_activePane,
          moved ? 1 : 0, tf2::native::cameraModeName(g_cameraMode.mode()),
          tf2::native::cameraModeName(g_pane1CameraMode.mode()));
        continue;
      }
      if (wcscmp(arguments[i], L"--pane-mode") == 0 && i + 2 < argumentCount) {
        const long pane = std::wcstol(arguments[++i], nullptr, 10);
        tf2::native::CameraMode paneMode = tf2::native::CameraMode::FirstPerson;
        const bool known = paneCameraModeFromName(arguments[++i], paneMode);
        if (known && pane >= 0 && pane < static_cast<long>(tf2::native::kPaneMaxPanes)) {
          if (pane == 0) {
            primaryPaneThirdRequested = paneMode == tf2::native::CameraMode::ThirdPerson;
            g_cameraMode.setMode(paneMode);
            g_lastAppliedCameraMode = paneMode;
          } else {
            g_pane1CameraMode.setMode(paneMode);
          }
          traceFmt("paneMode: pane=%ld mode=%s source=cli", pane,
            tf2::native::cameraModeName(paneMode));
        } else {
          traceFmt("pane: mode rejected pane=%ld", pane);
        }
        continue;
      }
      if (wcscmp(arguments[i], L"--pane-follow") == 0 && i + 2 < argumentCount) {
        const long pane = std::wcstol(arguments[++i], nullptr, 10);
        wchar_t* paneFollowEnd = nullptr;
        const long paneEntity = std::wcstol(arguments[++i], &paneFollowEnd, 10);
        if (paneFollowEnd != nullptr && *paneFollowEnd == L'\0' && paneEntity >= 0
            && paneEntity <= 2047 && pane >= 0
            && pane < static_cast<long>(tf2::native::kPaneMaxPanes)) {
          if (pane == 0) {
            followQueuePush(tf2::native::FollowAction::Select,
              static_cast<std::int32_t>(paneEntity), static_cast<std::int32_t>(pane));
          } else {
            g_pane1PendingPick = static_cast<std::int32_t>(paneEntity);
            g_pane1Target = g_pane1PendingPick;
            g_pane1FollowPinned = true;
          }
          traceFmt("paneFollow: pane=%ld entity=%ld source=cli", pane, paneEntity);
        } else {
          traceFmt("pane: follow rejected pane=%ld", pane);
        }
        continue;
      }
      // The hermeticity pair is taken by the pre-scan at main.cpp:1898-1920, which has
      // to run before the settings are loaded; the loop consumes it here as a KNOWN
      // flag. Without this the D-23 counter would report the flags every gate passes
      // as unrecognised, i.e. the gate's own hermeticity would look like a product bug.
      if (wcscmp(arguments[i], L"--settings-file") == 0
          || wcscmp(arguments[i], L"--ui-settings-file") == 0) {
        if (i + 1 < argumentCount) ++i;  // the value, already read by the pre-scan
        continue;
      }
      // F0-c: the fault plan is armed here rather than in the ladder for the same
      // reason as the flags above -- it sets state and reads one argument, and a
      // flag consumed by neither loop is an unrecognised argument. On a product
      // run this is how a create site in the entity/overlay paths -- which need a
      // real demo and a real world -- is made to fail on demand.
      if (wcscmp(arguments[i], L"--renderer-fault") == 0) {
        if (i + 1 < argumentCount) renderer.setResourceFaultPlan(narrowAscii(arguments[++i]));
        continue;
      }
      // --strict-args changes nothing by itself; it only decides what happens to the
      // arguments this loop would otherwise ignore (see the block after the loop).
      if (wcscmp(arguments[i], L"--strict-args") == 0) { strictArguments = true; continue; }
      // N13 step 1: the two --follow-* flags are consumed here, outside the ladder,
      // so the ladder keeps the exact nesting depth it had before this step.
      if (followConsumeArgument(arguments, argumentCount, i)) continue;
      // Owner 2026-11-26 19:45: the two texture knobs are consumed here, before the
      // ladder, for the same reason the --follow-* flags are: the else-if chain is at
      // MSVC's block-depth limit (C1061, see the note at the strict-args refusal).
      // The mip bias clamps to its field range; the atlas extent accepts only the two
      // values the renderer has been reasoned about (see the note in that arm). A
      // missing or unparsable value is a named, fatal refusal like every other value
      // this product takes.
      if (wcscmp(arguments[i], L"--texture-mip-bias") == 0) {
        if (i + 1 >= argumentCount) {
          OutputDebugStringW(L"TF2 Demo Player: --texture-mip-bias needs a value\n");
          return 13;
        }
        const wchar_t* text = arguments[++i];
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(text, &end, 10);
        if (end == text || *end != L'\0') {
          OutputDebugStringW((L"TF2 Demo Player: --texture-mip-bias needs an integer, got '"
            + std::wstring(text) + L"'\n").c_str());
          return 13;
        }
        textureMipBiasGiven = true;
        textureMipBiasValue = parsed < -2 ? -2 : (parsed > 4 ? 4 : static_cast<int>(parsed));
        continue;
      }
      if (wcscmp(arguments[i], L"--texture-atlas-max") == 0) {
        if (i + 1 >= argumentCount) {
          OutputDebugStringW(L"TF2 Demo Player: --texture-atlas-max needs 512 or 1024\n");
          return 13;
        }
        const wchar_t* text = arguments[++i];
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(text, &end, 10);
        if (end == text || *end != L'\0') {
          OutputDebugStringW((L"TF2 Demo Player: --texture-atlas-max needs an integer, got '"
            + std::wstring(text) + L"'\n").c_str());
          return 13;
        }
        // Owner 2026-11-26 20:15 (lead): only 512 and 1024 are accepted. 2048 is not
        // one of them: a 2050-texel plan tile puts the 8-column atlas at 16400 wide,
        // past D3D11's 16384 limit, so the device answers E_INVALIDARG -- which the
        // out-of-memory fallback does not answer. Refusing the value up front, by
        // name, is better than accepting it and failing later under another one.
        if (parsed != 512 && parsed != 1024) {
          OutputDebugStringW((L"TF2 Demo Player: --texture-atlas-max accepts 512 or 1024, got '"
            + std::wstring(text) + L"'\n").c_str());
          return 13;
        }
        textureAtlasMaxGiven = true;
        textureAtlasMaxValue = static_cast<int>(parsed);
        continue;
      }
      if (wcscmp(arguments[i], L"--texture-budget-mib") == 0) {
        if (i + 1 >= argumentCount) {
          OutputDebugStringW(L"TF2 Demo Player: --texture-budget-mib needs a value\n");
          return 13;
        }
        const wchar_t* text = arguments[++i];
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(text, &end, 10);
        if (end == text || *end != L'\0') {
          OutputDebugStringW((L"TF2 Demo Player: --texture-budget-mib needs an integer, got '"
            + std::wstring(text) + L"'\n").c_str());
          return 13;
        }
        // D-33b: the accepted range is the one the planner can price without
        // arithmetic that would overflow or that spends more than the machine has.
        // 64 MiB is below one 1024 tile's six layers; 64 GiB is past every card
        // this product runs on. Both ends refuse by name instead of clamping a
        // request the caller can see was not honoured.
        if (parsed < 64 || parsed > 65536) {
          OutputDebugStringW((L"TF2 Demo Player: --texture-budget-mib accepts 64..65536 MiB, got '"
            + std::wstring(text) + L"'\n").c_str());
          return 13;
        }
        textureBudgetMibGiven = true;
        textureBudgetMibValue = static_cast<int>(parsed);
        continue;
      }
      if (wcscmp(arguments[i], L"--quality") == 0 && i + 1 < argumentCount) {
        legacyQualityGiven = true;
        if (wcscmp(arguments[++i], L"standard") == 0) {
          persistent.render = tf2::native::RenderSettings::fromPreset(
            tf2::native::QualityPreset::Standard);
        } else if (wcscmp(arguments[i], L"low-memory") == 0) {
          persistent.render = tf2::native::RenderSettings::fromPreset(
            tf2::native::QualityPreset::LowMemory);
        } else if (wcscmp(arguments[i], L"performance") == 0) {
          persistent.render = tf2::native::RenderSettings::fromPreset(
            tf2::native::QualityPreset::Performance);
        }
      } else if (wcscmp(arguments[i], L"--no-projectile-trajectory") == 0) {
        persistent.render.projectileTrajectory = false;
      } else if (wcscmp(arguments[i], L"--world-env-force") == 0) {
        forceWorldEnv = true;
      } else if (wcscmp(arguments[i], L"--world-sky") == 0) {
        worldSkyRequested = true; worldSkyGiven = true;
      } else if (wcscmp(arguments[i], L"--no-world-sky") == 0) {
        worldSkyRequested = false; worldSkyGiven = true;
      } else if (wcscmp(arguments[i], L"--world-vis-clip") == 0) {
        worldVisClipRequested = true; worldVisClipGiven = true;
      } else if (wcscmp(arguments[i], L"--debug-camera") == 0 && i + 5 < argumentCount) {
        // T10 diagnostic: a fixed camera in MAP coordinates, north-up. Freezes
        // the per-frame camera so a frame can be compared across builds without
        // the observer view moving underneath it.
        g_debugCamera = true;
        g_debugCameraEye[0] = static_cast<float>(_wtof(arguments[++i]));
        g_debugCameraEye[1] = static_cast<float>(_wtof(arguments[++i]));
        g_debugCameraEye[2] = static_cast<float>(_wtof(arguments[++i]));
        g_debugCameraPitch = static_cast<float>(_wtof(arguments[++i]));
        g_debugCameraYaw = static_cast<float>(_wtof(arguments[++i]));
      } else if (wcscmp(arguments[i], L"--no-world-vis-clip") == 0) {
        worldVisClipRequested = false; worldVisClipGiven = true;
      } else if (wcscmp(arguments[i], L"--world-cull") == 0) {
        worldCullRequested = true; worldCullGiven = true;
      } else if (wcscmp(arguments[i], L"--no-world-cull") == 0
                 || wcscmp(arguments[i], L"--world-no-alpha-test") == 0
                 || wcscmp(arguments[i], L"--world-show-own-body") == 0) {
        if (wcscmp(arguments[i], L"--world-no-alpha-test") == 0) {
          worldAlphaTestRequested = false; worldAlphaTestGiven = true;
        } else if (wcscmp(arguments[i], L"--world-show-own-body") == 0) {
          g_worldShowOwnBody = true;
        } else {
          worldCullRequested = false; worldCullGiven = true;
        }
      } else if (wcscmp(arguments[i], L"--world-refused-mask") == 0) {
        ++worldRefusedMaskGiven; worldRefusedMask = 1;
      } else if (wcscmp(arguments[i], L"--world-flat") == 0) {
        ++worldDebugViewGiven; worldDebugView = 1;
      } else if (wcscmp(arguments[i], L"--world-depth") == 0) {
        ++worldDebugViewGiven; worldDebugView = 2;
      } else if (wcscmp(arguments[i], L"--world-albedo") == 0) {
        // T21: the material path's own output, before any lighting. A capture
        // in this view is what a face trace can be compared against pixel for
        // pixel; the textured frame cannot, because its pixels are albedo
        // times a lightmap.
        ++worldDebugViewGiven; worldDebugView = 3;
      } else if (wcscmp(arguments[i], L"--world-face-id") == 0) {
        // T26: the face index as colour. It is the rasterizer's answer to
        // "which face owns this pixel", which is the independent check of the
        // CPU point oracle the empty-pixel trace uses.
        ++worldDebugViewGiven; worldDebugView = 4;
      } else if (wcscmp(arguments[i], L"--world-texel") == 0) {
        // T61: the raw t0 sample for each pixel, with no blend, lightmap or
        // lighting. A body that comes out black in the albedo view can then be
        // split into "the sheet is black there" and "the sheet is not what the
        // pass bound".
        ++worldDebugViewGiven; worldDebugView = 5;
      } else if (wcscmp(arguments[i], L"--world-uv") == 0) {
        // T61: the interpolated uv as a colour. Flat uv means the attribute
        // never reached the pixel shader, which is the other way a textured
        // body reads as one flat colour.
        ++worldDebugViewGiven; worldDebugView = 6;
      } else if (wcscmp(arguments[i], L"--world-entity-blend") == 0) {
        // T61 diagnostic: red = the blend weight the entity vertex shader
        // leaves unwritten, green = its modulate, blue = the detail bit. All
        // three are read by the shared world pixel shader; the entity vertex
        // shader writes none of them.
        ++worldDebugViewGiven; worldDebugView = 7;
      } else if (wcscmp(arguments[i], L"--world-entity-coverage") == 0) {
        // T61: which pixels the entity pass actually drew. The blend view
        // (7) answered 'what are the PS inputs' and is all black once the
        // vertex shader writes the sentinel, so it cannot double as a mask.
        ++worldDebugViewGiven; worldDebugView = 8;
      } else if (wcscmp(arguments[i], L"--world-entity-id") == 0) {
        // T61.1: which pixels belong to WHICH entity, not merely "an
        // entity". The coverage view (8) answers the second question and
        // says nothing about identity, so a label resolved for one model
        // could be carried by another model and no reading would show it.
        // Mode 9 paints each drawn instance with a unique red value and the
        // scene publishes one "entity: id=" line per instance, so a colour
        // in the frame decodes back to an entity and its sequence.
        ++worldDebugViewGiven; worldDebugView = 9;
      } else if (wcscmp(arguments[i], L"--world-face-trace") == 0) {
        worldFaceTraceRequested = true;
      } else if (wcscmp(arguments[i], L"--world-clip-capture") == 0) {
        // Refused without --world-triangle: the stream output target holds three
        // vertices, and a batched draw would stop at capacity and read back as a
        // whole sample. Refusing at parse time makes that a startup error rather
        // than a silently truncated number on a capture frame.
        worldClipCaptureRequested = true;
      } else if (wcscmp(arguments[i], L"--world-face-trace-points") == 0 && i + 1 < argumentCount) {
        // "x,y;x,y;..." -- same strict parse as --world-hole-trace. A typo that
        // produced zero points would silently fall back to the fixed grid and
        // the black-pixel reading would be about the wrong pixels.
        const std::wstring list = arguments[++i];
        std::size_t at = 0;
        while (at <= list.size()) {
          const auto semicolon = list.find(L';', at);
          const std::wstring token = list.substr(at, semicolon == std::wstring::npos
            ? std::wstring::npos : semicolon - at);
          if (!token.empty()) {
            const auto comma = token.find(L',');
            if (comma == std::wstring::npos) { ++invalidWorldFaceTraceArgument; break; }
            wchar_t* endX = nullptr;
            wchar_t* endY = nullptr;
            const wchar_t* xText = token.c_str();
            const long x = std::wcstol(xText, &endX, 10);
            const long y = std::wcstol(token.c_str() + comma + 1, &endY, 10);
            if (endX == xText || *endX != L',' || endY == token.c_str() + comma + 1 || *endY != L'\0') {
              ++invalidWorldFaceTraceArgument;
              break;
            }
            worldFaceTracePoints.emplace_back(static_cast<int>(x), static_cast<int>(y));
          }
          if (semicolon == std::wstring::npos) break;
          at = semicolon + 1;
        }
      } else if (wcscmp(arguments[i], L"--world-face-trace-points") == 0) {
        ++invalidWorldFaceTraceArgument;
      } else if (wcscmp(arguments[i], L"--world-hole-trace") == 0 && i + 1 < argumentCount) {
        // "x,y;x,y;..." -- parsed strictly, because a typo that silently
        // produced zero points would make the empty-pixel claim vacuous.
        const std::wstring list = arguments[++i];
        std::size_t at = 0;
        while (at <= list.size()) {
          const auto semicolon = list.find(L';', at);
          const std::wstring token = list.substr(at, semicolon == std::wstring::npos
            ? std::wstring::npos : semicolon - at);
          if (!token.empty()) {
            const auto comma = token.find(L',');
            if (comma == std::wstring::npos) { ++invalidWorldHoleTraceArgument; break; }
            wchar_t* endX = nullptr;
            wchar_t* endY = nullptr;
            const wchar_t* xText = token.c_str();
            const long x = std::wcstol(xText, &endX, 10);
            const long y = std::wcstol(token.c_str() + comma + 1, &endY, 10);
            if (endX == xText || *endX != L',' || endY == token.c_str() + comma + 1 || *endY != L'\0') {
              ++invalidWorldHoleTraceArgument;
              break;
            }
            worldHoleTracePoints.emplace_back(static_cast<int>(x), static_cast<int>(y));
          }
          if (semicolon == std::wstring::npos) break;
          at = semicolon + 1;
        }
      } else if (wcscmp(arguments[i], L"--world-hole-trace") == 0) {
        ++invalidWorldHoleTraceArgument;
      } else if (wcscmp(arguments[i], L"--world-lightmap") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldLightmapRequested = true; worldLightmapGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldLightmapRequested = false; worldLightmapGiven = true; }
        else { ++invalidWorldLightmapArgument; }
      } else if (wcscmp(arguments[i], L"--world-lightmap") == 0) {
        ++invalidWorldLightmapArgument;
      } else if (wcscmp(arguments[i], L"--world-dynamic-light") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldDynamicLightRequested = true; worldDynamicLightGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldDynamicLightRequested = false; worldDynamicLightGiven = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-dynamic-light") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-specular") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldSpecularRequested = true; worldSpecularGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldSpecularRequested = false; worldSpecularGiven = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-specular") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-bump") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldBumpRequested = true; worldBumpGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldBumpRequested = false; worldBumpGiven = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-bump") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-bump-texture") == 0 && i + 1 < argumentCount) {
        worldBumpTextureOverride = arguments[++i];
      } else if (wcscmp(arguments[i], L"--world-bump-texture") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-material-bump") == 0 && i + 1 < argumentCount) {
        // T27: the per-material normal path, separate from `--world-bump`
        // (T24's single-slot diagnostic). One switch per capture is the rule
        // this pair exists to keep: `--world-bump` measures one texture applied
        // to the whole world, this one measures every material's own.
        if (wcscmp(arguments[++i], L"on") == 0) { worldMaterialBumpRequested = true; worldMaterialBumpGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldMaterialBumpRequested = false; worldMaterialBumpGiven = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-material-bump") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-bump2") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldBump2Requested = true; worldBump2Given = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldBump2Requested = false; worldBump2Given = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-bump2") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-detail") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { worldDetailRequested = true; worldDetailGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldDetailRequested = false; worldDetailGiven = true; }
        else { ++invalidWorldLightingArgument; }
      } else if (wcscmp(arguments[i], L"--world-detail") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-bump2-texture") == 0 && i + 1 < argumentCount) {
        // The layer-2 diagnostic source, for the reason in the declaration
        // above: without it this map's only non-ssbump `$bumpmap2` material
        // contributes no visible pixel, so the branch's pixels cannot be
        // measured at all.
        worldBump2TextureOverride = arguments[++i];
      } else if (wcscmp(arguments[i], L"--world-bump2-texture") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-detail-texture") == 0 && i + 1 < argumentCount) {
        // The detail branch's diagnostic source, for the same reason
        // `--world-bump-texture` exists: every `$detail` VMT on the reference
        // map is absent from this install, so the only way to measure the
        // branch's pixels is to name a texture. Empty means "whatever the
        // material's detail VMT says".
        worldDetailTextureOverride = arguments[++i];
      } else if (wcscmp(arguments[i], L"--world-detail-texture") == 0) {
        ++invalidWorldLightingArgument;
      } else if (wcscmp(arguments[i], L"--world-water") == 0 && i + 1 < argumentCount) {
        // on|off, and nothing else: a switch that accepts any string is a switch
        // that silently does nothing on a typo.
        if (wcscmp(arguments[++i], L"on") == 0) { worldWaterRequested = true; worldWaterGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldWaterRequested = false; worldWaterGiven = true; }
        else {
          ++invalidWorldWaterArgument;
        }
      } else if (wcscmp(arguments[i], L"--world-water") == 0) {
        ++invalidWorldWaterArgument;
      } else if (wcscmp(arguments[i], L"--world-blend") == 0 && i + 1 < argumentCount) {
        // on|off and nothing else, for the same reason --world-water takes only
        // those two words: a switch that accepts a typo silently runs the
        // default, and the gate then compares a frame against itself.
        if (wcscmp(arguments[++i], L"on") == 0) { worldBlendRequested = true; worldBlendGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { worldBlendRequested = false; worldBlendGiven = true; }
        else {
          ++invalidWorldBlendArgument;
        }
      } else if (wcscmp(arguments[i], L"--world-blend") == 0) {
        ++invalidWorldBlendArgument;
      } else if (wcscmp(arguments[i], L"--world-geometry") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"all") == 0) worldGeometry = WorldGeometryFilter::All;
        else if (wcscmp(arguments[i], L"terrain") == 0) worldGeometry = WorldGeometryFilter::Terrain;
        else if (wcscmp(arguments[i], L"sky") == 0) worldGeometry = WorldGeometryFilter::Sky;
        else if (wcscmp(arguments[i], L"skipped") == 0) worldGeometry = WorldGeometryFilter::Skipped;
        else if (wcscmp(arguments[i], L"none") == 0) worldGeometry = WorldGeometryFilter::None;
        else ++invalidWorldGeometryArgument;
      } else if (wcscmp(arguments[i], L"--world-geometry") == 0) {
        ++invalidWorldGeometryArgument;
      } else if (wcscmp(arguments[i], L"--world-magenta") == 0) {
        ++worldDebugViewGiven; worldDebugView = 10;
      } else if (wcscmp(arguments[i], L"--world-isolate") == 0) {
        worldIsolationRequested = true;
      } else if (wcscmp(arguments[i], L"--world-triangle") == 0 && i + 1 < argumentCount) {
        // N05 step 2: draw one triangle and nothing else, so "does the rasterizer
        // cover this pixel with it" is a picture rather than an inference.
        isolatedTriangle = std::wcstol(arguments[++i], nullptr, 10);
      } else if (wcscmp(arguments[i], L"--tf-root") == 0 && i + 1 < argumentCount) {
        commandTfRoot = arguments[++i];
      } else if (wcscmp(arguments[i], L"--demo") == 0 && i + 1 < argumentCount) {
        commandDemo = arguments[++i];
      } else if (wcscmp(arguments[i], L"--workspace") == 0 && i + 1 < argumentCount) {
        // T71/T72: the review workspace this run reads and writes. A path that
        // cannot be opened is reported through the session trace, never guessed at.
        workspacePath = arguments[++i];
      } else if (wcscmp(arguments[i], L"--workspace") == 0) {
        workspaceRejected = true;
      } else if (wcscmp(arguments[i], L"--model") == 0 && i + 1 < argumentCount) {
        commandModel = arguments[++i];
      } else if (wcscmp(arguments[i], L"--model-sequence") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) modelSequence = static_cast<std::int32_t>(parsed);
        else modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--model-sequence") == 0) {
        modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--model-tick") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) modelTick = static_cast<std::int64_t>(parsed);
        else modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--model-tick") == 0) {
        modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--model-skinning") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"0") == 0) modelSkinningEnabled = false;
        else if (wcscmp(arguments[i], L"1") == 0) modelSkinningEnabled = true;
        else modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--model-skinning") == 0) {
        modelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel") == 0 && i + 1 < argumentCount) {
        commandViewModel = arguments[++i];
      } else if (wcscmp(arguments[i], L"--viewmodel") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-hand") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"left") == 0) viewModelLeftHand = true;
        else if (wcscmp(arguments[i], L"right") == 0) viewModelLeftHand = false;
        else viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-hand") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-fov") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const double parsed = std::wcstod(arguments[++i], &end);
        // A non-numeric or non-finite FOV is refused rather than silently
        // becoming the default: "the gate asked for 40" and "the gate asked for
        // nothing" must not read the same.
        if (end && *end == L'\0' && std::isfinite(parsed)) {
          viewModelFov = static_cast<float>(parsed);
          viewModelFovGiven = true;
        } else {
          viewModelArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--viewmodel-fov") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-apply-animation") == 0) {
        viewModelApplyAnimation = true;
      } else if (wcscmp(arguments[i], L"--player-weapon-attach") == 0 && i + 1 < argumentCount) {
        // on|off, not a bare switch: `off` is a real mode (the A/B baseline), and a
        // value that silently fell back to `on` would make two frames that were meant
        // to differ identical -- a gate would then measure "no difference" and call
        // it a pass.
        if (wcscmp(arguments[++i], L"on") == 0) playerWeaponAttachEnabled = true;
        else if (wcscmp(arguments[i], L"off") == 0) playerWeaponAttachEnabled = false;
        else playerWeaponAttachArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--player-weapon-attach") == 0) {
        // A bare switch with no value is not `on`: guessing would silently change
        // the frame the caller wanted to keep as a baseline.
        playerWeaponAttachArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--player-animation") == 0) {
        // The animation is on by default now, so the interesting spelling is the
        // one that turns it off. `on|off` is parsed; a bare switch stays "on" so
        // the gates that already spell it that way keep measuring the driven path.
        if (i + 1 < argumentCount && wcscmp(arguments[i + 1], L"off") == 0) {
          playerAnimationEnabled = false;
          ++i;
        } else if (i + 1 < argumentCount && wcscmp(arguments[i + 1], L"on") == 0) {
          playerAnimationEnabled = true;
          ++i;
        } else {
          playerAnimationEnabled = true;
        }
      } else if (wcscmp(arguments[i], L"--animation-drive") == 0 && i + 1 < argumentCount) {
        // Refused rather than defaulted, for the same reason --capture-tick is:
        // "the gate asked for states" and "the gate asked for nothing" must not
        // read the same in the trace, and a typo must not silently fall back to
        // the legacy pick and pass a gate that meant to prove the new layer.
        const wchar_t* mode = arguments[++i];
        if (wcscmp(mode, L"states") == 0) {
          animationDriveStates = true;
          // The state layer rides on the T61 clock (speed, moving/idle), so
          // asking for it without --player-animation would silently do nothing.
          // Implied here rather than refused, because "states" already names the
          // drive this flag selects.
          playerAnimationEnabled = true;
        } else if (wcscmp(mode, L"legacy") == 0) {
          animationDriveStates = false;
        } else {
          animationDriveArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--animation-drive") == 0) {
        animationDriveArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--spectate-target") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(arguments[++i], &end, 10);
        // A manual spectate pick. Refused rather than defaulted when it does not
        // parse: "the gate asked for player 5" and "the gate asked for nothing"
        // must not read the same in the trace.
        if (end && *end == L'\0' && parsed >= 0 && parsed <= 2047) {
          g_spectateManualTarget = static_cast<std::int32_t>(parsed);
        } else {
          ++g_spectateArgumentRejected;
        }
      } else if (wcscmp(arguments[i], L"--spectate-target") == 0) {
        ++g_spectateArgumentRejected;
      } else if (wcscmp(arguments[i], L"--spectate-pause-at") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const long parsed = std::wcstol(arguments[++i], &end, 10);
        // A playback tick, not a server tick: the demo clock the product advances
        // is the recording's own cursor. Refused rather than clamped when it does
        // not parse, so "pause at 3302" and "pause somewhere" never read the same.
        if (end && *end == L'\0' && parsed >= 0 && parsed <= 100000000) {
          g_spectatePauseAtTick = static_cast<std::int32_t>(parsed);
        } else {
          ++g_spectateArgumentRejected;
        }
      } else if (wcscmp(arguments[i], L"--spectate-pause-at") == 0) {
        ++g_spectateArgumentRejected;
      } else if (wcscmp(arguments[i], L"--spectate-pause-seconds") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const double parsed = std::wcstod(arguments[++i], &end);
        if (end && *end == L'\0' && parsed >= 0.0 && parsed <= 60.0) {
          g_spectatePauseSeconds = parsed;
        } else {
          ++g_spectateArgumentRejected;
        }
      } else if (wcscmp(arguments[i], L"--spectate-pause-seconds") == 0) {
        ++g_spectateArgumentRejected;
      } else if (wcscmp(arguments[i], L"--spectate-show-corpses") == 0) {
        g_spectateShowCorpses = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-identity-bones") == 0) {
        viewModelIdentityBones = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-bone-limit") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const unsigned long long parsed = std::wcstoull(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed > 0) viewModelBoneLimit = static_cast<std::size_t>(parsed);
        else viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-bone-limit") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-render") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"companion") == 0) viewModelRenderCompanion = true;
        else if (wcscmp(arguments[i], L"command") == 0) viewModelRenderCompanion = false;
        else viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-render") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-body") == 0 && i + 1 < argumentCount) {
        // The A/B control for the second half of the composite. `off` is not a
        // legacy mode: it is the frame the `on` frame is compared against, and
        // without it "the body draw changed the picture" would be an assertion
        // about this file rather than a measurement of two bitmaps. The product
        // default is `on` -- see the declaration site.
        if (wcscmp(arguments[++i], L"on") == 0) viewModelWeaponBodyEnabled = true;
        else if (wcscmp(arguments[i], L"off") == 0) viewModelWeaponBodyEnabled = false;
        else viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-body") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-flat-color") == 0) {
        // No argument: the flag is the switch. A `--viewmodel-weapon-flat-color
        // off` spelling would only invite a reader to think the default was on.
        viewModelWeaponFlatColor = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-model") == 0 && i + 1 < argumentCount) {
        commandWeaponModel = arguments[++i];
        if (commandWeaponModel.empty()) viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-model") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-material-slot") == 0 && i + 1 < argumentCount) {
        // The body's input override, and it is deliberately not the arms'
        // variable: the two draws share a texture cache, not their material
        // state, and a body run that repainted the hands would be a defect this
        // flag's own containment test has to be able to see.
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) {
          viewModelWeaponMaterialSlotOverride = static_cast<std::int32_t>(parsed);
        } else {
          viewModelArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--viewmodel-weapon-material-slot") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-sequence") == 0 && i + 1 < argumentCount) {
        // An INPUT OVERRIDE, and named like one. The pinned recordings' ViewModel
        // entity carries sequences 1, 29 and 30; the model it names can pose
        // sequence 0 and nothing else, so the recording never selects the one
        // sequence that would produce a pose and the pose branch is unreachable
        // without constructing the input. Rather than let that branch go
        // unobserved -- or, worse, claim an acceptance the recording cannot
        // support -- the sequence can be named on the command line. It is
        // reported on every reading line as `sequenceOverride=`, so an overridden
        // run can never be mistaken for a natural one.
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) {
          viewModelSequenceOverride = static_cast<std::int32_t>(parsed);
        } else {
          viewModelArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--viewmodel-sequence") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-material-slot") == 0 && i + 1 < argumentCount) {
        // An INPUT OVERRIDE, reported on every material reading line as
        // `slotOverride=`, for the same reason `--viewmodel-sequence` is: the
        // shipped viewmodels draw ONE descriptor, so only one slot's material can
        // reach the screen naturally, and the slots that a model declares are not
        // therefore uninteresting -- two of the 144 shipped ViewModel material
        // slots are `$translucent` glass (v_sapper_spy slot 2, v_syringegun_medic
        // slot 2) and both sit on a mesh the pass does not draw. Naming the slot
        // makes the material path observable for any of them without pretending
        // the default changed.
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) {
          viewModelMaterialSlotOverride = static_cast<std::int32_t>(parsed);
        } else {
          viewModelArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--viewmodel-material-slot") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-material-missing-slot") == 0 && i + 1 < argumentCount) {
        // A LABELLED FAULT INJECTION, and it exists because the honest input for
        // this state does not ship: all 36 shipped ViewModels resolve every
        // material slot, and the 10 fixtures that DO carry the defect have no
        // geometry, so no fixture can reach the draw pass at all.
        //
        // So "a material that does not resolve falls back rather than drawing
        // garbage" cannot be observed on any input this machine has. What it can
        // be observed on is the state itself, forced here: the named slot is put
        // into the same status and the same cleared fields the resolver produces
        // for a genuinely absent material, and the reading line reports
        // `missingSlotInjected=`, so an injected run cannot be read as a natural
        // one. A test that could only ever see resolving materials would not know
        // the fallback branch is reachable at all.
        wchar_t* end = nullptr;
        const long long parsed = std::wcstoll(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed >= 0) {
          viewModelMaterialMissingSlot = static_cast<std::int32_t>(parsed);
        } else {
          viewModelArgumentRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--viewmodel-material-missing-slot") == 0) {
        viewModelArgumentRejected = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-flat-color") == 0) {
        // The control for the pixel claim: the same draw with no material bound,
        // which is the picture this pass produced before the material chain
        // existed. Without it "the texture is bound" and "the texture changed the
        // picture in a way nobody measured" are the same observation.
        viewModelFlatColor = true;
      } else if (wcscmp(arguments[i], L"--viewmodel-phong") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { viewModelPhongRequested = true; viewModelPhongGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { viewModelPhongRequested = false; viewModelPhongGiven = true; }
        else ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-phong") == 0) {
        ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-bump") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { viewModelBumpRequested = true; viewModelBumpGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { viewModelBumpRequested = false; viewModelBumpGiven = true; }
        else ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-bump") == 0) {
        ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-selfillum") == 0 && i + 1 < argumentCount) {
        if (wcscmp(arguments[++i], L"on") == 0) { viewModelSelfillumRequested = true; viewModelSelfillumGiven = true; }
        else if (wcscmp(arguments[i], L"off") == 0) { viewModelSelfillumRequested = false; viewModelSelfillumGiven = true; }
        else ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-selfillum") == 0) {
        ++invalidViewModelEffectArgument;
      } else if (wcscmp(arguments[i], L"--viewmodel-selfillum-force") == 0) {
        viewModelSelfillumForce = true;
      } else if (wcscmp(arguments[i], L"--audio-device") == 0 && i + 1 < argumentCount) {
        wchar_t* end = nullptr;
        const unsigned long parsed = std::wcstoul(arguments[++i], &end, 10);
        if (end && *end == L'\0' && parsed < waveOutGetNumDevs()) audioDevice = static_cast<UINT>(parsed);
        else audioDeviceRejected = true;
      } else if (wcscmp(arguments[i], L"--audio-device") == 0) {
        audioDeviceRejected = true;
      } else if (wcscmp(arguments[i], L"--metrics-file") == 0 && i + 1 < argumentCount) {
        metricsPath = arguments[++i];
      } else if (wcscmp(arguments[i], L"--dump-entity-materials") == 0 && i + 1 < argumentCount) {
        dumpEntityMaterialsPath = arguments[++i];
      } else if (wcscmp(arguments[i], L"--capture-frame") == 0 && i + 1 < argumentCount) {
        captureFramePath = arguments[++i];
      } else if (wcscmp(arguments[i], L"--capture-depth") == 0
                 || wcscmp(arguments[i], L"--capture-pass-depth") == 0) {
        // One branch for both depth switches: the else-if chain around this one
        // is already at the compiler's block-nesting limit (C1061), so the pair
        // shares a branch instead of adding two more.
        const bool passDepthSwitch = arguments[i][10] == L'p';
        if (i + 1 < argumentCount) {
          const std::wstring value = arguments[++i];
          if (passDepthSwitch) capturePassDepthPrefix = value;
          else captureDepthPath = value;
        } else if (passDepthSwitch) {
          capturePassDepthRejected = true;
        } else {
          captureDepthRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--capture-range-depth") == 0
                 || wcscmp(arguments[i], L"--capture-range-window") == 0
                 || wcscmp(arguments[i], L"--capture-range-skip") == 0) {
        // The R1b family is three switches in one branch, and its body lives in
        // parseCaptureRangeDepthSwitch: this chain already sits at the compiler's
        // block-nesting limit (C1061), so neither the branch count nor the depth
        // inside a branch has room to grow.
        //
        // The switch name is copied out BEFORE i advances. Passing
        // `arguments[i]` and `arguments[++i]` in one call makes the two
        // expressions indeterminately sequenced, and MSVC evaluates the
        // `++i` side first: the helper then saw the VALUE as the switch name.
        // With only --capture-range-depth on the command line that was
        // invisible (the fall-through wrote the value into the prefix anyway);
        // with --capture-range-window or --capture-range-skip after it, the
        // prefix was overwritten by "880,330,76,110" / "93" and the planes
        // landed in the working directory instead of the scratch dir.
        const std::wstring rangeSwitch = arguments[i];
        const bool rangeHasValue = i + 1 < argumentCount;
        if (rangeHasValue) ++i;
        if (!rangeHasValue
            || !parseCaptureRangeDepthSwitch(rangeSwitch, arguments[i],
                 &captureRangeDepthPrefix, captureRangeWindow, &captureRangeSkip)) {
          captureRangeRejected = true;
        }
      } else if (wcscmp(arguments[i], L"--capture-tick") == 0
                 || wcscmp(arguments[i], L"--capture-sequence") == 0) {
        // T27's --capture-tick and N27's --capture-sequence are the same question
        // asked about one tick and about a run of them, so they share ONE branch.
        // That is not tidiness: this chain is at MSVC's block-nesting limit
        // (C1061 was hit for real adding the sequence), and folding the two old
        // --capture-tick branches into this one makes the chain one level shallower
        // than it was before N27. The parsing itself lives in a helper for the same
        // reason -- a branch body here has no depth to spare either.
        parseCaptureTickSwitch(arguments[i], arguments, argumentCount, &i, &captureTick,
          &captureTickRejected, &captureSequenceDir, &captureSequenceStartTick,
          &captureSequenceCount, &captureSequenceRejected);
      } else {
        // D-23: recorded, not rejected. The default run still ignores it, which
        // is the behaviour every existing gate was written against.
        //
        // T105: three switches that take no value are claimed from HERE instead of
        // from branches of their own. The else-if chain above already sits at
        // MSVC's block-nesting limit (C1061) and a new `else if` is exactly what
        // a T105 build failed on, so a value-less switch is resolved by name in a
        // callee and everything else is recorded exactly as before.
        tf2::native::main_internal::dispatchValueLessSwitch(
            cliEnv, arguments, argumentCount, i, unrecognizedArguments);
      }
    }
    persistent.render.normalize();
  }
