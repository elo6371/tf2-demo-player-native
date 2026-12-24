// Extracted from main.cpp: playback clock init, audio/UI/HUD wiring, and map/entity scene setup.
  stage2BspVpkMs = tf2::native::main_internal::traceNowMs() - stage2BspVpkStartMs;
  const double stage2AudioUiStartMs = tf2::native::main_internal::traceNowMs();
  g_playback.enabled = demoHeader.valid;
  g_playback.endTick = std::max<std::int32_t>(0, demoHeader.ticks);
  g_playback.tick = 0;
  g_playback.paused = startPaused || reviewLauncherImport || (interactivePlayback && g_d2dShellMode);
  if (playbackSpeed > 0.0) {
    // 64x is the ceiling on purpose: the loop steps ONE tick at a time, so a
    // larger multiplier only makes each drawn frame span more ticks without
    // reaching the requested one any sooner.
    g_playback.speed = std::clamp(playbackSpeed, 0.125, 64.0);
  }
  g_playback.reverse = false;
  g_playback.tickRate = tf2::native::demoTickRate(demoHeader);
  // CA-02c: the speed rule compares per-tick distance against units/second.
  g_entityInterpLimits.tickIntervalSeconds =
      g_playback.tickRate > 0.0 ? (1.0 / g_playback.tickRate) : (1.0 / 66.0);
  // D-26 item 2: one tick-indexed phase track per entity slot, built ONCE from
  // the scan's change-only travelled rows. This is the "load-time per-entity
  // track" the remaining D-26 wiring asks for: after this point the draw path
  // calls PhaseTickTrack::phaseAt instead of rebuilding the tick inputs per
  // frame. The track is read-only, so a seek cannot invalidate it and reverse
  // playback reads exactly the row a forward query would have read.
  //
  // The rows are the same ones queryTravelledAt used to read; time-base origin
  // is the recording's first retained row (fixed for the whole recording, as
  // the header requires). A slot whose generation was recycled has had its
  // rows cleared by the sink, so a tick before this lifetime's first row is
  // refused by readPureTrackMotion below rather than borrowing a stranger's
  // distance.
  std::vector<tf2::native::PhaseTickTrack> tickPhaseTracks;
  if (tickPhasePure) {
    const std::size_t phaseSlots = demoNetworkSummary.travelledSeries.size();
    tickPhaseTracks.resize(phaseSlots);
    const std::int32_t phaseFirstTick = demoNetworkSummary.travelledTrackFirstTick >= 0
      ? demoNetworkSummary.travelledTrackFirstTick : 0;
    const float phaseTickRate = static_cast<float>(g_playback.tickRate);
    for (std::size_t slot = 0; slot < phaseSlots; ++slot) {
      tf2::native::SkinnedEntityKind kind = tf2::native::SkinnedEntityKind::Other;
      if (slot < demoNetworkSummary.entityStates.size()) {
        const std::int32_t classId = demoNetworkSummary.entityStates[slot].classId;
        if (classId >= 0
            && static_cast<std::size_t>(classId) < demoNetworkSummary.serverClassSchemas.size()) {
          kind = tf2::native::skinnedEntityKindForClass(
            demoNetworkSummary.serverClassSchemas[static_cast<std::size_t>(classId)].name);
        }
      }
      const tf2::native::TravelledSeries& series = demoNetworkSummary.travelledSeries[slot];
      tickPhaseTracks[slot].configure(phaseFirstTick, phaseTickRate, kind,
                                      static_cast<int>(slot));
      for (const tf2::native::TravelledSample& row : series.rows) {
        tickPhaseTracks[slot].appendTravelled(row.tick, row.travelled);
      }
    }
  }
  tf2::native::SoundEventTimeline soundTimeline;
  // TWO ORIGINS, because a demo carries two tick spaces and they are not the
  // same number:
  //   * `firstPacketTick` is the DATA-PACKET ENTRY tick origin. The command 2
  //     block sequence starts at 1 and advances one per recorded packet; view
  //     samples are keyed in that space. It is NOT the server tick origin. The
  //     old comment claimed it was, because the signon block's entry tick
  //     (10252 on snakewater) looks like a server tick; adding it to playback
  //     put every scene query ~10k ticks before the entity history
  //     ("tick-before-history, states=0"). A scene's server tick now comes from
  //     the per-packet table (demoNetworkSummary.packetServerTicks), never from
  //     an offset, because packets drop.
  //     IT IS PER RECORDING, so no number belongs in this comment.
  //   * `soundOriginTick` is the DEMO ENTRY tick origin, because sound events
  //     are tagged with `entry.tick`. The recorded packets carry their own
  //     counter that starts near zero, so the signon tick is *above* the whole
  //     recording and `max(0, tick - origin)` folds it onto tick 0 -- measured
  //     5555 of 5563 events, i.e. a batch flush on the first frame. Measured
  //     here: 0.
  // They were one variable, so fixing the sounds silently emptied the scene
  // (entity snapshots read `tick-before-history`, states=0). Kept separate and
  // both reported so the next reader cannot repeat that.
  // T63-F1: no fallback to the signon tick. A demo with no command 2 data
  // packet has no data-entry origin at all; the scene clock reports that by
  // name (reason=no-data-packets) instead of silently reverting to the
  // server-connect tick that caused the original defect.
  const std::int32_t firstPacketTick = demoNetworkSummary.firstDataEntryTick;
  // T70: hand the ledger the extent and the data-entry origin. originKnown is
  // false when the demo has no command-2 data packet, which is the same
  // condition the scene clock reports as reason=no-data-packets; the ledger
  // then reports origin-unknown instead of subtracting a made-up offset.
  if (demoHeader.valid) {
    g_playbackControl.setDemo(g_playback.endTick, g_playback.tickRate, firstPacketTick,
      firstPacketTick >= 0, g_playback.paused);
    if (g_playback.speed != 1.0) {
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      request.speed = g_playback.speed;
      request.source = "cli";
      applyPlaybackRequest(request);
    }
  } else {
    g_playbackControl.clear();
  }
  bool soundOriginFound = false;
  const std::int32_t soundOriginTick = tf2::native::firstRecordedPacketTick(demoIndex, soundOriginFound);
  // The placement itself (nameless drop, origin subtraction, scheduling) lives in
  // buildSoundTimeline so the probes that answer "what would the product
  // schedule" cannot re-implement it and disagree; see demo_header.h.
  const tf2::native::SoundTimelineBuildCounts soundBuild = tf2::native::buildSoundTimeline(
    demoNetworkSummary.decodedSoundEvents, soundOriginFound, soundOriginTick, g_playback.tickRate,
    soundTimeline);
  const std::size_t soundEventsRead = soundBuild.read;
  const std::size_t soundEventsUnresolved = soundBuild.unresolved;
  const std::size_t soundEventsUnplaceable = soundBuild.unplaceable;
  const std::size_t soundEventsRefused = soundBuild.refused;
  tf2::native::EntitySnapshotReplay destructionSnapshot;
  std::size_t buildingDestructionEffects = 0;
  {
    struct PendingDestruction {
      std::int32_t tick = 0;
      std::uint16_t entityIndex = 0;
    };
    std::vector<PendingDestruction> pendingDestructions;
    std::vector<tf2::native::ArchivedBuildingQuery> queries;
    for (const auto& event : demoNetworkSummary.gameEvents) {
      if (event.name != "object_destroyed") continue;
      for (const auto& [name, value] : event.fields) {
        if (name != "index") continue;
        tf2::native::SoundPlaybackEvent stop;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), stop.entityIndex);
        if (error == std::errc{} && end == value.data() + value.size()
            && stop.entityIndex > 0 && stop.entityIndex < 2048) {
          if (soundOriginFound && tf2::native::soundEventRelativeTick(event.tick, soundOriginTick, stop.tick)) {
            stop.stopEntity = true;
            soundTimeline.add(stop);
          }
          const auto clock = tf2::native::mapPlaybackTickToServerTick(
            demoNetworkSummary.packetServerTicks, demoNetworkSummary.packetServerTickKnown,
            static_cast<double>(event.tick) - firstPacketTick);
          if (!clock.known || clock.tick <= 0.0) break;
          const auto tick = static_cast<std::int32_t>(clock.tick);
          pendingDestructions.push_back({tick, static_cast<std::uint16_t>(stop.entityIndex)});
          tf2::native::ArchivedBuildingQuery q;
          q.tick = tick - 1;
          q.entityIndex = static_cast<std::uint16_t>(stop.entityIndex);
          queries.push_back(q);
        }
        break;
      }
    }
    tf2::native::resolveArchivedBuildingWorldMatrices(demoNetworkSummary, queries);
    for (std::size_t i = 0; i < queries.size(); ++i) {
      std::array<float, 12> world = queries[i].world;
      bool ok = queries[i].resolved;
      if (!ok) {
        if (!queries[i].fallbackNeeded) continue;
        const auto status = destructionSnapshot.read(demoNetworkSummary, queries[i].tick);
        if (status != tf2::native::EntitySnapshotQueryStatus::Available) continue;
        const auto& states = destructionSnapshot.states();
        const auto entity = static_cast<std::size_t>(queries[i].entityIndex);
        if (entity >= states.size() || states[entity].classId < 0) continue;
        const auto classId = static_cast<std::size_t>(states[entity].classId);
        if (classId >= demoNetworkSummary.serverClassSchemas.size()) continue;
        const auto& type = demoNetworkSummary.serverClassSchemas[classId].name;
        if (type != "CObjectSentrygun" && type != "CObjectDispenser"
            && type != "CObjectTeleporter" && type != "CObjectSapper") continue;
        std::string reason;
        if (!tf2::native::resolveEntityWorldMatrix(states, entity, world, reason)) continue;
        ok = true;
      }
      if (ok) {
        tf2::native::ProjectileTimelineEvent effect;
        effect.tick = pendingDestructions[i].tick;
        effect.className = "BuildingDestroyed";
        effect.hasOwner = true;
        effect.owner = pendingDestructions[i].entityIndex;
        effect.hasOrigin = true;
        effect.origin[0] = world[3];
        effect.origin[1] = world[7];
        effect.origin[2] = world[11] + 16.0f;
        demoNetworkSummary.projectileTimeline.push_back(std::move(effect));
        ++buildingDestructionEffects;
      }
    }
  }
  // Synthesize fallback spatial explosion / objective / uber audio cues when not already present nearby.
  std::size_t soundFallbackAdded = 0u;
  if (soundOriginFound) {
    constexpr std::uint32_t kSyntheticSoundIndex = 0xFFFFu;
    std::unordered_set<std::int32_t> explodeTicks;
    std::unordered_set<std::int32_t> uberTicks;
    std::unordered_set<std::int32_t> captureTicks;
    for (const auto& existing : soundTimeline.events()) {
      if (existing.stop || existing.stopEntity) continue;
      if (existing.name.find("explode") != std::string::npos) {
        explodeTicks.insert(existing.tick);
      }
      if (existing.name.find("medigun_charged") != std::string::npos
          || existing.name.find("invulnerable") != std::string::npos) {
        uberTicks.insert(existing.tick);
      }
      if (existing.name.find("captured") != std::string::npos
          || existing.name.find("scored") != std::string::npos) {
        captureTicks.insert(existing.tick);
      }
    }
    auto hasNearTick = [](const std::unordered_set<std::int32_t>& ticks, std::int32_t t, std::int32_t radius) {
      for (std::int32_t d = -radius; d <= radius; ++d) {
        if (ticks.count(t + d) != 0) return true;
      }
      return false;
    };
    static constexpr const char* kExplodeSfx[3] = {
      "weapons/explode1.wav", "weapons/explode2.wav", "weapons/explode3.wav"
    };
    std::size_t expIdx = 0u;
    for (const auto& te : demoNetworkSummary.tempEntityEvents) {
      if (te.className != "CTETFExplosion" && te.className != "CTEExplosion") continue;
      if (!te.hasOrigin) continue;
      std::int32_t relTick = 0;
      if (!tf2::native::soundEventRelativeTick(te.tick, soundOriginTick, relTick)) continue;
      if (hasNearTick(explodeTicks, relTick, 2)) continue;
      tf2::native::SoundPlaybackEvent ev{};
      ev.tick = relTick;
      ev.soundIndex = kSyntheticSoundIndex;
      ev.soundLevel = 120u;
      ev.name = kExplodeSfx[(expIdx++) % 3u];
      ev.volume = 0.85f;
      ev.skipVoice = false;
      ev.origin[0] = te.origin[0];
      ev.origin[1] = te.origin[1];
      ev.origin[2] = te.origin[2];
      if (soundTimeline.add(std::move(ev))) {
        explodeTicks.insert(relTick);
        ++soundFallbackAdded;
      }
    }
    for (const auto& ge : demoNetworkSummary.gameEvents) {
      const char* cuePath = nullptr;
      float cueVol = 0.72f;
      std::unordered_set<std::int32_t>* seenTicks = nullptr;
      if (ge.name == "teamplay_point_captured") {
        cuePath = "ui/scored.wav";
        cueVol = 0.68f;
        seenTicks = &captureTicks;
      } else if (ge.name == "player_chargedeployed") {
        cuePath = "weapons/medigun_charged.wav";
        cueVol = 0.78f;
        seenTicks = &uberTicks;
      }
      if (!cuePath || !seenTicks) continue;
      std::int32_t relTick = 0;
      if (!tf2::native::soundEventRelativeTick(ge.tick, soundOriginTick, relTick)) continue;
      if (hasNearTick(*seenTicks, relTick, 6)) continue;
      tf2::native::SoundPlaybackEvent ev{};
      ev.tick = relTick;
      ev.soundIndex = kSyntheticSoundIndex;
      ev.name = cuePath;
      ev.volume = cueVol;
      ev.skipVoice = false;
      ev.nonSpatial = true;
      if (soundTimeline.add(std::move(ev))) {
        seenTicks->insert(relTick);
        ++soundFallbackAdded;
      }
    }
  }
  g_activeMapName = demoHeader.mapName;
  if (!g_launcherImport.demo.empty()) { g_activeDemoFilePath = g_launcherImport.demo; if (g_playback.tickBookmarks.empty()) tf2::native::main_internal::loadTickBookmarksSidecar(g_activeDemoFilePath, g_playback.tickBookmarks); }
  soundTimeline.sortByTick();
  traceFmt("map: building destruction effects=%zu", buildingDestructionEffects);
  const tf2::native::SoundKindCounts soundKindCounts = tf2::native::countSoundKinds(soundTimeline);
  // The timeline build, reported before playback starts. Kept separate from the
  // exit summary because a run that is cut short (--capture-frame, a gate
  // timeout) still has a built timeline, and the fields that describe the build
  // are the ones that say whether the demo's sounds were placed at all.
  traceFmt("audio: timeline firstPacketTick=%d soundOriginTick=%d originFound=%d read=%zu scheduled=%zu"
    " unresolved=%zu unplaceable=%zu refused=%zu kinds=w%zu/f%zu/u%zu/o%zu/v%zu/a%zu/m%zu",
    static_cast<int>(firstPacketTick), static_cast<int>(soundOriginTick), soundOriginFound ? 1 : 0,
    soundEventsRead, soundTimeline.size(), soundEventsUnresolved, soundEventsUnplaceable,
    soundEventsRefused, soundKindCounts.weapon, soundKindCounts.footstep, soundKindCounts.uber,
    soundKindCounts.world, soundKindCounts.voice, soundKindCounts.announcer, soundKindCounts.music);
  traceFmt("audio: decode-audit rawDropped=%zu rawPayloadDrop=%zu rawCapDrop=%zu decodeFail=%zu"
    " eventCapDrop=%zu precacheFail=%zu precacheMatch=%zu precacheMiss=%zu fallbackAdded=%zu",
    static_cast<std::size_t>(demoNetworkSummary.rawSoundMessagesDropped),
    static_cast<std::size_t>(demoNetworkSummary.rawSoundMessagesDroppedPayloadTooLarge),
    static_cast<std::size_t>(demoNetworkSummary.rawSoundMessagesDroppedMessageCap),
    static_cast<std::size_t>(demoNetworkSummary.decodedSoundEventFailures),
    static_cast<std::size_t>(demoNetworkSummary.decodedSoundEventCapDrops),
    static_cast<std::size_t>(demoNetworkSummary.soundPrecacheDecodeFailures),
    static_cast<std::size_t>(demoNetworkSummary.decodedSoundResourceMatches),
    static_cast<std::size_t>(demoNetworkSummary.decodedSoundResourceMisses),
    soundFallbackAdded);
  tf2::native::TempEffectTimeline effectTimeline;
  for (const auto& source : demoNetworkSummary.tempEntityEvents) {
    tf2::native::addFireBulletsEvent(source, effectTimeline);
    tf2::native::addExplosionEvent(source, effectTimeline);
    tf2::native::addParticleEvent(source, effectTimeline);
  }
  effectTimeline.sortByTick();
  tf2::native::AudioEventScheduler soundScheduler;
  tf2::native::AudioPlayer hitFeedbackPlayers[2];
  for (auto& player : hitFeedbackPlayers) player.setDeviceId(audioDevice);
  tf2::native::WavPcmData hitFeedbackSounds[2];
  if (!audioDisabled) {
    constexpr const char* paths[] = {"ui/hitsound.wav", "ui/killsound.wav"};
    for (std::size_t sound = 0; sound < std::size(paths); ++sound) {
      for (const auto& archive : soundArchives) {
        tf2::native::SoundResource resource;
        if (tf2::native::readSoundResource(*archive, paths[sound], resource)
            && tf2::native::wavPcmIsPlayable(resource.wav)) {
          hitFeedbackSounds[sound] = std::move(resource.wav);
          hitFeedbackSounds[sound].stereoFloatCache =
            tf2::native::buildStereoFloatSamples(hitFeedbackSounds[sound]);
          break;
        }
      }
      traceFmt("audio: pov-feedback asset=%s loaded=%d", paths[sound], hitFeedbackSounds[sound].valid ? 1 : 0);
    }
  }
  struct PovFeedbackEvent { std::int32_t tick, attacker, victim; bool kill; int damage; bool crit; };
  std::vector<PovFeedbackEvent> povFeedbackEvents;
  if (hitFeedbackSounds[0].valid || hitFeedbackSounds[1].valid) {
    for (const auto& damage : damageEvents) {
      if (damage.playerVictim && damage.attacker > 0 && damage.attacker != damage.victim)
        povFeedbackEvents.push_back({damage.tick, damage.attacker, damage.victim, false, damage.amount, damage.crit || damage.minicrit});
    }
    for (const auto& event : demoNetworkSummary.gameEvents) {
      if (event.name != "player_death") continue;
      int attacker = 0, victim = 0, flags = 0;
      for (const auto& [name, value] : event.fields) {
        int* field = name == "attacker" ? &attacker : name == "userid" ? &victim
          : name == "death_flags" ? &flags : nullptr;
        if (!field) continue;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), *field);
        if (error != std::errc{} || end != value.data() + value.size()) *field = 0;
      }
      if (attacker > 0 && victim > 0 && attacker != victim && (flags & 32) == 0)
        povFeedbackEvents.push_back({event.tick, attacker, victim, true, 0, false});
    }
    std::stable_sort(povFeedbackEvents.begin(), povFeedbackEvents.end(),
      [](const auto& a, const auto& b) { return a.tick < b.tick; });
  }
  soundScheduler.setDeviceId(audioDevice);
  soundScheduler.setSpatialReference(audioSpatialReference);
  if (audioDisabled) {
    // --audio-disabled: the contract is that waveOutOpen is never called. A
    // sink that resolves each event and then answers `skipped` keeps the tick
    // and event accounting running without a device, and it is not the same
    // as --start-paused: pausing stops the scheduler advancing, this only
    // stops the device from being asked. `skipped` is distinct from `failed`,
    // so the readings can tell "no device by policy" from "resource missing".
    soundScheduler.setOutcomeSink([](const tf2::native::WavPcmData&, float, float) {
      return tf2::native::AudioEventScheduler::PlaybackOutcome::skipped;
    });
  }
  struct CachedSoundEntry {
    std::shared_ptr<const tf2::native::WavPcmData> wav;
    std::size_t bytes = 0;
    std::uint64_t lastUsed = 0;
  };
  std::unordered_map<std::string, CachedSoundEntry> soundCache;
  std::unordered_set<std::string> soundMissingCache;
  constexpr std::size_t kSoundCacheLimit = 64u * 1024u * 1024u;
  constexpr std::size_t kSoundCacheEntryLimit = 1024u;
  std::size_t soundCacheBytes = 0;
  std::uint64_t soundCacheClock = 0;
  std::size_t soundResolutionFailures = 0;
  soundScheduler.setSharedResolver([&soundArchives, &soundCache, &soundMissingCache, &soundCacheBytes,
      &soundCacheClock, &soundResolutionFailures](
      const std::string& name, std::shared_ptr<const tf2::native::WavPcmData>& out) {
    const auto cached = soundCache.find(name);
    if (cached != soundCache.end()) {
      cached->second.lastUsed = ++soundCacheClock;
      out = cached->second.wav;
      return true;
    }
    if (soundMissingCache.count(name) != 0) return false;
    std::string failure;
    for (const auto& archive : soundArchives) {
      tf2::native::SoundResource resource;
      // readSoundResource returns decoded PCM for both WAV and MP3; gate on
      // playability rather than codec so decoded MP3 events reach the mixer.
      if (tf2::native::readSoundResource(*archive, name, resource)
          && resource.wav.valid && tf2::native::wavPcmIsPlayable(resource.wav)) {
        auto wavPtr = std::make_shared<tf2::native::WavPcmData>(std::move(resource.wav));
        wavPtr->stereoFloatCache = tf2::native::buildStereoFloatSamples(*wavPtr);
        const std::size_t entryBytes = wavPtr->pcm.size()
          + (wavPtr->stereoFloatCache ? wavPtr->stereoFloatCache->size() * sizeof(float) : 0u);
        if (entryBytes <= kSoundCacheLimit) {
          // Evict least-recently-used entries so long demos never hit a permanent
          // cache ceiling that forces synchronous VPK re-reads on the render thread.
          while (!soundCache.empty()
              && (soundCache.size() >= kSoundCacheEntryLimit
                  || entryBytes > kSoundCacheLimit - soundCacheBytes)) {
            auto victim = soundCache.begin();
            for (auto it = std::next(soundCache.begin()); it != soundCache.end(); ++it) {
              if (it->second.lastUsed < victim->second.lastUsed) victim = it;
            }
            soundCacheBytes -= victim->second.bytes;
            soundCache.erase(victim);
          }
          soundCache.emplace(name, CachedSoundEntry{wavPtr, entryBytes, ++soundCacheClock});
          soundCacheBytes += entryBytes;
        }
        out = std::move(wavPtr);
        return true;
      }
      if (!resource.archivePath.empty()) {
        failure = resource.error.empty() ? "PCM format is not playable" : std::move(resource.error);
      }
    }
    if (soundResolutionFailures < 64) {
      ++soundResolutionFailures;
      traceFmt("audio: resource-refused name=%s reason=%s", name.c_str(),
        failure.empty() ? "sound not found in registered VPK archives" : failure.c_str());
    }
    if (soundMissingCache.size() < 2048u) soundMissingCache.insert(name);
    return false;
  });
  // T31: one line per MP3 event that reached a playback decision. Without it
  // the MP3 chain is only readable as totals, and an MP3 event is one
  // eventsSeen like any other -- a build that stopped decoding MP3 moves no
  // total at all. These lines are the per-event record the gate joins against
  // the content map (tick/index/path) and against the null-sink vs device runs
  // (outcome). Only MP3 is printed: printing every event would bury the record
  // under thousands of lines. The codec tested here is the one the resolver
  // actually produced (WavPcmData::codec), not a guess from the name.
  soundScheduler.setContentObserver([&](const tf2::native::SoundPlaybackEvent& event,
      const tf2::native::WavPcmData& wav, const char* outcomeName) {
    if (wav.codec != tf2::native::SoundCodec::Mp3) return;
    traceFmt("audio: mp3 tick=%d index=%u name=%s pcmBytes=%zu rate=%u channels=%u bits=%u"
      " seconds=%.3f outcome=%s",
      static_cast<int>(event.tick), static_cast<unsigned>(event.soundIndex), event.name.c_str(),
      static_cast<std::size_t>(wav.pcm.size()), static_cast<unsigned>(wav.sampleRate),
      static_cast<unsigned>(wav.channels), static_cast<unsigned>(wav.bitsPerSample),
      tf2::native::wavDurationSeconds(wav), outcomeName);
  });
  std::wstring demoSuffix;
  if (!commandDemo.empty()) {
    if (demoHeader.valid) {
      const auto recording = tf2::native::classifyDemoRecording(demoHeader, demoNetworkSummary);
      g_recordingClassification = recording;
      tf2::native::main_internal::hudSetRecordingClassification(recording);
      g_entityHistoryGapCount = demoNetworkSummary.entityHistoryGapEvents
        + (demoNetworkSummary.entityHistoryHasGap && demoNetworkSummary.entityHistoryGapEvents == 0 ? 1u : 0u);
      const char* typeName = recording.label;
      demoSuffix = L" | Demo: " + std::wstring(demoHeader.mapName.begin(), demoHeader.mapName.end())
        + L" " + std::wstring(typeName, typeName + std::strlen(typeName))
        + L" ticks=" + std::to_wstring(demoHeader.ticks)
        + L" commands=" + std::to_wstring(demoIndex.commandCount)
        + L" packets=" + std::to_wstring(demoIndex.packetCount)
        + L" serverinfo=" + std::to_wstring(demoNetworkSummary.serverInfoCount)
        + L" signon=" + std::to_wstring(demoNetworkSummary.signonStateCount)
        + L" state=" + std::to_wstring(demoNetworkSummary.lastSignonState)
        + L" classes=" + std::to_wstring(demoNetworkSummary.serverClassCount)
        + L" setview=" + std::to_wstring(demoNetworkSummary.setViewCount)
        + L" viewent=" + std::to_wstring(demoNetworkSummary.lastViewEntity)
        + L" nettick=" + std::to_wstring(demoNetworkSummary.netTickCount)
        + L" print=" + std::to_wstring(demoNetworkSummary.printCount)
        + L" setconvar=" + std::to_wstring(demoNetworkSummary.setConVarCount)
        + L" convars=" + std::to_wstring(demoNetworkSummary.setConVarPairCount)
        + L" temp=" + std::to_wstring(demoNetworkSummary.tempEntitiesCount)
        + L" teheaders=" + std::to_wstring(demoNetworkSummary.tempEventHeadersDecoded)
        + L" tefail=" + std::to_wstring(demoNetworkSummary.tempEventDecodeFailures)
        + L" teprops=" + std::to_wstring(demoNetworkSummary.tempPropDecodedCount)
        + L" teproj=" + std::to_wstring(demoNetworkSummary.tempClientProjectileCount)
        + L" teparticle=" + std::to_wstring(demoNetworkSummary.tempParticleEffectCount)
        + L" teexplosion=" + std::to_wstring(demoNetworkSummary.tempExplosionCount)
        + L" tebullets=" + std::to_wstring(demoNetworkSummary.tempFireBulletsCount)
        + L" teanim=" + std::to_wstring(demoNetworkSummary.tempPlayerAnimEventCount)
        + L" tefbhits=" + std::to_wstring(demoNetworkSummary.tempFireBulletsFieldHits)
        + L" tepehits=" + std::to_wstring(demoNetworkSummary.tempParticleEffectFieldHits)
        + L" teexhits=" + std::to_wstring(demoNetworkSummary.tempExplosionFieldHits)
        + L" teanimhits=" + std::to_wstring(demoNetworkSummary.tempPlayerAnimEventFieldHits)
        + L" tecached=" + std::to_wstring(demoNetworkSummary.tempEntityEvents.size())
        + L" projectileTimeline=" + std::to_wstring(demoNetworkSummary.projectileTimeline.size())
        + L" assetRefs=" + std::to_wstring(demoNetworkSummary.assetReferences.size())
        + L" modelKnown=" + std::to_wstring(demoNetworkSummary.assetModelIndexKnown)
        + L" weaponKnown=" + std::to_wstring(demoNetworkSummary.assetWeaponKnown)
        + L" itemKnown=" + std::to_wstring(demoNetworkSummary.assetItemDefKnown)
        + L" paintKnown=" + std::to_wstring(demoNetworkSummary.assetPaintKitKnown)
        + L" skinKnown=" + std::to_wstring(demoNetworkSummary.assetSkinKnown)
        + L" qualityKnown=" + std::to_wstring(demoNetworkSummary.assetQualityKnown)
        + L" modelPathKnown=" + std::to_wstring(demoNetworkSummary.assetModelPathKnown)
        + L" weaponClassKnown=" + std::to_wstring(demoNetworkSummary.assetWeaponClassKnown)
        + L" assetUnknown=" + std::to_wstring(demoNetworkSummary.assetIdentityUnknown)
        + L" modelLoose=" + std::to_wstring(modelLooseHits)
        + L" modelVpk=" + std::to_wstring(modelVpkHits)
        + L" modelPathUnknown=" + std::to_wstring(modelUnknownPaths)
        + L" schema=" + std::wstring(itemSchemaStatus.begin(), itemSchemaStatus.end())
        + L" schemaHits=" + std::to_wstring(itemSchemaHits)
        + L" schemaMiss=" + std::to_wstring(itemSchemaMisses)
        + L" tempevents=" + std::to_wstring(demoNetworkSummary.tempEventCount)
        + L" sounds=" + std::to_wstring(demoNetworkSummary.soundMessageCount)
        + L" soundevents=" + std::to_wstring(demoNetworkSummary.soundEventCount)
        + L" sounddecoded=" + std::to_wstring(demoNetworkSummary.decodedSoundEvents.size())
        + L" sounddecodefail=" + std::to_wstring(demoNetworkSummary.decodedSoundEventFailures)
        + L" soundprecache=" + std::to_wstring(demoNetworkSummary.soundPrecache.size())
        + L" soundtablefail=" + std::to_wstring(demoNetworkSummary.soundPrecacheDecodeFailures)
        + L" soundtableid=" + std::to_wstring(demoNetworkSummary.soundPrecacheTableId)
        + L" soundupdates=" + std::to_wstring(demoNetworkSummary.soundPrecacheUpdateCount)
        + L" updateentries=" + std::to_wstring(demoNetworkSummary.lastStringTableUpdateEntries)
        + L" updatebits=" + std::to_wstring(demoNetworkSummary.lastStringTableUpdateBits)
        + L" soundupdate=" + std::to_wstring(demoNetworkSummary.lastStringTableUpdateId)
        + L" updateids=" + (demoNetworkSummary.stringTableUpdateIds.empty() ? L"" : std::to_wstring(demoNetworkSummary.stringTableUpdateIds.front()))
        + L" soundmatch=" + std::to_wstring(demoNetworkSummary.decodedSoundResourceMatches)
        + L" soundmiss=" + std::to_wstring(demoNetworkSummary.decodedSoundResourceMisses)
        + L" voice=" + std::to_wstring(demoNetworkSummary.voiceDataCount)
        + L" updates=" + std::to_wstring(demoNetworkSummary.updateStringTableCount)
        + L" entities=" + std::to_wstring(demoNetworkSummary.packetEntitiesCount)
        + L" entityupdates=" + std::to_wstring(demoNetworkSummary.packetEntityUpdates)
        + L" entityheaders=" + std::to_wstring(demoNetworkSummary.packetEntityHeaderUpdates)
        + L" enters=" + std::to_wstring(demoNetworkSummary.packetEntityEnterCount)
        + L" preserves=" + std::to_wstring(demoNetworkSummary.packetEntityPreserveCount)
        + L" leaves=" + std::to_wstring(demoNetworkSummary.packetEntityLeaveCount)
        + L" deletes=" + std::to_wstring(demoNetworkSummary.packetEntityDeleteCount)
        + L" entityfail=" + std::to_wstring(demoNetworkSummary.packetEntityDecodeFailures)
        + L" epmiss=" + std::to_wstring(demoNetworkSummary.entityPropMissingTableFailures)
        + L" epidx=" + std::to_wstring(demoNetworkSummary.entityPropIndexFailures)
        + L" epval=" + std::to_wstring(demoNetworkSummary.entityPropValueFailures)
        + L" epfirst=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureTick)
        + L" epent=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureEntity)
        + L" epclass=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureClass)
        + L" epidx0=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureIndex)
        + L" epstage=" + std::wstring(demoNetworkSummary.firstEntityPropFailureStage.begin(), demoNetworkSummary.firstEntityPropFailureStage.end())
        + L" epname=" + std::wstring(demoNetworkSummary.firstEntityPropFailureName.begin(), demoNetworkSummary.firstEntityPropFailureName.end())
        + L" eptype=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureType)
        + L" epflags=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureFlags)
        + L" epbits=" + std::to_wstring(demoNetworkSummary.firstEntityPropFailureBits)
        + L" netraw=" + (demoNetworkSummary.lastNetworkTickRawValid ? std::to_wstring(demoNetworkSummary.lastNetworkTickRaw) : L"-1")
        + L" tefirst=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailureTick)
        + L" teclass=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailureClass)
        + L" tebits=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailurePayloadBits)
        + L" testage=" + std::wstring(demoNetworkSummary.firstTempEntityFailureStage.begin(), demoNetworkSummary.firstTempEntityFailureStage.end())
        + L" tename=" + std::wstring(demoNetworkSummary.firstTempEntityFailureName.begin(), demoNetworkSummary.firstTempEntityFailureName.end())
        + L" tetype=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailureType)
        + L" teflags=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailureFlags)
        + L" tepropbits=" + std::to_wstring(demoNetworkSummary.firstTempEntityFailureBits)
        + L" epstate=" + std::to_wstring(demoNetworkSummary.entityUnknownStateFailures)
        + L" ephdr=" + std::to_wstring(demoNetworkSummary.entityUpdateHeaderFailures)
        + L" base=" + std::to_wstring(demoNetworkSummary.instanceBaselineEntryCount)
        + L" baseok=" + std::to_wstring(demoNetworkSummary.instanceBaselineAppliedCount)
        + L" basemiss=" + std::to_wstring(demoNetworkSummary.instanceBaselineLookupMisses)
        + L" baseapplyfail=" + std::to_wstring(demoNetworkSummary.instanceBaselineApplyFailures)
        + L" basefirst=" + std::to_wstring(demoNetworkSummary.firstInstanceBaselineClassId)
        + L" baselook=" + std::to_wstring(demoNetworkSummary.firstInstanceBaselineLookupClassId)
        + L" basetable=" + (demoNetworkSummary.firstInstanceBaselineLookupHasTable ? L"1" : L"0")
        + L" baseentry=" + (demoNetworkSummary.firstInstanceBaselineLookupHasEntry ? L"1" : L"0")
        + L" baseapplied=" + (demoNetworkSummary.firstInstanceBaselineLookupApplied ? L"1" : L"0")
        + L" baseclass=" + std::to_wstring(demoNetworkSummary.firstInstanceBaselineClassId)
        + L" basefail=" + std::to_wstring(demoNetworkSummary.instanceBaselineDecodeFailures)
        + L" basezip=" + std::to_wstring(demoNetworkSummary.instanceBaselineCompressedCount)
        + L" basemagic=" + std::to_wstring(demoNetworkSummary.instanceBaselineMagic)
        + L" basec=" + std::to_wstring(demoNetworkSummary.instanceBaselineCompressedBytes)
        + L" based=" + std::to_wstring(demoNetworkSummary.instanceBaselineDecompressedBytes)
        + L" active=" + std::to_wstring(demoNetworkSummary.activeEntityCount)
        + L" activeMax=" + std::to_wstring(demoNetworkSummary.maxActiveEntityCount)
        + L" histEvents=" + std::to_wstring(demoNetworkSummary.entityHistoryEvents.size())
        + L" histCheckpoints=" + std::to_wstring(demoNetworkSummary.entityHistoryCheckpoints.size())
        + L" histDropped=" + std::to_wstring(demoNetworkSummary.entityHistoryDroppedPackets)
        + L" histDeltaMiss=" + std::to_wstring(demoNetworkSummary.entityHistoryDeltaBaseMisses)
        + L" histGap=" + (demoNetworkSummary.entityHistoryHasGap ? L"1" : L"0")
        + L" eventlists=" + std::to_wstring(demoNetworkSummary.gameEventListCount)
        + L" events=" + std::to_wstring(demoNetworkSummary.gameEventCount)
        + L" eventdefs=" + std::to_wstring(demoNetworkSummary.gameEventDefinitionsParsed)
        + L" eventdecoded=" + std::to_wstring(demoNetworkSummary.gameEventDecoded)
        + L" eventfail=" + std::to_wstring(demoNetworkSummary.gameEventDecodeFailures)
        + L" eventunknown=" + std::to_wstring(demoNetworkSummary.gameEventUnknownId)
        + L" usermsg=" + std::to_wstring(demoNetworkSummary.userMessageCount)
        + L" prefetch=" + std::to_wstring(demoNetworkSummary.prefetchCount)
        + L" stringcmd=" + std::to_wstring(demoNetworkSummary.stringCommandCount)
        + L" fixangle=" + std::to_wstring(demoNetworkSummary.fixAngleCount)
        + L" cvar=" + std::to_wstring(demoNetworkSummary.getCvarValueCount)
        + L" entitymsg=" + std::to_wstring(demoNetworkSummary.entityMessageCount)
        + L" sendtables=" + std::to_wstring(demoNetworkSummary.sendTableCount)
        + L" dtables=" + std::to_wstring(demoNetworkSummary.dataTableDefinitionCount)
        + L" dtprops=" + std::to_wstring(demoNetworkSummary.dataTablePropCount)
        + L" flatprops=" + std::to_wstring(demoNetworkSummary.dataTableFlattenedPropCount)
        + L" dtclasses=" + std::to_wstring(demoNetworkSummary.dataTableServerClassCount)
        + L" unknown0=" + (demoNetworkSummary.unknownMessageTypes.empty() ? L"" : std::to_wstring(demoNetworkSummary.unknownMessageTypes.front()))
        + L" tables=" + std::to_wstring(demoNetworkSummary.stringTableCount)
        + L" table0=" + (demoNetworkSummary.stringTableNames.empty() ? L"" : std::wstring(demoNetworkSummary.stringTableNames.front().begin(), demoNetworkSummary.stringTableNames.front().end()))
        + L" servermap=" + std::wstring(demoNetworkSummary.serverMap.begin(), demoNetworkSummary.serverMap.end())
        + L" stv=" + (demoNetworkSummary.serverInfoHltv ? L"1" : L"0")
        + L" replaybit=" + (demoNetworkSummary.serverInfoReplayBit ? L"1" : L"0")
        + L" views=" + std::to_wstring(demoNetworkSummary.viewSamples.size());
    } else {
      demoSuffix = L" | Demo error: " + std::wstring(demoHeader.error.begin(), demoHeader.error.end());
    }
  }
  const std::string lightmapStateNarrow = tf2::native::BspParser::lightmapModeName(displayMap.lightmapMode);
  const std::wstring lightmapState(lightmapStateNarrow.begin(), lightmapStateNarrow.end());
  const std::wstring lightmapTone = displayMap.lightmapMode == tf2::native::BspLightmapMode::RgbExp32 ? L" tone=ldr-clamp" : L"";
  const std::wstring title = assets.valid()
    ? std::wstring(tf2::native::uiText(tf2::native::UiTextId::TfConnectedTitle)) + assets.tfDirectory.wstring()
      + L" [VPK entries: " + std::to_wstring(indexedVpkEntries)
      + (refusedVpkCount ? (L", VPK refused: " + std::to_wstring(refusedVpkCount)) : std::wstring())
      + L", VTF: " + (displayWidth ? std::to_wstring(displayWidth) + L"x" + std::to_wstring(displayHeight) : L"fallback")
      + L", VMT: " + (displayShader.empty() ? L"unparsed" : std::wstring(displayShader.begin(), displayShader.end()))
      + L"/" + (displayBaseTexture.empty() ? L"no base texture" : std::wstring(displayBaseTexture.begin(), displayBaseTexture.end()))
      + L", BSP: " + (displayMap.valid ? std::to_wstring(displayMap.triangleCount) + L" tris" : (L"invalid/" + std::wstring(displayMap.error.begin(), displayMap.error.end())))
      + L", lightmap: samples=" + std::to_wstring(displayMap.lightmapSampleCount)
      + L" faces=" + std::to_wstring(displayMap.lightmapFaceCount)
      + L" tris=" + std::to_wstring(displayMap.lightmapTriangleCount)
      + L" bytes=" + std::to_wstring(displayMap.lightmapBytes)
      + L" state=" + lightmapState + lightmapTone
      + L" atlas=" + std::to_wstring(displayMap.lightmapAtlasWidth) + L"x" + std::to_wstring(displayMap.lightmapAtlasHeight)
      + L", mapmat: " + (mapMaterialName.empty() ? L"none" : std::wstring(mapMaterialName.begin(), mapMaterialName.end()))
      + L", deps: base2=" + (mapBaseTexture2Declared ? (mapBaseTexture2Found ? L"ok" : L"missing") : L"none")
      + L" bump=" + (mapBumpMapDeclared ? (mapBumpMapFound ? L"ok" : L"missing") : L"none")
      + L", maptex: " + (mapWidth ? std::to_wstring(mapWidth) + L"x" + std::to_wstring(mapHeight) : L"fallback") + L"]"
    : (commandTfRoot.empty()
        ? std::wstring(tf2::native::uiText(tf2::native::UiTextId::TfNotFoundTitle))
        : std::wstring(tf2::native::uiText(tf2::native::UiTextId::TfNotFoundPrefix)) + commandTfRoot.wstring());
  const std::wstring titleBase = title + demoSuffix;
  auto entitySnapshotStatus = tf2::native::EntitySnapshotQueryStatus::NoHistory;
  // How far behind the requested tick the drawn snapshot is. Non-zero means the
  // entity picture is frozen at an older snapshot, so this is the number that
  // says whether what is on screen is tick-exact -- without it `entity=checkpoint`
  // reads the same for a 5-tick-old snapshot and a 13-minute-old one.
  std::int32_t entitySnapshotStaleness = 0;
  std::size_t hudAudioPlayed = 0;
  std::size_t hudAudioMissing = 0;
  std::size_t hudTrailVertices = 0;
  // T53: how many retained rows the trajectory pass sampled this scene tick and
  // how many vertices it submitted. Two separate readings on purpose -- the first
  // is the quality tier's effect on the DATA, the second is the pass's effect on
  // the frame, and a quality knob that moved one without the other would be
  // decorative.
  std::size_t hudTrajectoryPoints = 0;
  std::size_t hudTrajectoryVertices = 0;
  tf2::native::TrajectoryBuildStats hudTrajectoryStats;
  std::size_t hudEffectsDue = 0;
  tf2::native::PlaybackHudState hudState;
  std::int32_t workspaceHudEntity = -1;
  // Standalone --model skinning readings, filled by reloadGpuResources() and
  // read by the title below. The single-model path is a second skinning
  // contract (one skeleton in b1) and it keeps its own readings rather than
  // sharing the entity counters, so a title can never mix the two.
  std::string modelSkinSource = "none";
  std::string modelSkinReason;
  int modelSkinFrame = 0;
  int modelSkinFrameCount = 0;
  std::size_t modelSkinBones = 0;
  std::size_t modelSkinUploaded = 0;
  // The title is a pure function of the playback state, so the last string is
  // kept and SetWindowTextW is only called when the string actually moves.
  // Without this the title was rebuilt and pushed once per loop iteration --
  // ~1000/s idle -- for a string that changes only when a tick changes.
  std::wstring lastTitle;
  ULONGLONG nextTitleRefresh = 0;
  const auto refreshWindowTitle = [&]() -> bool {
    if (!g_playback.enabled) {
      if (lastTitle == titleBase) return false;
      SetWindowTextW(window, titleBase.c_str());
      lastTitle = titleBase;
      return true;
    }
    if (interactivePlayback) {
      const ULONGLONG now = GetTickCount64();
      if (now < nextTitleRefresh) return false;
      nextTitleRefresh = now + 250;
    }
    if (!g_playback.anchorValid || g_playback.tick < g_playback.anchorLookupTick
        || g_playback.tick - g_playback.anchorLookupTick >= 32) {
      g_playback.anchorValid = tf2::native::findDemoPacketAtOrBeforeTick(demoIndex, g_playback.tick, g_playback.anchor);
      g_playback.anchorLookupTick = g_playback.tick;
    }
    const std::wstring anchorSuffix = g_playback.anchorValid
      ? L" anchorAbs=" + std::to_wstring(g_playback.anchor.tick) + L"@" + std::to_wstring(g_playback.anchor.offset)
      : L" anchor=none";
    // T70: requested vs actual on the title, because the task's whole point is
    // that those two numbers are allowed to differ (clamping, an interrupted
    // seek, a frame that has not resolved yet). "req" is the last tick a
    // request asked for; "act" is the last tick a request actually landed on;
    // "frame" is what the scene resolve said about that landing.
    const tf2::native::PlaybackReadings playbackReadings = g_playbackControl.readings();
    const tf2::native::FrameLanding playbackLastFrame = g_playbackControl.lastFrame();
    const auto frameStatusText = [](tf2::native::FrameStatus status) {
      const char* name = tf2::native::PlaybackControl::frameStatusName(status);
      return std::wstring(name, name + std::strlen(name));
    };
    const std::wstring playbackSuffix = L" playback=" + std::to_wstring(g_playback.tick) + L"/" + std::to_wstring(g_playback.endTick)
      + L" req=" + (playbackReadings.lastRequestedTick >= 0
          ? std::to_wstring(playbackReadings.lastRequestedTick) : std::wstring(L"none"))
      + L" act=" + (playbackReadings.lastLandedTick >= 0
          ? std::to_wstring(playbackReadings.lastLandedTick) : std::wstring(L"none"))
      + L" frame=" + frameStatusText(playbackReadings.lastFrameStatus)
      + L" fdelta=" + (playbackLastFrame.valid && playbackLastFrame.frameDelta >= 0
          ? std::to_wstring(playbackLastFrame.frameDelta) : std::wstring(L"na"))
      + L" speed=" + std::to_wstring(g_playback.speed) + L" rate=" + std::to_wstring(g_playback.tickRate)
      + anchorSuffix + (g_playback.reverse ? L" reverse" : L" forward")
      + (g_playback.paused ? L" paused" : L" playing")
      + L" HUD[" + [&]() {
          // The five fields a gate asserts on -- tick, demo name, playback
          // state, camera mode, error status -- are composed by
          // composePlaybackHudLine (native_ui), the same function the probe
          // pins, so the product title and the probe-tested format cannot
          // drift apart. The demo name is the file stem (what the player
          // picked), not the map the server reported -- demoSuffix already
          // carries the map name.
          const std::string hudStateName = g_playback.paused ? "paused"
            : (g_playback.reverse ? "reverse" : "playing");
          const char* hudCameraName = tf2::native::cameraModeName(g_cameraMode.mode());
          const std::string hudDemoName = commandDemo.empty()
            ? std::string("-")
            // u8string(), not an iterator cast of wstring(): the wide->narrow
            // iterator cast loses data (C4244) and the gate builds are /W4.
            // Non-ASCII file names arrive UTF-8 here, matching how the title
            // already carries every other narrow string.
            : commandDemo.filename().u8string();
          const std::string hudError = g_nativeUi ? g_nativeUi->snapshot().error : std::string{};
          const std::string composed = tf2::native::composePlaybackHudLine(
            {g_playback.tick, hudDemoName, hudStateName, hudCameraName, hudError});
          return std::wstring(composed.begin(), composed.end());
        }()
      + L" speed=" + std::to_wstring(g_playback.speed)
      + L" entity=" + std::wstring(entitySnapshotStatusName(entitySnapshotStatus))
      + L" stale=" + std::to_wstring(entitySnapshotStaleness)
      + L" audio=" + std::to_wstring(hudAudioPlayed) + L"/" + std::to_wstring(hudAudioMissing)
      + L" health=" + (hudState.healthKnown ? std::to_wstring(hudState.health) : L"?")
      + L" team=" + (hudState.teamKnown ? std::to_wstring(hudState.team) : L"?")
      + L" class=" + (hudState.classKnown ? std::to_wstring(hudState.playerClass) : L"?")
      + L" clip=" + (hudState.clipKnown ? std::to_wstring(hudState.clip) : L"?")
      + L" uber=" + (hudState.uberKnown ? std::to_wstring(hudState.uberCharge) : L"?")
      + L" snd=" + std::to_wstring(soundKindCounts.weapon) + L"/"
      + std::to_wstring(soundKindCounts.footstep) + L"/" + std::to_wstring(soundKindCounts.uber)
      + L" fxDue=" + std::to_wstring(hudEffectsDue)
      + L" trailVerts=" + std::to_wstring(hudTrailVertices) + L"/1024"
      // T53: the observed-trajectory pass, reported SEPARATELY from trailVerts
      // above. Two counters rather than one sum, so "the new pass moved the old
      // one" is a reading. The other fields are the filter's own accounting: a
      // run that drew nothing says whether it was off, empty, or filtered out.
      + L" trackVerts=" + std::to_wstring(hudTrajectoryVertices)
      + L" trackPoints=" + std::to_wstring(hudTrajectoryPoints)
      + L" trackRows=" + std::to_wstring(hudTrajectoryStats.rowsAvailable)
      + L" trackFiltered=" + std::to_wstring(hudTrajectoryStats.rowsFilteredOut)
      + L" trackLifetimes=" + std::to_wstring(hudTrajectoryStats.lifetimes)
      + L" trackOwners=" + std::to_wstring(hudTrajectoryStats.ownersRepresented)
      + L" trackLinger=" + std::to_wstring(hudTrajectoryStats.lingerTicks)
      + L" cache=" + std::wstring(cacheStatus.begin(), cacheStatus.end())
      + (cacheDirectory.empty() ? L"" : L"@" + cacheDirectory.wstring())
      + L" hash=" + std::wstring(hashStatus.begin(), hashStatus.end())
      + (demoSha256.empty() ? L"" : L":" + std::wstring(demoSha256.begin(), demoSha256.end()))
      + L" modelMissing=" + std::to_wstring(modelCompanionMissing)
      + L" vpkHits=" + std::to_wstring(modelVpkHits)
      + L" attachment=" + std::wstring(modelAttachmentStatus == tf2::native::ModelFeatureStatus::Available ? L"available" : modelAttachmentStatus == tf2::native::ModelFeatureStatus::Missing ? L"missing" : L"unknown")
      + L" bodygroup=" + std::wstring(modelBodygroupStatus == tf2::native::ModelFeatureStatus::Available ? L"available" : modelBodygroupStatus == tf2::native::ModelFeatureStatus::Missing ? L"missing" : L"unknown")
      + L" viewmodel=" + std::wstring(modelViewModelStatus == tf2::native::ModelFeatureStatus::Available ? L"available" : modelViewModelStatus == tf2::native::ModelFeatureStatus::Missing ? L"missing" : L"unknown")
      + L" entityMeshes=" + std::to_wstring(renderer.entityModelMeshCount())
      + L" entityModels=" + std::to_wstring(renderer.entityModelInstanceCount())
      // Instances and instance SLOTS are two readings and stay two. A draw range
      // carries the same instance once per material run, so summing the runs over
      // the ranges counted 201 for the 96 instances that were drawn, and the
      // "N/N textured" reading could never be true again (2026-10-28). The
      // denominator of entityMaterials is the instance count; this field is the
      // slot count, published so the two cannot be mistaken for each other.
      + L" entitySlots=" + std::to_wstring(renderer.entityModelInstanceSlotCount())
      + L" entityModelVerts=" + std::to_wstring(renderer.entityModelVertexCount())
      + L" entityMaterials=" + std::to_wstring(renderer.entityModelTexturedInstanceCount()) + L"/" + std::to_wstring(renderer.entityModelInstanceCount())
      + L" entityMaterialRanges=" + std::to_wstring(renderer.entityModelTexturedRangeCount()) + L"/" + std::to_wstring(renderer.entityModelDrawRangeCount())
      + L" entityMaterialModels=" + std::to_wstring(entityMaterialUploadedModels) + L"/" + std::to_wstring(preparedEntityMeshes.size())
      + L" entityPaintedSlots=" + std::to_wstring(entityPaintedSlotCount)
      // Animation, stated as the readings a gate can assert from outside the
      // process: how many instances actually got a pose, how many bones went to
      // the GPU, and -- when none did -- which model and which reason.
      + L" animSkinned=" + std::to_wstring(animationStats.instancesSkinned)
      + L"/" + std::to_wstring(animationStats.instancesSkinned + animationStats.instancesBindPose)
      + L" animBones=" + std::to_wstring(animationStats.boneMatricesUploaded)
      + L" animSeq=" + std::to_wstring(animationStats.lastSequence)
      + L" animFrame=" + std::to_wstring(animationStats.lastFrame) + L"/" + std::to_wstring(animationStats.lastFrameCount)
      + L" animSource=" + std::wstring(animationStats.lastStatus.begin(), animationStats.lastStatus.end())
      + L" animBindings=" + std::to_wstring(animationStats.bindingsUsable) + L"/" + std::to_wstring(animationStats.bindingsResolved)
      + L" animCache=" + std::to_wstring(animationStats.cacheHits)
      + L" animAdv=" + std::to_wstring(animationStats.frameAdvances)
      + L" animWitness=" + std::wstring(animationStats.witnessModel.empty()
          ? L"-" : std::wstring(animationStats.witnessModel.begin(), animationStats.witnessModel.end()))
      + L" gpuSkin=" + std::to_wstring(renderer.entitySkinnedInstanceCount()) + L"/" + std::to_wstring(renderer.entityBoneMatrixCount())
      + L" posePreflight=" + (modelPosePreflight ? L"ready" : L"unknown")
      // The standalone --model skinning contract, reported separately from the
      // entity counters above so the two can never be read as one number.
      + L" modelSkin=" + std::wstring(modelSkinSource.begin(), modelSkinSource.end())
      + L" modelSeq=" + std::to_wstring(modelSequence)
      + L" modelFrame=" + std::to_wstring(modelSkinFrame) + L"/" + std::to_wstring(modelSkinFrameCount)
      + L" modelBones=" + std::to_wstring(modelSkinUploaded) + L"/" + std::to_wstring(modelSkinBones)
      + L" bones=" + std::to_wstring(modelBoneCount)
      + L" attachments=" + std::to_wstring(modelAttachmentCount)
      + L" bodyParts=" + std::to_wstring(modelBodyPartCount)
      + L" resources=" + ((modelCompanionMissing == 0 && demoNetworkSummary.decodedSoundResourceMisses == 0) ? L"ok" : L"missing") + L"]"
      + L" export=unavailable(native-encoder-missing)";
    // T70: the playback readings come BEFORE the demo summary, not after it.
    // traceFmt keeps 2048 bytes; the demo summary alone is longer than that, so
    // when the playback segment was appended last the trace showed the demo
    // counters and then "...[TRUNCATED]" -- the requested/actual ticks a user
    // reads were never in the line at all. The window caption had the same
    // shape: 3 KB of decode counters before the one number the player wanted.
    // Ordering, not a bigger buffer, is the fix: the short fields a person reads
    // stay in the caption, the diagnostics follow and may be cut.
    // NOT named `title`: a declaration's own name is in scope in its
    // initialiser, so `std::wstring title = title + ...` copies an
    // uninitialised string onto itself. That is undefined behaviour and it
    // did not fail loudly -- the product threw 0xE06D7363 partway through the
    // run and every title reading vanished from the trace.
    std::wstring fullTitle = title + playbackSuffix + demoSuffix;
    if (fullTitle == lastTitle) return false;
    SetWindowTextW(window, fullTitle.c_str());
    // T53: THE TITLE IS THE ONLY ASSEMBLY POINT FOR THE HUD READINGS, and under
    // --hidden-window nothing ever reads a window caption. A gate that wants to
    // assert "the flag set the field it claims to set" therefore had no channel
    // at all: --capture-frame writes a BMP, and an on/off flag pair on a demo
    // with no projectile at the capture tick produces byte-identical frames.
    //
    // So the same string goes to the trace, once per CHANGE (matching the
    // SetWindowTextW above) rather than once per frame.
    // The caption is wide and the demo path inside it can be outside ASCII, so
    // the trace copy is transcoded instead of narrowed one wchar_t per char: the
    // iterator-pair constructor truncates every code unit, which is both lossy
    // in the trace file and the instantiation behind the C4244 in <xutility>.
    const int titleBytes = WideCharToMultiByte(CP_UTF8, 0, fullTitle.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string titleNarrow(static_cast<std::size_t>(titleBytes > 1 ? titleBytes - 1 : 0), '\0');
    if (titleBytes > 1) {
      WideCharToMultiByte(CP_UTF8, 0, fullTitle.c_str(), -1, titleNarrow.data(), titleBytes, nullptr, nullptr);
    }
    traceFmt("title: %s", titleNarrow.c_str());
    lastTitle = std::move(fullTitle);
    return true;
  };
  refreshWindowTitle();
  // D-95 (J): a capture run asks the device not to optimize across its internal
  // threads. The flag can only be chosen at device creation, which is the call in
  // the block below; every non-capture run keeps flag 0, i.e. today's device.
  const bool captureDeviceRequested = !captureFramePath.empty()
    || !captureSequenceDir.empty() || captureTick >= 0;
  if (captureWarp && (!hiddenWindow || !captureDeviceRequested)) {
    OutputDebugStringW(L"TF2 Demo Player: --capture-warp requires a hidden capture.\n");
    return 13;
  }
  renderer.setDeterministicDeviceScheduling(captureDeviceRequested);
  renderer.setUseWarpDevice(captureWarp);
  // D2D step 2: Direct2D interop needs BGRA support on the shared device. The
  // flag is off in every non-D2D run, so their device creation is unchanged.
  renderer.setDirect2DInterop(g_d2dShellMode);
  if (launcherSurface) {
    g_launcherImport.progress = 60;
    if (!launcherSurface->pump(window, g_d2dRuntime, true)) return 0;
    g_d2dRuntime.disable();
    launcherSurface.reset();
    g_d2dRuntime.enable(d2dCallbacks, window);
  }
  {
    const RendererHudInitInputs rendererHudInit{
        renderer,
        window,
        hudRoot,
        hudLayout,
        hudScale,
        hudScaleGiven,
        hudOnGiven,
        hudOn,
        hudResetRequested,
        hudApplyRequested,
    };
    if (!initializeRendererAndHud(rendererHudInit)) {
      DestroyWindow(window);
      return 12;
    }
  }
  // D2D step 2: the hook is installed only after the device exists and only in
  // D2D mode. It survives a device-recovery re-initialize because the renderer
  // object is the same; the runtime re-binds when the raw device pointer moves.
  if (g_d2dRuntime.enabled()) {
    renderer.setPrePresentHook(&d2dPrePresentCallback, nullptr);
    // The switch field names where the mode came from, not which switch exists:
    // "d2d-default" is the shipped path now, so a reader counting default runs
    // does not have to infer it from an argument nobody passed.
    traceFmt("ui: shell mode=d2d switch=%s size=940x640", g_d2dShellModeReason);
  }
  tf2::native::FramePacingMonitor framePacingMonitor;
  int sm5Samples = 0;
  double sm5SumPre = 0.0, sm5SumSnap = 0.0, sm5SumBuild = 0.0, sm5SumAttach = 0.0;
  double sm5SumDynBrush = 0.0, sm5SumPlayerAnim = 0.0, sm5SumStaticProp = 0.0;
  std::int32_t cachedBrushEntityTick = -1;
  std::size_t cachedBrushEntityStatesSize = 0;
  std::unordered_map<std::int32_t, std::int32_t> cachedBrushEntityByModel;
  std::int32_t cachedSceneTextTick = -1;
  bool cachedSceneTextOverlay = false;
  bool cachedSceneTextStack = false;
  bool cachedSceneTextDamage = false;
  bool cachedSceneTextValid = false;
  std::int32_t cachedWorkspaceRosterTick = -1;
  std::int32_t cachedWorkspaceRosterTarget = -2;
  int cachedWorkspaceRosterMode = -1;
  bool cachedWorkspaceRosterValid = false;
  struct StaticPropTemplate { bool valid = false; tf2::native::EntityModelDrawInstance draw; };
  std::vector<StaticPropTemplate> cachedStaticPropTemplates;
  std::size_t cachedStaticPropCount = 0;
  std::size_t cachedStaticPropMeshCount = 0;
  bool cachedStaticPropDaPreset = false;
  const void* cachedStaticPropMapPtr = nullptr;
  double sm5SumAnim = 0.0, sm5SumUp = 0.0, sm5SumPost = 0.0;
  renderer.setFrameTimingEnabled(tf2::native::main_internal::traceActive() || framePacingMonitor.enabled());
  renderer.setGpuFrameTimingEnabled(interactivePlayback && tf2::native::main_internal::traceActive());
  // D-95 (J) reading: the flags the device was created with and the adapter it
  // landed on. One line per run, none at all when the trace is closed.
  traceFmt("gpu: deviceFlags=0x%x capture=%d adapter=%s",
    renderer.deviceCreationFlags(), captureDeviceRequested ? 1 : 0,
    renderer.deviceAdapterName().empty() ? "-" : renderer.deviceAdapterName().c_str());
  const bool isPovSession = g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov;
  tf2::native::setSettingsPanelPovLodLocked(isPovSession);
  if (isPovSession) {
    auto povRender = persistent.render;
    povRender.modelLod = 0;
    renderer.setSettings(povRender);
  }
  renderer.setWorldMaterialParams(mapMaterialParams);
  // T54: the scripted panel sequence runs once the renderer and the window are
  // fully alive -- the script pumps messages, and a WM_SIZE delivered to an
  // uninitialized renderer would be a resize the player never asked for. It
  // runs before the playback loop so the trace lines describe the panel that
  // the loop then measures.
  if (!g_logsPanelOptions.script.empty()) {
    traceFmt("%s", tf2::native::logsPanelRuntimeLine().c_str());
    tf2::native::logsPanelRunScript(window);
    traceFmt("%s", tf2::native::logsPanelSummaryLine().c_str());
  }
  tf2::native::ModelMetadata modelMetadata;
  bool modelReady = false;
  if (!commandModel.empty()) {
    auto inspection = tf2::native::ModelLoader::inspect(commandModel);
    // A game model lives *inside* a VPK, which the loose-file inspect cannot
    // see. Without this fallback `--model` was only usable with loose custom
    // content under tf/download, and every model that actually ships with the
    // game (models/player/scout.mdl, models/weapons/...) came back with zero
    // bones and no way to tell "not installed" from "wrong loader". The path is
    // reduced to the VPK form first, then read through the same archive set the
    // entity path uses.
    if (!inspection.metadata.valid) {
      const std::string relative = normalizedModelPath(commandModel.string(), assets.tfDirectory);
      const tf2::native::VpkArchiveSet& archives = assets.archives();
      std::vector<std::filesystem::path> holders;
      archives.collectContaining(relative, holders);
      for (const auto& archivePath : holders) {
        const tf2::native::VpkArchive* archive = archives.find(archivePath);
        if (archive == nullptr || !archive->contains(relative)) continue;
        auto vpkInspection = tf2::native::ModelLoader::inspectVpk(*archive, relative);
        if (vpkInspection.metadata.valid) { inspection = std::move(vpkInspection); break; }
      }
    }
    if (!inspection.metadata.valid) {
      // A `--model` that resolves to nothing has to say so. Otherwise the run is
      // a silent no-op: no bone upload and no `gpu: model skin` line, and the
      // only difference from a correct run is a line that is *absent* -- which
      // reads identically to "this path was never asked to do anything". The
      // loose reader and the VPK reader disagree about where a model lives, so
      // the reason matters: "not installed" and "wrong loader" are different
      // defects and only one of them is fixable here.
      traceFmt("gpu: model inspect path=%s valid=0 mdl=%d mdlReason=%s vvd=%d vtx=%d",
        commandModel.string().c_str(),
        static_cast<int>(inspection.mdl.exists), inspection.mdl.diagnostic.c_str(),
        static_cast<int>(inspection.vvd.exists), static_cast<int>(inspection.vtx.exists));
    }
    modelAttachmentStatus = inspection.attachmentStatus;
    modelBodygroupStatus = inspection.bodygroupStatus;
    modelViewModelStatus = inspection.viewModelStatus;
    modelBoneCount = inspection.metadata.bones.size();
    modelAttachmentCount = inspection.metadata.attachments.size();
    modelBodyPartCount = inspection.metadata.bodyParts.size();
    modelCompanionMissing = static_cast<std::size_t>(!inspection.vvd.exists)
      + static_cast<std::size_t>(!inspection.vtx.exists && !inspection.vtxDx80.exists && !inspection.vtxSw.exists);
    modelVpkHits = inspection.metadata.valid && inspection.mdl.diagnostic.find("VPK") != std::string::npos ? 1u : 0u;
    if (!inspection.metadata.indices.empty()) {
      std::string modelError;
      modelReady = tf2::native::ModelLoader::buildBindPoseMesh(inspection.metadata, 0, modelError);
      modelPosePreflight = inspection.mdl.signatureValid && inspection.vvd.signatureValid
        && modelReady && modelBoneCount > 0;
      modelMetadata = std::move(inspection.metadata);
    }
  }
