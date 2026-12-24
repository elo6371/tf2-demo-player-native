// Modularized from main.cpp: Per-frame 1P viewmodel & observed weapon assembly
      if (viewModelRequested && g_povTargetLeftPvs) {
        tf2::native::ViewModelDrawState hiddenVm;
        hiddenVm.enabled = false;
        hiddenVm.reason = "POV target left PVS";
        renderer.setViewModelState(hiddenVm);
        renderer.setViewModelWeaponState(hiddenVm);
        renderer.setViewModelAttachmentState(hiddenVm);
      } else if (viewModelRequested) {
        const bool isPovDemo = g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
          && g_recordingClassification.recorderEntityIndex > 0;
        const bool stvFirstPersonCapture = !interactivePlayback && !isPovDemo
          && !g_debugCamera
          && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson
          && (!tf2::native::main_internal::g_cliExplicitViewModel
              || tf2::native::main_internal::g_cliFirstPersonGiven);
        const bool useObservedViewModel = (interactivePlayback || isPovDemo || stvFirstPersonCapture)
          && tf2::native::main_internal::g_cliFirstPerson && observedPlayer > 0;
        const bool vmViewKnown = useObservedViewModel || demoNetworkSummary.setViewCount > 0 || isPovDemo;
        const std::uint32_t vmViewEntity = useObservedViewModel
          ? static_cast<std::uint32_t>(observedPlayer)
          : (demoNetworkSummary.setViewCount > 0
              ? demoNetworkSummary.lastViewEntity
              : (isPovDemo ? static_cast<std::uint32_t>(g_recordingClassification.recorderEntityIndex)
                           : demoNetworkSummary.lastViewEntity));
        auto lookup = tf2::native::findViewModelAnimationInput(
          currentEntityStates, demoNetworkSummary.serverClassSchemas,
          vmViewKnown, vmViewEntity, demoNetworkSummary.modelPrecache);
        if (useObservedViewModel && !lookup.input.entityPresent) {
          lookup = tf2::native::synthesizeViewModelForPlayer(
            currentEntityStates, demoNetworkSummary.serverClassSchemas, vmViewEntity);
        }
        // The proof's own inputs, read here rather than taken on trust from the
        // lookup's selection. `rankPropertyCandidates` returns the selection
        // rule's own ordering (entity_model.h), so the value read is the value
        // the rule would have chosen -- a hand-rolled suffix match in this file
        // would be a second rule, free to drift from the first.
        tf2::native::ViewModelAnimationInput animationInput = lookup.input;
        animationInput.viewEntity = static_cast<int>(lookup.viewEntity);
        const tf2::native::ViewModelSequenceSample* sequenceSample = nullptr;
        bool viewModelHiddenBySample = false;
        if (lookup.input.entityPresent
            && lookup.input.entityIndex >= 0
            && static_cast<std::size_t>(lookup.input.entityIndex) < currentEntityStates.size()) {
          const auto& entityState =
            currentEntityStates[static_cast<std::size_t>(lookup.input.entityIndex)];
          const auto readSlotValue = [&entityState](const char* suffix, std::int64_t& value) {
            const auto candidates = tf2::native::rankPropertyCandidates(entityState, suffix);
            if (candidates.empty()) return false;
            const auto property = entityState.properties.find(candidates.front().name);
            if (property == entityState.properties.end()) return false;
            // The same coercion the lookup applies: a Float slot that carries an
            // integer quantity is read as one.
            value = property->second.type == tf2::native::SendPropType::Float
              ? static_cast<std::int64_t>(property->second.x) : property->second.intValue;
            return true;
          };
          std::int64_t ownerHandle = 0;
          animationInput.hasOwner = readSlotValue("m_hOwner", ownerHandle);
          // The entity index is the handle's low 11 bits (source-sdk-2013,
          // public/basehandle.h) -- the same layout the lookup selected on, so a
          // disagreement here is a real disagreement and not a decoding one.
          animationInput.ownerEntity = animationInput.hasOwner
            ? static_cast<int>(static_cast<std::uint32_t>(ownerHandle) & 0x7ffu) : -1;
          std::int64_t modelIndex = 0;
          animationInput.hasModelIndex = readSlotValue("m_nModelIndex", modelIndex);
          animationInput.modelIndex = animationInput.hasModelIndex
            ? static_cast<int>(modelIndex) : -1;
          std::int64_t weaponHandle = 0;
          const auto limit = demoNetworkSummary.viewModelSequenceLimitTick;
          const auto samples = demoNetworkSummary.viewModelSequences.find(
            static_cast<std::uint16_t>(lookup.input.entityIndex));
          if (sceneTickKnown && sceneTick >= resolvedSceneTick
              && (limit < 0 || sceneTick < limit) && animationInput.hasOwner
              && animationInput.hasModelIndex && readSlotValue("m_hWeapon", weaponHandle)
              && samples != demoNetworkSummary.viewModelSequences.end()) {
            const auto& rows = samples->second;
            const auto after = std::upper_bound(rows.begin(), rows.end(), sceneTick,
              [](std::int32_t tick, const tf2::native::ViewModelSequenceSample& row) {
                return tick < row.tick;
              });
            if (after != rows.begin()) {
              const auto& row = *(after - 1);
              const auto arms = row.model > 0 && row.model <= UINT16_MAX
                ? demoNetworkSummary.modelPrecache.find(static_cast<std::uint16_t>(row.model))
                : demoNetworkSummary.modelPrecache.end();
              const auto weapon = row.weaponModel > 0 && row.weaponModel <= UINT16_MAX
                ? demoNetworkSummary.modelPrecache.find(static_cast<std::uint16_t>(row.weaponModel))
                : demoNetworkSummary.modelPrecache.end();
              const bool sameModels = row.weapon == static_cast<std::uint32_t>(weaponHandle)
                && row.model == static_cast<std::uint32_t>(modelIndex);
              const bool knownModels = arms != demoNetworkSummary.modelPrecache.end()
                && weapon != demoNetworkSummary.modelPrecache.end()
                && !arms->second.empty() && !weapon->second.empty() && row.weaponClass >= 0;
              if (row.tick >= resolvedSceneTick && row.owner == static_cast<std::uint32_t>(ownerHandle)
                  && row.hidden) {
                viewModelHiddenBySample = true;
              } else if (row.tick >= resolvedSceneTick && row.sequence >= 0
                  && row.owner == static_cast<std::uint32_t>(ownerHandle)
                  && (sameModels || knownModels)) {
                animationInput.hasSequence = true;
                animationInput.sequence = row.sequence;
                animationInput.sequenceStartTick = row.startTick;
                animationInput.hasPlaybackRate = row.hasPlaybackRate;
                animationInput.playbackRate = row.playbackRate;
                animationInput.hasCycle = row.hasCycle;
                animationInput.cycle = row.cycle;
                if (knownModels) {
                  animationInput.modelIndex = static_cast<int>(row.model);
                  animationInput.entityModelPath = tf2::native::normalizeModelPath(arms->second);
                  sequenceSample = &row;
                }
              }
            }
          }
        }
        const auto readViewModelWeapon = [&]() {
          if (sequenceSample == nullptr) {
            if (lookup.input.entityIndex < 0 && lookup.viewEntity > 0) {
              return tf2::native::findPlayerActiveWeaponBodyInput(
                currentEntityStates, demoNetworkSummary.serverClassSchemas,
                static_cast<int>(lookup.viewEntity), animationInput.entityModelPath,
                demoNetworkSummary.modelPrecache);
            }
            return tf2::native::findViewModelWeaponBodyInput(
              currentEntityStates, demoNetworkSummary.serverClassSchemas,
              lookup.input.entityIndex, animationInput.entityModelPath,
              demoNetworkSummary.modelPrecache);
          }
          tf2::native::ViewModelWeaponBodyLookup weapon;
          weapon.hasViewModelEntity = true;
          weapon.viewModelEntityIndex = animationInput.entityIndex;
          weapon.hasWeaponHandle = true;
          weapon.weaponHandle = sequenceSample->weapon;
          weapon.weaponEntityIndex = static_cast<int>(sequenceSample->weapon & 0x7ffu);
          weapon.weaponEntityPresent = true;
          weapon.weaponClassId = sequenceSample->weaponClass;
          for (const auto& schema : demoNetworkSummary.serverClassSchemas) {
            if (schema.id == static_cast<std::uint32_t>(weapon.weaponClassId)) {
              weapon.weaponClassName = schema.name;
              break;
            }
          }
          weapon.hasWorldModelIndex = true;
          weapon.worldModelIndex = sequenceSample->weaponModel;
          const auto& path = demoNetworkSummary.modelPrecache.at(
            static_cast<std::uint16_t>(weapon.worldModelIndex));
          if (tf2::native::normalizeModelPath(path) == animationInput.entityModelPath) {
            weapon.refusal = tf2::native::ViewModelWeaponBodyRefusal::WorldModelIsArms;
            weapon.reason = "the recorded weapon model resolves to the arms composite";
          } else {
            weapon.worldModelPath = path;
            weapon.refusal = tf2::native::ViewModelWeaponBodyRefusal::None;
            weapon.reason = "the recorded viewmodel sample names the weapon body";
          }
          return weapon;
        };
        // ---- A13: holster / deploy override --------------------------------
        // The switch identity is the ViewModel entity's m_hWeapon, the same
        // handle findViewModelWeaponBodyInput walks, and the arms path is the
        // model the entity's own m_nModelIndex names. On a change the pure
        // state machine owns both the sequence and the cycle for the length of
        // the previous weapon's holster clip followed by the new weapon's draw
        // clip; between switches it releases ownership so the recorded
        // m_nSequence path below is exactly what it was before A13.
        bool switchOverrideApplied = false;
        if (tf2::native::main_internal::g_cliSwitchAnimation) {
          if (weaponSwitch.hasLastViewEntity && lookup.viewEntity != weaponSwitch.lastViewEntity) {
            // A spectate target change is a different player, not a weapon
            // switch in the middle of this one.
            tf2::native::resetWeaponSwitchState(weaponSwitch.state);
            weaponSwitch.lastBinding = nullptr;
            weaponSwitch.lastArmsPath.clear();
          }
          weaponSwitch.lastViewEntity = lookup.viewEntity;
          weaponSwitch.hasLastViewEntity = true;

          const auto switchWeapon = readViewModelWeapon();
          const std::int32_t switchWeaponEntity = switchWeapon.weaponEntityPresent
            ? switchWeapon.weaponEntityIndex : -1;

          tf2::native::AnimationInputStatus switchStatus =
            tf2::native::AnimationInputStatus::ModelMissing;
          std::string switchReason;
          const tf2::native::AnimationBinding* switchBinding =
            !animationInput.entityModelPath.empty()
            ? viewModelAnimations.resolve(animationInput.entityModelPath, switchStatus, switchReason)
            : nullptr;

          const std::int32_t switchTick = sceneTickKnown && sceneTick >= resolvedSceneTick
            ? sceneTick : resolvedSceneTick;
          const double fracTick = g_playbackControl.fractionalTick();
          const float switchSubTickAlpha = g_playback.enabled && std::isfinite(fracTick)
            ? static_cast<float>(std::clamp(fracTick - std::floor(fracTick), 0.0, 1.0))
            : 0.0f;
          const auto switchOutcome = tf2::native::advanceWeaponSwitch(
            weaponSwitch.state, switchTick,
            static_cast<float>(g_playback.tickRate), switchWeaponEntity,
            animationInput.entityModelPath, weaponSwitch.lastBinding, switchBinding,
            0.0f, 0.0f, sequenceSample ? sequenceSample->tick : resolvedSceneTick,
            switchSubTickAlpha, switchWeapon.worldModelPath);

          if ((switchOutcome.triggered
               || switchOutcome.phase != weaponSwitch.lastPhase)
              && weaponSwitch.traceLines < 128) {
            ++weaponSwitch.traceLines;
            traceFmt("scene: weaponSwitch tick=%d phase=%s triggered=%d prevWeapon=%d weapon=%d holsterSeq=%d holsterTicks=%d deploySeq=%d deployTicks=%d cycle=%.3f model=%s binding=%s snapshotTick=%d",
              static_cast<int>(switchTick),
              tf2::native::weaponSwitchPhaseName(switchOutcome.phase),
              switchOutcome.triggered ? 1 : 0,
              weaponSwitch.state.prevWeaponEntityIndex,
              switchWeaponEntity,
              weaponSwitch.state.holsterSequence,
              weaponSwitch.state.holsterDurationTicks,
              weaponSwitch.state.deploySequence,
              weaponSwitch.state.deployDurationTicks,
              static_cast<double>(switchOutcome.activeCycle),
              animationInput.entityModelPath.empty()
                ? "-" : animationInput.entityModelPath.c_str(),
              switchBinding != nullptr ? "ok" : switchReason.c_str(),
              static_cast<int>(resolvedSceneTick));
          }
          weaponSwitch.lastPhase = switchOutcome.phase;

          // On SourceTV (no CTFViewModel entity) or when the recorded sequence is
          // unbound or merely idle, drive the weapon's class-specific draw/deploy
          // transition so every class smoothly raises newly switched weapons.
          bool recordedSequenceActiveAction = false;
          bool recordedSequenceWrongWeapon = false;
          if (lookup.input.entityIndex >= 0 && switchBinding != nullptr
              && animationInput.hasSequence && animationInput.sequence >= 0
              && static_cast<std::size_t>(animationInput.sequence)
                < switchBinding->anims.sequences.size()) {
            const auto& recorded = switchBinding->anims.sequences[
              static_cast<std::size_t>(animationInput.sequence)];
            const bool bound = recorded.animDesc >= 0
              && static_cast<std::size_t>(recorded.animDesc)
                < switchBinding->anims.animations.size();
            if (bound) {
              std::string lo = recorded.label;
              for (char& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
              const bool isIdle = lo == "idle" || lo == "ref" || lo.find("idle") != std::string::npos;
              recordedSequenceActiveAction = !isIdle;
              recordedSequenceWrongWeapon = !tf2::native::viewModelSequenceMatchesWeapon(
                recorded.label, switchWeapon.worldModelPath);
            }
          }
          if (switchOutcome.triggered) {
            viewModelAnimTransition = {};
          }
          if (switchOutcome.overrideActive
              && (!recordedSequenceActiveAction
                  || recordedSequenceWrongWeapon
                  || switchOutcome.triggered
                  || switchOutcome.phase == tf2::native::WeaponSwitchPhase::Deploying)) {
            animationInput.hasSequence = true;
            animationInput.sequence = switchOutcome.activeSequence;
            // The transition owns the cursor: the cycle comes from elapsed
            // ticks, not from the entity's last-written sequence tick.
            animationInput.sequenceStartTick = -1;
            animationInput.hasCycle = true;
            animationInput.cycle = switchOutcome.activeCycle;
            switchOverrideApplied = true;
          } else if (recordedSequenceWrongWeapon && switchBinding != nullptr) {
            const std::int32_t idleSeq = tf2::native::findViewModelIdleSequence(
              switchBinding, switchWeapon.worldModelPath);
            if (idleSeq >= 0) {
              animationInput.hasSequence = true;
              animationInput.sequence = idleSeq;
              animationInput.sequenceStartTick = -1;
              animationInput.hasCycle = true;
              animationInput.cycle = 0.0f;
              viewModelAnimTransition = {};
            }
          }
          weaponSwitch.lastBinding = switchBinding;
          weaponSwitch.lastArmsPath = animationInput.entityModelPath;
          if (switchOverrideApplied) {
            weaponSwitch.lastObservedModelIndex = animationInput.hasModelIndex ? animationInput.modelIndex : -1;
            weaponSwitch.lastObservedModelPath = animationInput.entityModelPath;
          }
        }
        // T6.3: protect against model switches (CTFViewModel::m_nModelIndex or
        // entityModelPath change): reset cycle=0 on the switch frame, clamp/fallback
        // out-of-range sequences to a valid draw/idle clip, and never blend across
        // different viewmodel skeletons.
        const bool viewModelChanged =
          (animationInput.hasModelIndex && animationInput.modelIndex != weaponSwitch.lastObservedModelIndex)
          || animationInput.entityModelPath != weaponSwitch.lastObservedModelPath;
        if (viewModelChanged) {
          weaponSwitch.lastObservedModelIndex = animationInput.hasModelIndex ? animationInput.modelIndex : -1;
          weaponSwitch.lastObservedModelPath = animationInput.entityModelPath;
          animationInput.hasCycle = true;
          animationInput.cycle = 0.0f;
          animationInput.sequenceStartTick = -1;
        }
        // The override, applied after the entity has been read so it REPLACES a
        // value rather than supplying one: with the flag set the line reports the
        // same owner, the same model index and the same entity, and the only
        // field that differs is the one the caller named.
        if (viewModelSequenceOverride >= 0) {
          animationInput.hasSequence = true;
          animationInput.sequence = viewModelSequenceOverride;
          animationInput.sequenceStartTick = -1;
        }
        if (!animationInput.entityModelPath.empty()) {
          tf2::native::AnimationInputStatus checkStatus = tf2::native::AnimationInputStatus::ModelMissing;
          std::string checkReason;
          const auto* targetBinding = viewModelAnimations.resolve(
            animationInput.entityModelPath, checkStatus, checkReason);
          if (targetBinding != nullptr && !targetBinding->anims.sequences.empty()) {
            const std::string fallbackWeaponPath = (lookup.input.entityIndex < 0)
              ? readViewModelWeapon().worldModelPath : std::string{};
            // Non-recorder players without a networked CTFViewModel (entityIndex < 0)
            // drive 1P fire, melee swing, and reload from CTEPlayerAnimEvent + CTEFireBullets.
            if (lookup.input.entityIndex < 0 && !switchOverrideApplied
                && viewModelSequenceOverride < 0 && observedPlayer > 0) {
              const std::int32_t actionTick = sceneTickKnown && sceneTick >= resolvedSceneTick
                ? sceneTick : resolvedSceneTick;
              const std::int32_t minAllowedTick = weaponSwitch.state.switchStartTick >= 0
                ? std::max(weaponSwitch.state.switchStartTick, actionTick - 600)
                : std::max<std::int32_t>(0, actionTick - 600);
              const auto activeWepLookup = readViewModelWeapon();
              const std::uint16_t activeWepEnt = (activeWepLookup.weaponEntityIndex > 0)
                ? static_cast<std::uint16_t>(activeWepLookup.weaponEntityIndex) : 0u;
              bool mapped = false;
              std::int32_t bestEvTick = -1;
              tf2::native::ViewModelActionKind actionKind = tf2::native::ViewModelActionKind::AttackPrimary;

              const auto vmEventsIt = playerAnimationEvents.find(
                static_cast<std::uint16_t>(observedPlayer));
              if (vmEventsIt != playerAnimationEvents.end()) {
                auto afterEv = std::upper_bound(
                  vmEventsIt->second.begin(), vmEventsIt->second.end(), actionTick,
                  [](std::int32_t tick, const tf2::native::PlayerAnimEventSample* ev) {
                    return tick < ev->tick;
                  });
                while (afterEv != vmEventsIt->second.begin()) {
                  --afterEv;
                  const tf2::native::PlayerAnimEventSample& ev = **afterEv;
                  if (ev.tick < minAllowedTick) break;
                  if (activeWepEnt != 0 && ev.weaponEntity != 0 && ev.weaponEntity != activeWepEnt) {
                    continue;
                  }
                  if (ev.event == tf2::native::kPlayerAnimEventAttackPrimary) {
                    actionKind = tf2::native::ViewModelActionKind::AttackPrimary;
                    bestEvTick = ev.tick;
                    mapped = true;
                    break;
                  } else if (ev.event == tf2::native::kPlayerAnimEventAttackSecondary) {
                    actionKind = tf2::native::ViewModelActionKind::AttackSecondary;
                    bestEvTick = ev.tick;
                    mapped = true;
                    break;
                  } else if (ev.event == tf2::native::kPlayerAnimEventReload) {
                    actionKind = tf2::native::ViewModelActionKind::ReloadStart;
                    bestEvTick = ev.tick;
                    mapped = true;
                    break;
                  } else if (ev.event == tf2::native::kPlayerAnimEventReloadLoop) {
                    actionKind = tf2::native::ViewModelActionKind::ReloadLoop;
                    bestEvTick = ev.tick;
                    mapped = true;
                    break;
                  } else if (ev.event == tf2::native::kPlayerAnimEventReloadEnd) {
                    actionKind = tf2::native::ViewModelActionKind::ReloadEnd;
                    bestEvTick = ev.tick;
                    mapped = true;
                    break;
                  }
                }
              }

              // Fallback/merge CTEFireBullets when unreliable CTEPlayerAnimEvent was dropped
              const auto fbEventsIt = playerFireBulletEvents.find(
                static_cast<std::uint16_t>(observedPlayer));
              if (fbEventsIt != playerFireBulletEvents.end()) {
                auto afterFb = std::upper_bound(
                  fbEventsIt->second.begin(), fbEventsIt->second.end(), actionTick,
                  [](std::int32_t tick, const tf2::native::DemoWeaponFireEvent* ev) {
                    return tick < ev->tick;
                  });
                if (afterFb != fbEventsIt->second.begin()) {
                  const tf2::native::DemoWeaponFireEvent& fb = **(afterFb - 1);
                  if (fb.tick >= minAllowedTick && (!mapped || fb.tick > bestEvTick)) {
                    actionKind = tf2::native::ViewModelActionKind::AttackPrimary;
                    bestEvTick = fb.tick;
                    mapped = true;
                  }
                }
              }

              if (mapped && bestEvTick >= 0) {
                tf2::native::ViewModelSwitchSequenceInfo actionInfo;
                const float vmTickRate = static_cast<float>(g_playback.tickRate);
                if (tf2::native::findViewModelActionSequence(
                      targetBinding, fallbackWeaponPath, actionKind,
                      bestEvTick, vmTickRate, actionInfo)
                    && actionInfo.durationTicks > 0) {
                  const double vmFrac = g_playbackControl.fractionalTick();
                  const double subAlpha = (g_playback.enabled && std::isfinite(vmFrac))
                    ? std::clamp(vmFrac - std::floor(vmFrac), 0.0, 1.0) : 0.0;
                  const double nowTick = static_cast<double>(actionTick) + subAlpha;
                  const double elapsedTicks = std::max(0.0, nowTick - static_cast<double>(bestEvTick));
                  const double durationTicks = static_cast<double>(actionInfo.durationTicks);
                  const bool isLoop = actionKind == tf2::native::ViewModelActionKind::ReloadLoop;
                  const double maxLoopTicks = durationTicks * 1.15;
                  if ((isLoop && elapsedTicks < maxLoopTicks) || (!isLoop && elapsedTicks < durationTicks)) {
                    double cycle = elapsedTicks / durationTicks;
                    if (isLoop) cycle = std::min(cycle, 1.0);
                    animationInput.hasSequence = true;
                    animationInput.sequence = actionInfo.sequence;
                    animationInput.sequenceStartTick = -1;
                    animationInput.hasCycle = true;
                    animationInput.cycle = static_cast<float>(std::clamp(cycle, 0.0, 1.0));
                  }
                }
              }
              // POV-only auto-reload fallback for non-recorder players:
              // When unreliable CTEPlayerAnimEvent reload events are dropped in POV demos,
              // drive 1P reload animation in lockstep with the POV weapon simulator.
              if (isPovDemo && observedPlayer != g_recordingClassification.recorderEntityIndex
                  && !animationInput.hasSequence && !fallbackWeaponPath.empty()) {
                std::int32_t vmItemDef = -1;
                if (activeWepEnt > 0 && static_cast<std::size_t>(activeWepEnt) < currentEntityStates.size()) {
                  vmItemDef = static_cast<std::int32_t>(readMapIntFast(
                      currentEntityStates[static_cast<std::size_t>(activeWepEnt)],
                      "m_iItemDefinitionIndex", -1));
                }
                const auto povProf = tf2::native::resolvePovWeaponProfile(
                    vmItemDef, fallbackWeaponPath, activeWepLookup.weaponClassName);
                if (povProf.maxClip > 0) {
                  std::int32_t winStart = std::max<std::int32_t>(minAllowedTick, actionTick - 1800);
                  const auto dIt = playerDeathTicks.find(static_cast<std::uint16_t>(observedPlayer));
                  if (dIt != playerDeathTicks.end()) {
                    auto afterDeath = std::upper_bound(dIt->second.begin(), dIt->second.end(), actionTick);
                    if (afterDeath != dIt->second.begin() && *(afterDeath - 1) > winStart) {
                      winStart = *(afterDeath - 1);
                    }
                  }
                  std::vector<tf2::native::PovClipSimEvent> simEvents;
                  if (vmEventsIt != playerAnimationEvents.end()) {
                    auto it = std::lower_bound(vmEventsIt->second.begin(), vmEventsIt->second.end(), winStart,
                      [](const tf2::native::PlayerAnimEventSample* ev, std::int32_t t) { return ev->tick < t; });
                    auto endIt = std::upper_bound(it, vmEventsIt->second.end(), actionTick,
                      [](std::int32_t t, const tf2::native::PlayerAnimEventSample* ev) { return t < ev->tick; });
                    for (; it != endIt; ++it) {
                      if (activeWepEnt != 0 && (*it)->weaponEntity != 0
                          && (*it)->weaponEntity != activeWepEnt) continue;
                      const auto c = (*it)->event;
                      if (c == tf2::native::kPlayerAnimEventAttackPrimary) simEvents.push_back({(*it)->tick, 1});
                      else if (c == tf2::native::kPlayerAnimEventReloadLoop) simEvents.push_back({(*it)->tick, 2});
                      else if (c == tf2::native::kPlayerAnimEventReload) simEvents.push_back({(*it)->tick, 3});
                      else if (c == tf2::native::kPlayerAnimEventReloadEnd) simEvents.push_back({(*it)->tick, 4});
                    }
                  }
                  if (fbEventsIt != playerFireBulletEvents.end()) {
                    auto it = std::lower_bound(fbEventsIt->second.begin(), fbEventsIt->second.end(), winStart,
                      [](const tf2::native::DemoWeaponFireEvent* ev, std::int32_t t) { return ev->tick < t; });
                    auto endIt = std::upper_bound(it, fbEventsIt->second.end(), actionTick,
                      [](std::int32_t t, const tf2::native::DemoWeaponFireEvent* ev) { return t < ev->tick; });
                    for (; it != endIt; ++it) {
                      bool dup = false;
                      for (const auto& se : simEvents) {
                        if ((se.kind == 1 || se.kind == 5) && std::abs(se.tick - (*it)->tick) <= 2) {
                          dup = true;
                          break;
                        }
                      }
                      if (!dup) simEvents.push_back({(*it)->tick, 5});
                    }
                  }
                  std::stable_sort(simEvents.begin(), simEvents.end(),
                    [](const tf2::native::PovClipSimEvent& a, const tf2::native::PovClipSimEvent& b) { return a.tick < b.tick; });
                  const double vmFrac = g_playbackControl.fractionalTick();
                  const double subAlpha = (g_playback.enabled && std::isfinite(vmFrac))
                    ? std::clamp(vmFrac - std::floor(vmFrac), 0.0, 1.0) : 0.0;
                  const auto simRes = tf2::native::simulatePovWeaponFallback(
                      povProf, simEvents, actionTick, subAlpha);
                  if (simRes.hasFallbackAction) {
                    tf2::native::ViewModelSwitchSequenceInfo fbInfo;
                    const float vmTickRate = static_cast<float>(g_playback.tickRate);
                    if (tf2::native::findViewModelActionSequence(
                          targetBinding, fallbackWeaponPath, simRes.fallbackAction,
                          simRes.fallbackActionStartTick, vmTickRate, fbInfo)
                        && fbInfo.sequence >= 0) {
                      animationInput.hasSequence = true;
                      animationInput.sequence = fbInfo.sequence;
                      animationInput.sequenceStartTick = -1;
                      animationInput.hasCycle = true;
                      animationInput.cycle = simRes.fallbackCycle;
                    }
                  }
                }
              }
            }
            const std::size_t seqCount = targetBinding->anims.sequences.size();
            if (!animationInput.hasSequence || animationInput.sequence < 0
                || static_cast<std::size_t>(animationInput.sequence) >= seqCount) {
              std::int32_t fallbackSeq = -1;
              const bool preferIdle = lookup.input.entityIndex < 0;
              if (preferIdle && !fallbackWeaponPath.empty()) {
                fallbackSeq = tf2::native::findViewModelIdleSequence(
                  targetBinding, fallbackWeaponPath);
              }
              if (fallbackSeq < 0) {
                fallbackSeq = 0;
                for (std::size_t si = 0; si < seqCount; ++si) {
                  const auto& lbl = targetBinding->anims.sequences[si].label;
                  if (preferIdle) {
                    if (lbl.find("idle") != std::string::npos || lbl.find("IDLE") != std::string::npos) {
                      fallbackSeq = static_cast<std::int32_t>(si);
                      break;
                    }
                    if (lbl.find("draw") != std::string::npos || lbl.find("DRAW") != std::string::npos) {
                      fallbackSeq = static_cast<std::int32_t>(si);
                    }
                  } else {
                    if (lbl.find("draw") != std::string::npos || lbl.find("DRAW") != std::string::npos) {
                      fallbackSeq = static_cast<std::int32_t>(si);
                      break;
                    }
                    if (lbl.find("idle") != std::string::npos || lbl.find("IDLE") != std::string::npos) {
                      fallbackSeq = static_cast<std::int32_t>(si);
                    }
                  }
                }
              }
              animationInput.hasSequence = true;
              animationInput.sequence = fallbackSeq;
              animationInput.hasCycle = false;
              animationInput.cycle = 0.0f;
              animationInput.sequenceStartTick = resolvedSceneTick;
            }
          }
        }
        // ---- The companion: the model the entity's index names --------------
        // Built once per distinct path. `requestedPath` is assigned even when the
        // entity names nothing, so a recording whose entity stops naming a model
        // drops back to `--viewmodel` instead of keeping the last companion alive
        // as a stale reading.
        if (viewModelRenderCompanion
            && (viewModelCompanion.requestedPath != animationInput.entityModelPath
              || viewModelCompanion.loading)) {
          viewModelCompanion.requestedPath = animationInput.entityModelPath;
          viewModelCompanion.baseState = tf2::native::ViewModelDrawState{};
          auto prepared = requestObservedViewModel(ObservedViewModelCache::Slot::Arms,
            animationInput.entityModelPath);
          viewModelCompanion.loading = !prepared.has_value();
          viewModelCompanion.request = prepared
            ? std::move(*prepared) : tf2::native::ViewModelRequest{};
          if (viewModelCompanion.request.status == tf2::native::ViewModelStatus::Ok) {
            viewModelCompanion.baseState =
              viewModelDrawStateFor(viewModelCompanion.request, viewModelLeftHand);
          }
          traceFmt("gpu: viewmodel companion path=%s status=%s meshReady=%d sequences=%zu bones=%zu attachment=%s reason=%s",
            viewModelCompanion.requestedPath.empty() ? "-" : viewModelCompanion.requestedPath.c_str(),
            viewModelCompanion.loading ? "loading"
              : viewModelCompanion.request.status == tf2::native::ViewModelStatus::Ok ? "ok" : "failed",
            viewModelCompanion.request.resources.meshReady ? 1 : 0,
            viewModelCompanion.request.sequenceLabels.size(),
            viewModelCompanion.request.bones.size(),
            viewModelCompanion.request.alignmentName.empty()
              ? "-" : viewModelCompanion.request.alignmentName.c_str(),
            viewModelCompanion.request.reason.empty()
              ? "-" : viewModelCompanion.request.reason.c_str());
        }
        // ---- The weapon body: the other half of the first-person composite ---
        // The arms above are the model the ViewModel entity names as its own
        // (`c_<class>_arms.mdl`). This is the second model the T2.5
        // investigation established the modern first person is made of: the
        // static weapon body the WEAPON ENTITY's own `m_iWorldModelIndex`
        // names, reached through the ViewModel entity's `m_hWeapon` slot. It is
        // a real second model -- its own skeleton, its own material slots, its
        // own mesh and its own draw request -- and not the arms mesh, and not a
        // `v_*.mdl` inferred from the weapon's name. entity_model.h carries the
        // chain and every refusal.
        //
        // The build reuses the companion builder on purpose: its one difference
        // from buildViewModelRequest is that it drops the `v_` prefix check, and
        // the reason it drops it -- the path came from an entity, so the name is
        // evidence rather than an assertion -- is exactly true of this path too.
        // A `v_*` check here would refuse `c_pro_rifle.mdl`, which is the model
        // the POV recording actually names (precache 533 at tick 16306).
        if (!viewModelWeaponBodyEnabled) {
          viewModelWeaponBody.loading = false;
          // The A/B control. The arms are drawn exactly as they were before this
          // round and the reading names the switch, so an `off` frame's missing
          // body can never be read as a lookup failure.
          if (!viewModelWeaponBody.requestedPath.empty()) {
            viewModelWeaponBody.requestedPath.clear();
            viewModelWeaponBody.request = tf2::native::ViewModelRequest{};
          }
          viewModelWeaponBody.baseState = tf2::native::ViewModelDrawState{};
          viewModelWeaponBody.baseState.enabled = false;
          viewModelWeaponBody.baseState.reason = "the weapon body is switched off";
          viewModelWeaponStats.lastWeaponEntity = -1;
          viewModelWeaponStats.lastWorldModelIndex = 0;
          viewModelWeaponStats.lastWeaponClass.clear();
          viewModelWeaponStats.lastPath.clear();
          viewModelWeaponStats.lastFallback = "off";
          // Not a refusal: no lookup ran, so `observations` does not move either
          // and the outcome counts stay untouched. The pair
          // (`refusal=none`, `fallback=off`) is what says "switched off" rather
          // than "asked for and refused".
          viewModelWeaponStats.lastRefusal = tf2::native::ViewModelWeaponBodyRefusal::None;
          viewModelWeaponStats.lastReason =
            "the weapon body is switched off (--viewmodel-weapon-body off)";
          viewModelWeaponStats.lastMaterialSlots = 0;
          viewModelWeaponStats.lastMaterialNamed = 0;
          viewModelWeaponStats.lastMaterialVmt = 0;
          viewModelWeaponStats.lastMaterialVtf = 0;
          viewModelWeaponStats.lastMaterialFailure.clear();
          // The runtime reasons describe a draw that is not happening; leaving
          // them would let the `off` frame explain a material it never bound.
          viewModelWeaponStats.lastRuntimeFailure.clear();
          viewModelWeaponStats.lastUnboundReason.clear();
          viewModelWeaponBody.lastWeaponEntity = -1;
        } else {
          ++viewModelWeaponStats.observations;
          const auto weaponBody = readViewModelWeapon();
          viewModelWeaponBody.lastWeaponEntity = weaponBody.weaponEntityIndex;
          viewModelWeaponStats.lastWeaponEntity = weaponBody.weaponEntityIndex;
          viewModelWeaponStats.lastWorldModelIndex =
            static_cast<int>(weaponBody.worldModelIndex);
          viewModelWeaponStats.lastWeaponClass = weaponBody.weaponClassName;
          viewModelWeaponStats.lastReason = weaponBody.reason;
          viewModelWeaponStats.lastRefusal = weaponBody.refusal;
          if (weaponBody.hasWeaponHandle) ++viewModelWeaponStats.weaponEntityNamed;
          if (weaponBody.weaponEntityPresent) ++viewModelWeaponStats.weaponEntityPresent;
          ++viewModelWeaponStats.refusalCounts[static_cast<std::size_t>(weaponBody.refusal)];
          if (weaponBody.refusal != tf2::native::ViewModelWeaponBodyRefusal::None) {
            viewModelWeaponBody.loading = false;
            // A refusal has to leave no body behind. Keeping the previous
            // weapon's mesh in the slot would draw it while the reading said
            // the new one was refused -- a stale picture with a green count.
            if (!viewModelWeaponBody.requestedPath.empty()) {
              viewModelWeaponBody.requestedPath.clear();
              viewModelWeaponBody.request = tf2::native::ViewModelRequest{};
            }
            viewModelWeaponBody.baseState = tf2::native::ViewModelDrawState{};
            viewModelWeaponBody.baseState.enabled = false;
            viewModelWeaponBody.baseState.reason = weaponBody.reason;
            viewModelWeaponStats.lastPath.clear();
            viewModelWeaponStats.lastFallback =
              tf2::native::viewModelWeaponBodyRefusalName(weaponBody.refusal);
            // No request was built for a refused body, so there is no material
            // reading to carry over -- a stale "2/2/1" here would describe the
            // previous weapon.
            viewModelWeaponStats.lastMaterialSlots = 0;
            viewModelWeaponStats.lastMaterialNamed = 0;
            viewModelWeaponStats.lastMaterialVmt = 0;
            viewModelWeaponStats.lastMaterialVtf = 0;
            viewModelWeaponStats.lastMaterialFailure.clear();
            viewModelWeaponStats.lastRuntimeFailure.clear();
            viewModelWeaponStats.lastUnboundReason.clear();
          } else {
            // Built once per distinct path. Re-read on every scene update only
            // to compare the path: the MDL is parsed and the mesh uploaded at
            // most once per weapon, which is what keeps a weapon switch from
            // re-parsing per frame and a steady weapon from re-parsing at all.
            // The override replaces the PATH, not the lookup: a refused weapon
            // entity still refuses, because an override that could draw a body
            // where the chain found none would hide exactly the defect the
            // refusal buckets exist for.
            const std::string bodyPath = commandWeaponModel.empty()
              ? weaponBody.worldModelPath
              : normalizedModelPath(commandWeaponModel.string(), assets.tfDirectory);
            if (viewModelWeaponBody.requestedPath != bodyPath || viewModelWeaponBody.loading) {
              viewModelWeaponBody.requestedPath = bodyPath;
              auto prepared = requestObservedViewModel(ObservedViewModelCache::Slot::Weapon, bodyPath);
              viewModelWeaponBody.loading = !prepared.has_value();
              viewModelWeaponBody.request = prepared
                ? std::move(*prepared) : tf2::native::ViewModelRequest{};
              viewModelWeaponBody.baseState = tf2::native::ViewModelDrawState{};
              viewModelWeaponStats.lastPath = bodyPath;
              if (viewModelWeaponBody.request.status == tf2::native::ViewModelStatus::Ok) {
                ++viewModelWeaponStats.bodiesBuilt;
                viewModelWeaponBody.baseState =
                  viewModelDrawStateFor(viewModelWeaponBody.request, viewModelLeftHand);
              } else if (!viewModelWeaponBody.loading) {
                ++viewModelWeaponStats.buildFailed;
              }
              traceFmt("gpu: viewmodel weaponBody model=%s class=%s entity=%d worldModelIndex=%d path=%s status=%s meshReady=%d sequences=%zu bones=%zu vertices=%zu materials=%zu/%zu/%zu/%zu attachment=%s reason=%s",
                bodyPath.empty() ? "-" : bodyPath.c_str(),
                weaponBody.weaponClassName.empty() ? "-" : weaponBody.weaponClassName.c_str(),
                weaponBody.weaponEntityIndex, static_cast<int>(weaponBody.worldModelIndex),
                viewModelWeaponBody.requestedPath.empty()
                  ? "-" : viewModelWeaponBody.requestedPath.c_str(),
                viewModelWeaponBody.loading ? "loading"
                  : viewModelWeaponBody.request.status == tf2::native::ViewModelStatus::Ok ? "ok" : "failed",
                viewModelWeaponBody.request.resources.meshReady ? 1 : 0,
                viewModelWeaponBody.request.sequenceLabels.size(),
                viewModelWeaponBody.request.bones.size(),
                viewModelWeaponBody.request.mesh.vertices.size(),
                viewModelWeaponBody.request.materialReading.slots,
                viewModelWeaponBody.request.materialReading.vmtResolved,
                viewModelWeaponBody.request.materialReading.vtfResolved,
                viewModelWeaponBody.request.materialReading.named,
                viewModelWeaponBody.request.alignmentName.empty()
                  ? "-" : viewModelWeaponBody.request.alignmentName.c_str(),
                viewModelWeaponBody.request.reason.empty()
                  ? "-" : viewModelWeaponBody.request.reason.c_str());
            }
            const auto& weaponMaterials = viewModelWeaponBody.request.materialReading;
            viewModelWeaponStats.lastMaterialSlots = weaponMaterials.slots;
            viewModelWeaponStats.lastMaterialNamed = weaponMaterials.named;
            viewModelWeaponStats.lastMaterialVmt = weaponMaterials.vmtResolved;
            viewModelWeaponStats.lastMaterialVtf = weaponMaterials.vtfResolved;
            viewModelWeaponStats.lastMaterialFailure = weaponMaterials.firstFailure;
            bool uploadedNow = false;
            const bool inSlot = viewModelWeaponBody.request.status == tf2::native::ViewModelStatus::Ok
              && viewModelWeaponBody.request.resources.meshReady
              && ensureViewModelWeaponMesh(viewModelWeaponBody.request.path,
                   viewModelWeaponBody.request, viewModelWeaponBody.request.mesh.vertices, uploadedNow);
            if (uploadedNow) ++viewModelWeaponStats.bodiesUploaded;
            if (inSlot) {
              // `enabled` means "this state's mesh is the one in the weapon
              // slot", derived the same way the arms' is. The reason is left
              // empty so the pass reports its own draw reason on the frame it
              // draws.
              viewModelWeaponBody.baseState.enabled = true;
              viewModelWeaponBody.baseState.reason.clear();
              viewModelWeaponStats.lastFallback = "-";
            } else {
              viewModelWeaponBody.baseState.enabled = false;
              viewModelWeaponBody.baseState.reason = viewModelWeaponBody.request.reason.empty()
                ? std::string("the weapon body mesh did not upload")
                : viewModelWeaponBody.request.reason;
              if (viewModelWeaponBody.loading) {
                viewModelWeaponBody.baseState.reason = "the weapon body is loading";
                viewModelWeaponStats.lastFallback = "loading";
              } else {
                viewModelWeaponStats.lastFallback =
                  viewModelWeaponBody.request.status == tf2::native::ViewModelStatus::Ok
                    ? "uploadFailed" : "buildFailed";
              }
            }
          }
        }
        // Built into a named local rather than passed as a temporary: %s reads a
        // pointer, and handing the variadic call a std::string is a C4840
        // warning for a real reason.
        const std::string weaponRefusalText = viewModelWeaponRefusalText();
        traceFmt("scene: weaponBody entity=%d class=%s worldModelIndex=%d path=%s refusal=%s fallback=%s reason=%s observations=%zu named=%zu present=%zu refusals=%s",
          viewModelWeaponStats.lastWeaponEntity,
          viewModelWeaponStats.lastWeaponClass.empty() ? "-" : viewModelWeaponStats.lastWeaponClass.c_str(),
          viewModelWeaponStats.lastWorldModelIndex,
          viewModelWeaponStats.lastPath.empty() ? "-" : viewModelWeaponStats.lastPath.c_str(),
          tf2::native::viewModelWeaponBodyRefusalName(viewModelWeaponStats.lastRefusal),
          viewModelWeaponStats.lastFallback.c_str(),
          viewModelWeaponStats.lastReason.empty() ? "-" : viewModelWeaponStats.lastReason.c_str(),
          viewModelWeaponStats.observations, viewModelWeaponStats.weaponEntityNamed,
          viewModelWeaponStats.weaponEntityPresent,
          weaponRefusalText.c_str());
        // Which model the pass draws.
        //
        // `--viewmodel-identity-bones` pins it to `--viewmodel`, and that is an
        // invariant of the instrument rather than a convenience: it uploads one
        // identity matrix per bone of a specific skeleton, so a model switch
        // underneath it would change which skeleton its claim -- "the skinning
        // branch runs and the bind pose does not move" -- is a claim about.
        const bool companionCandidate = viewModelRenderCompanion && !viewModelIdentityBones
          && viewModelCompanion.request.status == tf2::native::ViewModelStatus::Ok
          && viewModelCompanion.request.resources.meshReady;
        const tf2::native::ViewModelRequest& previewRequest =
          companionCandidate ? viewModelCompanion.request : viewModelRequest;
        const tf2::native::EntityState* previewVmEntityState = nullptr;
        if (lookup.input.entityPresent && lookup.input.entityIndex >= 0
            && static_cast<std::size_t>(lookup.input.entityIndex) < currentEntityStates.size()) {
          previewVmEntityState =
            &currentEntityStates[static_cast<std::size_t>(lookup.input.entityIndex)];
        }
        const tf2::native::EntityState* previewWeaponEntityState = nullptr;
        if (viewModelWeaponBody.lastWeaponEntity >= 0
            && static_cast<std::size_t>(viewModelWeaponBody.lastWeaponEntity) < currentEntityStates.size()) {
          previewWeaponEntityState =
            &currentEntityStates[static_cast<std::size_t>(viewModelWeaponBody.lastWeaponEntity)];
        }
        const bool gunslingerBodygroupOverride =
          viewModelWeaponStats.lastWeaponClass == "CTFRobotArm"
          || previewRequest.path.find("gunslinger") != std::string::npos
          || viewModelWeaponBody.requestedPath.find("gunslinger") != std::string::npos
          || (previewWeaponEntityState != nullptr
            && readMapIntFast(*previewWeaponEntityState, "m_iItemDefinitionIndex", -1) == 142);
        std::uint32_t effectiveArmsBody = previewVmEntityState != nullptr
          ? static_cast<std::uint32_t>((std::max)(std::int64_t{0}, readMapIntFast(*previewVmEntityState, "m_nBody", 0)))
          : 0u;
        if (gunslingerBodygroupOverride
            && previewRequest.path.find("c_engineer_arms.mdl") != std::string::npos) {
          for (const auto& bp : previewRequest.bodyParts) {
            if (bp.name == "rightarm" && bp.modelCount > 1 && bp.base > 0) {
              const auto base = static_cast<std::uint32_t>(bp.base);
              const auto count = static_cast<std::uint32_t>(bp.modelCount);
              const std::uint32_t cur = (effectiveArmsBody / base) % count;
              if (cur != 1u) {
                effectiveArmsBody = effectiveArmsBody - cur * base + 1u * base;
              }
            }
          }
        }
        const bool companionDrawn = companionCandidate
          && ensureViewModelMesh(viewModelCompanion.request.path,
               viewModelCompanion.request, effectiveArmsBody);
        if (!companionDrawn && viewModelRequest.status == tf2::native::ViewModelStatus::Ok
            && viewModelRequest.resources.meshReady) {
          // The fallback needs its mesh back in the buffer when a companion held
          // it; a no-op on every run where it already does.
          ensureViewModelMesh(viewModelRequest.path, viewModelRequest, effectiveArmsBody);
        }
        const tf2::native::ViewModelRequest& drawnRequest =
          companionDrawn ? viewModelCompanion.request : viewModelRequest;
        tf2::native::ViewModelDrawState state =
          companionDrawn ? viewModelCompanion.baseState : viewModelBaseState;
        state.gunslingerBodygroupOverride = gunslingerBodygroupOverride;
        if (!drawnRequest.bodyParts.empty() && (effectiveArmsBody != 0u || gunslingerBodygroupOverride)) {
          state.bodygroupValues.clear();
          state.bodygroupValues.reserve(drawnRequest.bodyParts.size());
          for (const auto& bp : drawnRequest.bodyParts) {
            if (bp.modelCount > 0 && bp.base > 0) {
              state.bodygroupValues.push_back(static_cast<std::int32_t>(
                (effectiveArmsBody / static_cast<std::uint32_t>(bp.base))
                % static_cast<std::uint32_t>(bp.modelCount)));
            } else {
              state.bodygroupValues.push_back(0);
            }
          }
        }
        // `enabled` means "this state's mesh is the one in the vertex buffer".
        // Deriving it from the buffer's recorded contents rather than from the
        // startup upload is what keeps the two from disagreeing after a switch.
        const bool missingObservedModel = useObservedViewModel && !lookup.input.entityPresent;
        state.enabled = viewModelMeshBufferPath == drawnRequest.path
          && !viewModelHiddenBySample && !missingObservedModel && !viewModelCompanion.loading;
        tf2::native::AnimationSampleRequest timing;
        {
          const auto activeVmWeapon = readViewModelWeapon();
          timing.weaponHandle = activeVmWeapon.weaponEntityPresent
            ? static_cast<std::int64_t>(activeVmWeapon.weaponEntityIndex) : -1;
        }
        // An archived snapshot supplies the sequence and its start tick.
        // Sample that sequence at the current server tick as playback advances.
        timing.tick = sceneTickKnown && sceneTick >= resolvedSceneTick
          ? sceneTick : resolvedSceneTick;
        // The demo's own tick rate, not a constant: it is what turns a tick into
        // an animation cursor, and it varies with the recording.
        timing.tickRate = static_cast<float>(g_playback.tickRate);
        tf2::native::AnimationInputStatus bindingStatus =
          tf2::native::AnimationInputStatus::ModelMissing;
        std::string bindingReason;
        const auto* binding = drawnRequest.status == tf2::native::ViewModelStatus::Ok
          ? viewModelAnimations.resolve(drawnRequest.path, bindingStatus, bindingReason)
          : nullptr;
        const double vmFracTick = smoothStvAnimation ? animationClockSample.tick : -1.0;
        const double vmDemoSec = g_playback.tickRate > 0.0
          ? (vmFracTick >= 0.0 ? vmFracTick : static_cast<double>(timing.tick)) / g_playback.tickRate
          : 0.0;
        const auto outcome = tf2::native::resolveViewModelAnimationInput(
          animationInput, drawnRequest, binding, timing, vmFracTick,
          interactivePlayback ? &viewModelAnimTransition : nullptr, vmDemoSec);
        state.animationStatus = tf2::native::viewModelAnimationStatusName(outcome.status);
        // The pose is AVAILABLE when the contract accepted the input, and APPLIED
        // only when the caller asked for it. Those are deliberately two different
        // things.
        //
        // What changed this round is what an acceptance MEANS: the pose now comes
        // from the entity's own model, which is the model the pass draws, so
        // applying it is no longer the plausible-looking wrong pose T2 refused to
        // apply. The opt-in stays anyway, because a reading that applies by
        // default cannot be compared against the frame that does not, and that
        // byte comparison is how "the pose moved the picture" is measured rather
        // than asserted. `vmAnimApplied` reports which of the two happened.
        const bool poseAvailable = !outcome.bindPose && !outcome.skinMatrices.empty();
        auto weaponDrawState = viewModelWeaponBody.baseState;
        const bool medigun = viewModelWeaponStats.lastWeaponClass == "CWeaponMedigun";
        const bool medicArms = drawnRequest.path.find("/c_medic_arms.mdl") != std::string::npos;
        // T6.2: the first-person skin is no longer a two-flag BLU-medic switch.
        // The family comes from the observed player's own entity (and their
        // weapon entity, when the recording names one): an explicit non-zero
        // m_nSkin wins, else team 3 -> family 1, else family 0, clamped to the
        // families the drawn model declares. It is resolved once here and the
        // same number drives the arms, the weapon body and the offhand; the
        // `useBluSkin` flag is kept as the two-family reading of the same
        // answer so the trace and `features.ps1` keep their contract.
        const tf2::native::EntityState* viewModelEntityState = nullptr;
        if (lookup.input.entityPresent && lookup.input.entityIndex >= 0
            && static_cast<std::size_t>(lookup.input.entityIndex) < currentEntityStates.size()) {
          viewModelEntityState =
            &currentEntityStates[static_cast<std::size_t>(lookup.input.entityIndex)];
        }
        const tf2::native::EntityState* weaponEntityState = nullptr;
        if (viewModelWeaponBody.lastWeaponEntity >= 0
            && static_cast<std::size_t>(viewModelWeaponBody.lastWeaponEntity) < currentEntityStates.size()) {
          weaponEntityState =
            &currentEntityStates[static_cast<std::size_t>(viewModelWeaponBody.lastWeaponEntity)];
        }
        std::uint32_t ownerTeam = hudState.teamKnown ? static_cast<std::uint32_t>(hudState.team) : 0u;
        if (ownerTeam == 0u && viewModelEntityState != nullptr) {
          ownerTeam = static_cast<std::uint32_t>(
            readMapIntFast(*viewModelEntityState, "m_iTeamNum", 0));
        }
        if (ownerTeam == 0u && vmViewEntity > 0
            && static_cast<std::size_t>(vmViewEntity) < currentEntityStates.size()) {
          ownerTeam = static_cast<std::uint32_t>(
            readMapIntFast(currentEntityStates[static_cast<std::size_t>(vmViewEntity)], "m_iTeamNum", 0));
        }
        const std::uint32_t armsFamilyCount = std::max<std::uint32_t>(1u,
          std::min<std::uint32_t>(drawnRequest.skinFamilies.skinFamilyCount,
            static_cast<std::uint32_t>(tf2::native::kViewModelSkinFamilyVariants)));
        const std::uint32_t weaponFamilyCount = std::max<std::uint32_t>(1u,
          std::min<std::uint32_t>(viewModelWeaponBody.request.skinFamilies.skinFamilyCount,
            static_cast<std::uint32_t>(tf2::native::kViewModelSkinFamilyVariants)));
        // The explicit m_nSkin check runs against the widest family count either
        // model declares; each draw then clamps to its own model's table so a
        // single-family generic weapon is never asked for family 1.
        const auto skinResolution = tf2::native::main_internal::resolveViewModelSkinDetailed(
          viewModelEntityState, weaponEntityState, ownerTeam,
          std::max(armsFamilyCount, weaponFamilyCount));
        state.skinFamily = std::min(skinResolution.skinFamily, armsFamilyCount - 1u);
        state.useBluSkin = useObservedViewModel && state.skinFamily == 1u;
        tf2::native::WeaponVisualExtras vmWeaponExtras{};
        if (itemSchema && weaponEntityState != nullptr) {
          int vmItemDef = -1;
          int vmEntitySkin = -1;
          bool vmAust = false;
          bool vmFest = false;
          if (const auto* p = tf2::native::findPropertyCandidate(*weaponEntityState, "m_iItemDefinitionIndex");
              p && p->type == tf2::native::SendPropType::Int && p->intValue >= 0 && p->intValue <= 1000000) {
            vmItemDef = static_cast<int>(p->intValue);
          }
          if (const auto* p = tf2::native::findPropertyCandidate(*weaponEntityState, "m_nSkin");
              p && p->type == tf2::native::SendPropType::Int && p->intValue >= 0) {
            vmEntitySkin = static_cast<int>(p->intValue);
          }
          if (const auto* p = tf2::native::findPropertyCandidate(*weaponEntityState, "m_bIsFestivized");
              p && p->type == tf2::native::SendPropType::Int && p->intValue != 0) {
            vmFest = true;
          }
          for (const auto& [k, v] : weaponEntityState->properties) {
            if (v.type == tf2::native::SendPropType::Int && k.size() >= 25
                && k.compare(k.size() - 25, 25, "m_iAttributeDefinitionIndex") == 0) {
              if (v.intValue == 2027) vmAust = true;
              else if (v.intValue == 2053) vmFest = true;
            }
          }
          vmWeaponExtras = itemSchema->weaponExtras(vmItemDef, static_cast<int>(ownerTeam), vmFest, vmAust);
          if (vmWeaponExtras.weaponSkinOverride < 0 && vmEntitySkin > 0) {
            vmWeaponExtras.weaponSkinOverride = vmEntitySkin;
          }
        }
        const std::uint32_t desiredVmWeaponSkin = vmWeaponExtras.weaponSkinOverride >= 0
          ? static_cast<std::uint32_t>(vmWeaponExtras.weaponSkinOverride)
          : skinResolution.skinFamily;
        weaponDrawState.skinFamily = desiredVmWeaponSkin < weaponFamilyCount ? desiredVmWeaponSkin : (weaponFamilyCount > 0 ? (std::min)(skinResolution.skinFamily, weaponFamilyCount - 1u) : 0u);
        weaponDrawState.useBluSkin = useObservedViewModel && weaponDrawState.skinFamily == 1u;
        const auto* skinMatrices = &outcome.skinMatrices;
        std::vector<std::array<float, 16>> combinedSkinMatrices;
        // The weapon body's bone table in the merge's own vocabulary, hoisted out
        // of the merge block below because the drum's rotation needs the SAME
        // table: it inverts the bone's pose-to-bone to recover the barrel's frame,
        // and a second copy built at the rotation site could disagree with the one
        // the matrices were merged from.
        std::vector<tf2::native::WearableBoneBinding> weaponBoneBindings;
        const auto& weaponBones = viewModelWeaponBody.request.bones;
        const bool isFirstPersonCModel =
          viewModelWeaponBody.requestedPath.find("/c_") != std::string::npos
          || viewModelWeaponBody.requestedPath.find("gunslinger") != std::string::npos
          || viewModelWeaponStats.lastWeaponClass == "CTFRobotArm";
        const bool canMergeFirstPersonWeapon =
          (weaponDrawState.weaponPreferMatchingGrip
            && state.gripBoneValid && weaponDrawState.gripBoneValid
            && state.gripBoneName == weaponDrawState.gripBoneName
            && ((interactivePlayback && medigun)
                || viewModelWeaponStats.lastWeaponClass == "CTFGrenadeLauncher"
                || isFirstPersonCModel))
          || isFirstPersonCModel;
        if (!viewModelIdentityBones && poseAvailable && viewModelApplyAnimation
            && weaponDrawState.enabled && !weaponBones.empty()
            && canMergeFirstPersonWeapon) {
          weaponBoneBindings.clear();
          weaponBoneBindings.reserve(weaponBones.size());
          for (const auto& bone : weaponBones) {
            weaponBoneBindings.push_back({bone.name, bone.parent, bone.poseToBone, bone.poseToBoneValid});
          }
          std::vector<std::string> ownerNames;
          ownerNames.reserve(drawnRequest.bones.size());
          for (const auto& bone : drawnRequest.bones) ownerNames.push_back(bone.name);
          const auto merge = tf2::native::buildWearableBoneMatrices(
            weaponBoneBindings, ownerNames, outcome.boneModelMatrices);
          if (merge.ownerPoseAvailable
              && (merge.mergedBones == weaponBones.size()
                  || (isFirstPersonCModel && merge.mergedBones > 0))
              && merge.invalidBones == 0 && merge.matrices.size() == weaponBones.size()) {
            combinedSkinMatrices = outcome.skinMatrices;
            combinedSkinMatrices.insert(combinedSkinMatrices.end(),
              merge.matrices.begin(), merge.matrices.end());
            skinMatrices = &combinedSkinMatrices;
            weaponDrawState.skinningEnabled = true;
            weaponDrawState.skinBoneOffset = static_cast<std::uint32_t>(outcome.skinMatrices.size());
            weaponDrawState.boneCount = static_cast<std::uint32_t>(merge.matrices.size());
          }
          traceFmt("scene: vmWeaponPose merged=%zu bones=%zu bind=%zu invalid=%zu enabled=%d",
            merge.mergedBones, merge.bones, merge.bindPoseBones, merge.invalidBones,
            weaponDrawState.skinningEnabled ? 1 : 0);
        }
        // The grenade launcher's procedural drum, after the merge and never before
        // it: Source inserts this rotation into the barrel bone of the pose the
        // sequence produced (tf_weapon_grenadelauncher.cpp:679-698), which is the
        // merged weapon skeleton and not the arms' one. Rotating earlier would put
        // the angle on a different matrix than the one the drum's vertices read.
        //
        // The switch is an A/B control, not a mode: with `off` this block costs
        // nothing and the frame is the pre-feature frame, which is what makes
        // "the drum turned" a pair of bitmaps.
        // The arithmetic lives in a lambda rather than being spelled inline: this
        // translation unit's scene update is already close to the compiler's block
        // nesting limit (C1061), and a lambda body is its own function, so the
        // reads and the refusal ladder below cost no nesting at the call site.
        // (A named lambda rather than an immediately-invoked one: MSVC reads a
        // statement that opens with `[&]` as an attribute block.)
        const auto applyBarrelRotation = [&]() {
        viewModelWeaponStats.lastBarrelApplied = false;
        viewModelWeaponStats.lastBarrelReason = viewModelBarrelEnabled ? "no-merged-body" : "off";
        const int barrelEntity = viewModelWeaponBody.lastWeaponEntity;
        if (!viewModelBarrelEnabled || !weaponDrawState.skinningEnabled
            || combinedSkinMatrices.empty() || barrelEntity < 0
            || static_cast<std::size_t>(barrelEntity) >= currentEntityStates.size()) {
          return;
        }
            std::size_t barrelBone = weaponBones.size();
            for (std::size_t index = 0; index < weaponBones.size(); ++index) {
              if (weaponBones[index].name == "procedural_chamber") {
                barrelBone = index;
                break;
              }
            }
            // The two counters, read from the entity the body was built from. They
            // are networked props rather than animation channels, so a snapshot that
            // predates the weapon entity legitimately has neither.
            const auto& barrelState = currentEntityStates[static_cast<std::size_t>(barrelEntity)];
            const auto readBarrelInt = [&barrelState](const char* propName,
                                                      std::int32_t& outValue,
                                                      std::int32_t& outWriteTick) {
              const auto* prop = tf2::native::findPropertyCandidate(barrelState, propName);
              if (!prop || prop->type != tf2::native::SendPropType::Int) return false;
              outValue = static_cast<std::int32_t>(prop->intValue);
              outWriteTick = prop->lastWriteTick;
              return true;
            };
            tf2::native::GrenadeBarrelInput barrelInput;
            tf2::native::GrenadeBarrelApplyReport barrelReport;
            std::int32_t goalWriteTick = 0;
            barrelInput.haveCurrent =
              readBarrelInt("m_iCurrentTube", barrelInput.current, goalWriteTick);
            barrelInput.haveGoal =
              readBarrelInt("m_iGoalTube", barrelInput.goal, goalWriteTick);
            // The blend begins on the tick the pair TURNS unequal, which is the tick
            // m_iGoalTube was written (:622-630 stamps the begin time there and only
            // there), so the goal's own write tick is the clock origin. Measured on
            // demo testdemo111: goal at server 12106, current at 12124 -- 18 ticks,
            // which is one 0.2666 s window at 66.67 tps.
            barrelInput.blendBeginTick = goalWriteTick;
            barrelInput.tickRate = timing.tickRate;
            barrelInput.tick = timing.tick;
            const auto barrelAngle = tf2::native::evaluateGrenadeBarrelAngle(barrelInput);
            viewModelWeaponStats.lastBarrelTube = barrelInput.current;
            viewModelWeaponStats.lastBarrelGoal = barrelInput.goal;
            if (!barrelAngle.valid) {
              viewModelWeaponStats.lastBarrelReason = barrelAngle.reason;
            } else {
              viewModelWeaponStats.lastBarrelAngleDegrees = barrelAngle.angleDegrees;
              viewModelWeaponStats.lastBarrelReason = barrelAngle.reason;
              const auto offset = static_cast<std::size_t>(weaponDrawState.skinBoneOffset);
              std::vector<std::array<float, 16>> barrelMatrices(
                combinedSkinMatrices.begin() + static_cast<std::ptrdiff_t>(offset),
                combinedSkinMatrices.end());
              if (barrelBone < weaponBones.size()
                  && tf2::native::applyGrenadeBarrelRotation(
                       barrelMatrices, weaponBoneBindings, barrelBone,
                       barrelAngle.angleRadians, barrelReport)) {
                std::copy(barrelMatrices.begin(), barrelMatrices.end(),
                  combinedSkinMatrices.begin() + static_cast<std::ptrdiff_t>(offset));
                viewModelWeaponStats.lastBarrelApplied = true;
                viewModelWeaponStats.lastBarrelReason = barrelAngle.settled
                  ? "settled" : "blending";
              } else {
                viewModelWeaponStats.lastBarrelReason =
                  barrelBone < weaponBones.size() ? barrelReport.reason : "no-barrel-bone";
              }
            }
            traceFmt("scene: vmBarrel entity=%d bone=%zu tube=%d goal=%d angle=%.3f settled=%d applied=%d rotated=%zu reason=%s",
              barrelEntity, barrelBone, barrelInput.current, barrelInput.goal,
              static_cast<double>(barrelAngle.angleDegrees), barrelAngle.settled ? 1 : 0,
              viewModelWeaponStats.lastBarrelApplied ? 1 : 0, barrelReport.rotatedBones,
              viewModelWeaponStats.lastBarrelReason.c_str());
        };
        applyBarrelRotation();
        std::uint32_t offhandBoneOffset = 0;
        std::uint32_t offhandBoneCount = 0;
        if (tf2::native::main_internal::g_cliViewModelOffhand
            && viewModelRenderCompanion && viewModelApplyAnimation && !viewModelIdentityBones
            && sceneTickKnown && lookup.viewEntityKnown && state.enabled) {
          const auto offhand = tf2::native::findViewModelOffhandInput(
            demoNetworkSummary, lookup.viewEntity, lookup.input.entityIndex, sceneTick);
          if (offhand.entityPresent) {
            if (viewModelOffhandPath != offhand.entityModelPath) {
              viewModelOffhandPath = offhand.entityModelPath;
              viewModelOffhandRequest = tf2::native::buildViewModelCompanionRequest(
                assets, viewModelOffhandPath, tf2::native::ViewModelHand::Left, state.fov);
              viewModelOffhandUploaded = false;
              if (viewModelOffhandRequest.status == tf2::native::ViewModelStatus::Ok) {
                const auto offSummary = uploadViewModelMaterials(renderer, viewModelOffhandRequest.materials, viewModelFlatColor, interactivePlayback);
                if (g_perfScene.active) {
                  g_perfScene.vmBaseDecodeMs += offSummary.decodeMs;
                  g_perfScene.vmTexUploadMs += offSummary.uploadMs;
                }
                const auto ranges = viewModelDrawRangesFor(viewModelOffhandRequest, viewModelFlatColor,
                  viewModelMaterialSlotOverride);
                viewModelOffhandUploaded = !ranges.empty()
                  && renderer.uploadViewModelMesh(viewModelOffhandRequest.mesh.vertices, ranges, true);
              }
            }
            if (viewModelOffhandUploaded) {
              const auto* offhandBinding =
                viewModelAnimations.resolve(viewModelOffhandRequest.path, bindingStatus, bindingReason);
              auto offhandTiming = timing;
              offhandTiming.tick = sceneTick;
              const auto offhandPose = tf2::native::resolveViewModelAnimationInput(
                offhand, viewModelOffhandRequest, offhandBinding, offhandTiming);
              if (!offhandPose.bindPose && !offhandPose.skinMatrices.empty()) {
                if (combinedSkinMatrices.empty()) combinedSkinMatrices = *skinMatrices;
                offhandBoneOffset = static_cast<std::uint32_t>(combinedSkinMatrices.size());
                offhandBoneCount = static_cast<std::uint32_t>(offhandPose.skinMatrices.size());
                combinedSkinMatrices.insert(combinedSkinMatrices.end(),
                  offhandPose.skinMatrices.begin(), offhandPose.skinMatrices.end());
                skinMatrices = &combinedSkinMatrices;
              }
              traceFmt("scene: vmOffhand tick=%d slot=%d seq=%d label=%s frame=%d/%d bones=%u model=%s",
                sceneTick, offhand.entityIndex, offhand.sequence, offhandPose.sequenceLabel.c_str(),
                offhandPose.frame, offhandPose.frameCount, offhandBoneCount,
                viewModelOffhandRequest.path.c_str());
            }
          }
        }
        tf2::native::ViewModelDrawState vmAttachState{};
        vmAttachState.enabled = false;
        if (weaponDrawState.enabled && !vmWeaponExtras.attachedModelVm.empty()) {
          if (viewModelWeaponAttachPath != vmWeaponExtras.attachedModelVm) {
            viewModelWeaponAttachPath = vmWeaponExtras.attachedModelVm;
            viewModelWeaponAttachRequest = tf2::native::buildViewModelCompanionRequest(
              assets, viewModelWeaponAttachPath,
              viewModelLeftHand ? tf2::native::ViewModelHand::Left : tf2::native::ViewModelHand::Right,
              state.fov);
            viewModelWeaponAttachUploaded = false;
            if (viewModelWeaponAttachRequest.status == tf2::native::ViewModelStatus::Ok) {
              uploadViewModelMaterials(renderer, viewModelWeaponAttachRequest.materials, viewModelFlatColor, interactivePlayback);
              const auto attachRanges = viewModelDrawRangesFor(viewModelWeaponAttachRequest, viewModelFlatColor, viewModelMaterialSlotOverride);
              viewModelWeaponAttachUploaded = !attachRanges.empty()
                && renderer.uploadViewModelAttachmentMesh(viewModelWeaponAttachRequest.mesh.vertices, attachRanges);
            }
          }
          if (viewModelWeaponAttachUploaded) {
            vmAttachState = weaponDrawState;
            vmAttachState.enabled = true;
            vmAttachState.skinningEnabled = false;
            vmAttachState.skinBoneOffset = 0;
            vmAttachState.boneCount = 0;
            const std::uint32_t attachFamCount = std::max<std::uint32_t>(1u,
              std::min<std::uint32_t>(viewModelWeaponAttachRequest.skinFamilies.skinFamilyCount,
                static_cast<std::uint32_t>(tf2::native::kViewModelSkinFamilyVariants)));
            const std::uint32_t reqAttachSkin = vmWeaponExtras.attachedSkinOverride >= 0
              ? static_cast<std::uint32_t>(vmWeaponExtras.attachedSkinOverride)
              : (ownerTeam == 3u ? 1u : 0u);
            vmAttachState.skinFamily = reqAttachSkin < attachFamCount ? reqAttachSkin : 0u;
            if (!viewModelIdentityBones && poseAvailable && viewModelApplyAnimation
                && !viewModelWeaponAttachRequest.bones.empty()) {
              std::vector<tf2::native::WearableBoneBinding> attachBindings;
              attachBindings.reserve(viewModelWeaponAttachRequest.bones.size());
              for (const auto& b : viewModelWeaponAttachRequest.bones) {
                attachBindings.push_back({b.name, b.parent, b.poseToBone, b.poseToBoneValid});
              }
              std::vector<std::string> armNames;
              armNames.reserve(drawnRequest.bones.size());
              for (const auto& b : drawnRequest.bones) armNames.push_back(b.name);
              const auto am = tf2::native::buildWearableBoneMatrices(
                attachBindings, armNames, outcome.boneModelMatrices);
              if (am.ownerPoseAvailable && am.mergedBones > 0 && am.matrices.size() == attachBindings.size()) {
                if (combinedSkinMatrices.empty()) combinedSkinMatrices = *skinMatrices;
                vmAttachState.skinBoneOffset = static_cast<std::uint32_t>(combinedSkinMatrices.size());
                vmAttachState.boneCount = static_cast<std::uint32_t>(am.matrices.size());
                combinedSkinMatrices.insert(combinedSkinMatrices.end(), am.matrices.begin(), am.matrices.end());
                skinMatrices = &combinedSkinMatrices;
                vmAttachState.skinningEnabled = true;
              }
            }
          }
        }
        const bool poseUploaded = !viewModelIdentityBones && viewModelApplyAnimation
          && (poseAvailable || offhandBoneCount > 0 || vmAttachState.boneCount > 0) && renderer.uploadViewModelBones(*skinMatrices);
        renderer.setViewModelOffhandPose(offhandBoneOffset, poseUploaded ? offhandBoneCount : 0);
        if (viewModelIdentityBones) {
          // The identity-bone instrument owns the pass state. It uploads one
          // matrix per bone at reload so the skinning branch runs without moving
          // the bind pose, and T2's byte-identical frame pair is what that
          // measures. Letting this block clear the table would silently disable
          // it: the first run of viewmodel-contract-check.sh after the wiring read
          // `vmident skinning=0 boneTableCoverage=0/0` and lost seven assertions
          // that way. `state` is a copy of the base state, so doing nothing here
          // *is* leaving the instrument alone -- and the contract reading is still
          // reported on the same frame, which is why the two are separate fields.
        } else if (poseAvailable && poseUploaded) {
          // All-or-nothing, the same rule the pass applies to the entity path: a
          // pose that cannot be uploaded leaves the bind pose in place rather than
          // a half-updated table.
          state.skinningEnabled = true;
          state.boneCount = static_cast<std::uint32_t>(outcome.skinMatrices.size());
          state.animationApplied = true;
          // N18 P2: the grip frame follows the pose. `boneModelMatrices` is the
          // same table the upload above consumed -- one row-major bone frame per
          // bone -- so it is indexed by the name the base state resolved: no
          // remap, no second solve. The base state carries the REST frame, and
          // `state` is a copy of it at the top of this block, which is what
          // restores that rest frame on any frame that applies no pose.
          if ((state.weaponAttachBone || state.weaponPreferMatchingGrip)
              && (state.gripBoneValid || state.gripHandValid)
              && outcome.boneModelMatrices.size() == drawnRequest.bones.size()) {
            const std::string handBoneName = state.leftHand ? "bip_hand_L" : "bip_hand_R";
            for (std::size_t boneIndex = 0; boneIndex < drawnRequest.bones.size(); ++boneIndex) {
              const std::string& boneName = drawnRequest.bones[boneIndex].name;
              if (state.gripBoneValid && boneName == state.gripBoneName) {
                state.gripBoneWorld = outcome.boneModelMatrices[boneIndex];
              }
              if (state.gripHandValid && boneName == handBoneName) {
                state.gripHandWorld = outcome.boneModelMatrices[boneIndex];
              }
            }
          }
          ++viewModelAnimationStats.posesApplied;
        } else {
          // No table behind a pose that is not applied. Without this the previous
          // frame's upload stays in the pass's count and `boneTableCoverage` reads
          // `45/0` -- a pair the pass never compared, because it only compares when
          // skinningEnabled is set.
          state.skinningEnabled = false;
          state.boneCount = 0;
          state.animationApplied = false;
          if (!poseUploaded) renderer.clearViewModelBones();
        }
        // WHERE THE POSE ACTUALLY PUTS THE MESH. The pass frames the model from
        // the bounding box of the vertices that were uploaded, and that box
        // describes the bind pose. Applying a pose does not move the box; it
        // moves the geometry inside it, so a frame that looks framed in the
        // bind pass can be a camera inside the mesh once the pose is applied.
        // Measured here, on the same vertices and the same matrices that were
        // just uploaded, so the number describes the draw rather than a second
        // model of it.
        tf2::native::ViewModelPoseExtent poseExtent;
        if (!interactivePlayback && state.animationApplied && state.skinningEnabled) {
          poseExtent = tf2::native::measureViewModelPoseExtent(
            drawnRequest.mesh.vertices, outcome.skinMatrices, state.boneCount);
          traceFmt("gpu: viewmodel pose extent bindCenter=(%.3f,%.3f,%.3f) bindRadius=%.3f "
            "posedCenter=(%.3f,%.3f,%.3f) posedRadius=%.3f centerShift=%.3f vertices=%zu posedVertices=%zu "
            "nonFinite=%zu maxDisplacement=%.3f valid=%d reason=%s",
            poseExtent.bindCenter[0], poseExtent.bindCenter[1], poseExtent.bindCenter[2],
            static_cast<double>(poseExtent.bindRadius),
            poseExtent.posedCenter[0], poseExtent.posedCenter[1], poseExtent.posedCenter[2],
            static_cast<double>(poseExtent.posedRadius),
            static_cast<double>(poseExtent.centerShift), poseExtent.vertices,
            poseExtent.posedVertices, poseExtent.nonFinite,
            static_cast<double>(poseExtent.maxDisplacement),
            poseExtent.posedValid ? 1 : 0,
            poseExtent.reason.empty() ? "-" : poseExtent.reason.c_str());
        }
        if (tf2::native::main_internal::g_cliGameplayFx && g_gameplayFxReadingValid
            && (tf2::native::main_internal::g_cliGameplayFxParts
                & tf2::native::main_internal::kGameplayFxPartCloak) != 0u
            && sceneTickResolved && g_playback.tickRate > 0.0) {
          const int owner = useObservedViewModel ? observedPlayer : animationInput.ownerEntity;
          if (const auto* player = g_gameplayFxReading.player(owner); player && player->spy) {
            const float invis = tf2::native::spyCloakInvisibility(*player,
              resolvedSceneTick / g_playback.tickRate);
            const bool blink = (player->cond[0] & (1u << tf2::native::kFxCondStealthedBlink)) != 0u;
            state.cloakOpacity = 1.0f - tf2::native::spyViewModelInvisibility(invis, blink);
            weaponDrawState.cloakOpacity = state.cloakOpacity;
            if (state.cloakOpacity < 1.0f) {
              traceFmt("cloak: viewmodel tick=%d owner=%d opacity=%.4f",
                resolvedSceneTick, owner, state.cloakOpacity);
            }
          }
        }
        renderer.setViewModelState(state);
        // The second draw request's state, set in the same breath as the arms'
        // so a frame can never draw the body with a stale state. Its `enabled`
        // was already derived from what is in the weapon slot, and its reason is
        // empty exactly when the body is drawable -- the pass reports its own
        // refusal otherwise (see drawViewModel).
        if (!state.animationApplied) weaponDrawState.skinningEnabled = false;
        if (medigun && useObservedViewModel && state.enabled && weaponDrawState.enabled
            && g_gameplayFxReadingValid) {
          const auto activeHealing = std::find_if(g_gameplayFxReading.mediguns.begin(),
            g_gameplayFxReading.mediguns.end(), [&](const tf2::native::FxMedigun& gun) {
              return gun.owner == observedPlayer && gun.entity == viewModelWeaponBody.lastWeaponEntity
                && gun.healing && gun.target >= 0 && (!gun.ownerActiveKnown || gun.ownerActive);
            });
          if (activeHealing != g_gameplayFxReading.mediguns.end()) {
            const auto& attachments = viewModelWeaponBody.request.attachments;
            for (const auto& attachment : attachments) {
              if (attachment.name != "muzzle" || attachment.bone < 0
                  || static_cast<std::size_t>(attachment.bone) >= weaponBones.size()
                  || attachment.status == tf2::native::ViewModelAttachmentStatus::Invalid) continue;
              std::array<float, 12> rest{};
              if (!viewModelBoneRestModelMatrix(weaponBones[attachment.bone], rest)) break;
              auto& muzzle = weaponDrawState.healingMuzzle;
              for (std::size_t axis = 0; axis < muzzle.size(); ++axis) {
                const auto row = axis * 4u;
                muzzle[axis] = rest[row + 3] + rest[row] * attachment.origin[0]
                  + rest[row + 1] * attachment.origin[1] + rest[row + 2] * attachment.origin[2];
              }
              if (weaponDrawState.skinningEnabled) {
                const auto offset = static_cast<std::size_t>(weaponDrawState.skinBoneOffset);
                const auto& skin = combinedSkinMatrices[offset + static_cast<std::size_t>(attachment.bone)];
                const auto bindPoint = muzzle;
                for (std::size_t axis = 0; axis < muzzle.size(); ++axis) {
                  muzzle[axis] = skin[12u + axis] + skin[axis] * bindPoint[0]
                    + skin[4u + axis] * bindPoint[1] + skin[8u + axis] * bindPoint[2];
                }
              }
              if (std::all_of(muzzle.begin(), muzzle.end(), [](float v) { return std::isfinite(v); })) {
                weaponDrawState.healingBeamOwner = observedPlayer;
              }
              break;
            }
          }
        }
        if (viewModelCompanion.loading) weaponDrawState.enabled = false;
        renderer.setViewModelWeaponState(weaponDrawState);
        if (viewModelCompanion.loading || !weaponDrawState.enabled) vmAttachState.enabled = false;
        renderer.setViewModelAttachmentState(vmAttachState);
        if (interactivePlayback && state.enabled && medicArms) {
          traceFmt("workspace: medic tick=%d owner=%d team=%d bluSkin=%d medigun=%d weaponSkinning=%d beamOwner=%d",
            g_playback.tick, observedPlayer, hudState.team, state.useBluSkin ? 1 : 0, medigun ? 1 : 0,
            weaponDrawState.skinningEnabled ? 1 : 0, weaponDrawState.healingBeamOwner);
        }
        ++viewModelAnimationStats.observations;
        if (lookup.input.entityPresent) ++viewModelAnimationStats.entitiesFound;
        if (lookup.input.hasSequence) ++viewModelAnimationStats.sequencesFound;
        if (lookup.input.hasCycle) ++viewModelAnimationStats.cyclesFound;
        if (outcome.entityModelMatchesDrawn) ++viewModelAnimationStats.modelMatches;
        else ++viewModelAnimationStats.modelMismatch;
        if (outcome.sequenceInRange) ++viewModelAnimationStats.sequenceInRange;
        if (companionDrawn) ++viewModelAnimationStats.companionFrames;
        switch (outcome.status) {
          case tf2::native::ViewModelAnimationStatus::Ok:
            ++viewModelAnimationStats.okPoses; break;
          case tf2::native::ViewModelAnimationStatus::SequenceOutOfRange:
            ++viewModelAnimationStats.outOfRange; break;
          case tf2::native::ViewModelAnimationStatus::BoneMismatch:
            ++viewModelAnimationStats.boneMismatch; break;
          default:
            ++viewModelAnimationStats.missing; break;
        }
        if (lookup.input.hasSequence) {
          if (viewModelAnimationStats.minSequence < 0
              || lookup.input.sequence < viewModelAnimationStats.minSequence) {
            viewModelAnimationStats.minSequence = lookup.input.sequence;
          }
          if (lookup.input.sequence > viewModelAnimationStats.maxSequence) {
            viewModelAnimationStats.maxSequence = lookup.input.sequence;
          }
          if (viewModelAnimationStats.lastSequence >= 0
              && viewModelAnimationStats.lastSequence != lookup.input.sequence) {
            ++viewModelAnimationStats.sequenceChanges;
          }
          viewModelAnimationStats.lastSequence = lookup.input.sequence;
        }
        viewModelAnimationStats.lastEntity = lookup.input.entityIndex;
        viewModelAnimationStats.lastEntityModel = lookup.input.entityModelPath;
        viewModelAnimationStats.lastStatus = state.animationStatus;
        viewModelAnimationStats.lastReason = outcome.reason;
        viewModelAnimationStats.lastEntityModelMatchesDrawn = outcome.entityModelMatchesDrawn;
        viewModelAnimationStats.lastBindPose = outcome.bindPose;
        viewModelAnimationStats.lastSequenceAccepted =
          outcome.status == tf2::native::ViewModelAnimationStatus::Ok;
        viewModelAnimationStats.lastSequenceInRange = outcome.sequenceInRange;
        viewModelAnimationStats.lastDrawnModel = drawnRequest.path;
        traceFmt("scene: vmAnim entity=%d sequence=%d entitySequence=%d rate=%.2f cyclePresent=%d model=%s status=%s poseAvailable=%d applied=%d frame=%d/%d entityRule=%s reason=%s owner=%d viewEntity=%d modelIndex=%d drawnModel=%s entityModelMatchesDrawn=%d sequenceInRange=%d bindPose=%d sequenceOverride=%d",
          lookup.input.entityIndex, animationInput.sequence, lookup.input.sequence,
          static_cast<double>(lookup.input.playbackRate), lookup.input.hasCycle ? 1 : 0,
          lookup.input.entityModelPath.empty() ? "-" : lookup.input.entityModelPath.c_str(),
          state.animationStatus.c_str(), poseAvailable ? 1 : 0, state.animationApplied ? 1 : 0,
          outcome.frame, outcome.frameCount,
          lookup.reason.empty() ? "-" : lookup.reason.c_str(),
          outcome.reason.empty() ? "-" : outcome.reason.c_str(),
          animationInput.ownerEntity, animationInput.viewEntity, animationInput.modelIndex,
          drawnRequest.path.empty() ? "-" : drawnRequest.path.c_str(),
          outcome.entityModelMatchesDrawn ? 1 : 0, outcome.sequenceInRange ? 1 : 0,
          outcome.bindPose ? 1 : 0, viewModelSequenceOverride);
        traceFmt("scene: vmAnim summary observations=%zu entities=%zu sequences=%zu cycles=%zu ok=%zu applied=%zu outOfRange=%zu boneMismatch=%zu missing=%zu changes=%zu range=%d..%d lastEntity=%d lastStatus=%s modelMismatch=%zu modelMatches=%zu sequenceInRange=%zu companionFrames=%zu lastDrawnModel=%s",
          viewModelAnimationStats.observations, viewModelAnimationStats.entitiesFound,
          viewModelAnimationStats.sequencesFound, viewModelAnimationStats.cyclesFound,
          viewModelAnimationStats.okPoses, viewModelAnimationStats.posesApplied,
          viewModelAnimationStats.outOfRange,
          viewModelAnimationStats.boneMismatch, viewModelAnimationStats.missing,
          viewModelAnimationStats.sequenceChanges,
          viewModelAnimationStats.minSequence, viewModelAnimationStats.maxSequence,
          viewModelAnimationStats.lastEntity, viewModelAnimationStats.lastStatus.c_str(),
          viewModelAnimationStats.modelMismatch, viewModelAnimationStats.modelMatches,
          viewModelAnimationStats.sequenceInRange,
          viewModelAnimationStats.companionFrames,
          viewModelAnimationStats.lastDrawnModel.empty()
            ? "-" : viewModelAnimationStats.lastDrawnModel.c_str());
        if (g_perfScene.active) {
          if (!g_perfMilestones.armedWatchActive) {
            if (observedPlayer >= 0 && g_perfMilestones.trackedObservedOwner >= 0
                && observedPlayer != g_perfMilestones.trackedObservedOwner) {
              g_perfMilestones.armWatch("observer-switch", observedPlayer);
            } else if (!viewModelWeaponBody.requestedPath.empty()
                && !g_perfMilestones.trackedWeaponPath.empty()
                && viewModelWeaponBody.requestedPath != g_perfMilestones.trackedWeaponPath
                && observedPlayer == g_perfMilestones.trackedObservedOwner) {
              g_perfMilestones.armWatch("weapon-switch", observedPlayer);
            }
          }
          g_perfMilestones.trackedObservedOwner = observedPlayer;
          if (!viewModelWeaponBody.requestedPath.empty()) {
            g_perfMilestones.trackedWeaponPath = viewModelWeaponBody.requestedPath;
          }
          g_perfMilestones.lastObservedOwner = observedPlayer;
          g_perfMilestones.lastVmAnimated = state.animationApplied;
          g_perfMilestones.lastArmsPath = drawnRequest.path;
          g_perfMilestones.lastWeaponPath = viewModelWeaponBody.requestedPath;
        }
      }
