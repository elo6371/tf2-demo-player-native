// Binary playback-cache schema. Keep the field order stable within a version.
// Scan-time pointers, temporary baseline lookups and replay mutexes are excluded.
  if constexpr (std::is_same_v<Type, ArchivedEntityHistory>) {
    return archive(v.base, v.lastTick, v.deltas);
  }
  else if constexpr (std::is_same_v<Type, AssetReference>) {
    return archive(v.entityIndex, v.classId, v.className, v.hasModelPath, v.modelPath, v.modelPathFromPrecache,
      v.hasWorldModelIndex, v.worldModelIndex, v.hasViewModelIndex, v.viewModelIndex,
      v.modelPathFromWorldModelIndex, v.hasWeaponClass, v.weaponClass, v.hasModelIndex, v.modelIndex,
      v.hasWeapon, v.weapon, v.hasItemDefIndex, v.itemDefIndex, v.hasPaintKit, v.paintKit, v.hasSkin, v.skin,
      v.hasQuality, v.quality);
  }
  else if constexpr (std::is_same_v<Type, CameraTickSample>) {
    return archive(v.tick, v.entityIndex, v.reserved, v.classId, v.generation, v.origin, v.viewOffsetZ,
      v.angles, v.lifeState, v.observerMode, v.flags);
  }
  else if constexpr (std::is_same_v<Type, CameraTrackLimits>) {
    return archive(v.enabled, v.maxSamples);
  }
  else if constexpr (std::is_same_v<Type, DecodedSoundEvent>) {
    return archive(v.tick, v.soundIndex, v.entityIndex, v.flags, v.channel, v.pitch, v.volume, v.soundLevel,
      v.delaySeconds, v.origin, v.hasWireOrigin, v.ambient, v.sentence, v.valid, v.resourceName);
  }
  else if constexpr (std::is_same_v<Type, DemoGameEvent>) {
    return archive(v.tick, v.eventId, v.name, v.fields, v.packetOrdinal, v.messageBit);
  }
  else if constexpr (std::is_same_v<Type, DemoWeaponFireEvent>) {
    return archive(v.tick, v.endTick, v.playerEntity, v.entityIndex, v.weaponId, v.itemDefIndex, v.weaponClass, v.source);
  }
  else if constexpr (std::is_same_v<Type, DemoNetworkSummary>) {
    return archive(v.packetsScanned, v.malformedPackets, v.unknownMessagePackets, v.serverInfoCount,
      v.signonStateCount, v.classInfoCount, v.setViewCount, v.lastViewEntity, v.viewSamples,
      v.viewSamplesDropped, v.fixAngleDecoded, v.lastFixAngle, v.lastFixAngleValid, v.lastFixAngleRelative,
      v.serverClassCount, v.serverClassNames, v.serverDataTableNames, v.classCreateOnClient, v.lastSignonState,
      v.signonSpawnCount, v.netTickCount, v.lastNetworkTick, v.lastNetworkTickRaw, v.lastNetworkTickRawValid,
      v.firstSignonEntryTick, v.firstDataEntryTick, v.lastDataEntryTick, v.firstDataNetTick,
      v.signonViewSamples, v.viewSamplesOutOfOrder, v.packetsWithOwnNetTick, v.firstDataPacketOwnNetTick,
      v.packetServerTicks, v.packetServerTickKnown, v.packetServerTickOwn, v.dataPacketCount,
      v.serverTickKnownCount, v.serverTickHeldCount, v.serverTickGaps, v.serverTickStalls,
      v.viewSamplesOutOfOrderAfterRepair, v.viewSamplesDuplicates, v.fixAngleSamples, v.viewSamplesOrdered,
      v.printCount, v.setConVarCount, v.setConVarPairCount, v.tempEntitiesCount, v.tempEventCount,
      v.tempPayloadBits, v.tempEventHeadersDecoded, v.tempEventDecodeFailures, v.tempPropDecodedCount,
      v.tempClientProjectileCount, v.tempParticleEffectCount, v.tempExplosionCount, v.tempFireBulletsCount,
      v.tempPlayerAnimEventCount, v.tempFireBulletsFieldHits, v.tempParticleEffectFieldHits,
      v.tempExplosionFieldHits, v.tempPlayerAnimEventFieldHits,
      v.tempEntityEventsDroppedCap, v.tempClassCensus, v.tempEntityEvents, v.playerAnimEvents,
      v.projectileTimeline, v.weaponFireEvents, v.assetReferences, v.assetModelIndexKnown, v.assetWeaponKnown, v.assetItemDefKnown,
      v.assetPaintKitKnown, v.assetSkinKnown, v.assetQualityKnown, v.assetIdentityUnknown,
      v.assetModelPathKnown, v.assetModelPathFromPrecache, v.assetModelIndexUnresolved, v.assetModelIndexZero,
      v.assetModelIndexOutOfRange, v.assetModelIndexUnresolvedMax, v.assetWorldModelIndexKnown,
      v.assetWorldModelIndexResolved, v.assetWorldModelIndexZero, v.assetWorldModelIndexUnresolved,
      v.assetWorldModelIndexOutOfRange, v.assetWorldModelIndexUnresolvedMax,
      v.assetModelPathFromWorldModelIndex, v.assetModelPathWorldModelOnly, v.assetWeaponViewModelIndexAgrees,
      v.assetWeaponViewModelIndexZero, v.assetWeaponViewModelIndexDiffers, v.assetWeaponClassKnown,
      v.soundMessageCount, v.soundEventCount, v.reliableSoundCount, v.soundPayloadBits,
      v.rawSoundMessagesDropped, v.rawSoundMessagesDroppedPayloadTooLarge,
      v.rawSoundMessagesDroppedMessageCap, v.decodedSoundEvents, v.decodedSoundEventCapDrops,
      v.decodedSoundEventFailures, v.decodedSoundResourceMatches, v.decodedSoundResourceMisses,
      v.voiceInitCount, v.voiceDataCount, v.voicePayloadBits, v.fileMessageCount, v.setPauseCount,
      v.bspDecalCount, v.menuCount, v.cmdKeyValuesCount, v.setPauseState, v.updateStringTableCount,
      v.packetEntitiesCount, v.packetEntityUpdates, v.packetEntityPayloadBits, v.packetEntityHeaderUpdates,
      v.packetEntityEnterCount, v.packetEntityPreserveCount, v.packetEntityLeaveCount,
      v.packetEntityDeleteCount, v.packetEntityDeltaCount, v.packetEntityDeltaBaseUnavailableCount,
      v.firstPacketEntitiesUnavailableTick, v.firstPacketEntitiesUnavailableFrom, v.packetEntityDecodeFailures,
      v.entityPropMissingTableFailures, v.entityPropIndexFailures, v.entityPropValueFailures,
      v.entityUnknownStateFailures, v.entityUpdateHeaderFailures, v.firstEntityUnknownStateTick,
      v.firstEntityUnknownStateEntity, v.firstEntityUnknownStateUpdate, v.firstEntityUnknownStateMaxEntries,
      v.firstEntityUnknownStateUpdatedEntries, v.firstEntityUnknownStatePayloadBits,
      v.firstEntityUnknownStateDiff, v.firstPacketEntitiesTick, v.firstPacketEntitiesMaxEntries,
      v.firstPacketEntitiesUpdatedEntries, v.firstPacketEntitiesPayloadBits, v.firstPacketEntitiesDelta,
      v.firstPacketEntitiesDeltaTick, v.firstPacketEntitiesDeltaFrom, v.firstPacketEntitiesEnterTick,
      v.firstPacketEntitiesPreserveTick, v.firstPacketEntitiesFirstUpdateBit, v.firstPacketEntitiesFirstDiff,
      v.firstPacketEntitiesMessageBit, v.firstEntityPropFailureClass, v.firstEntityPropFailureIndex,
      v.firstEntityPropFailureTick, v.firstEntityPropFailureEntity, v.firstEntityPropFailureStage,
      v.firstEntityPropFailureName, v.firstEntityPropFailureType, v.firstEntityPropFailureFlags,
      v.firstEntityPropFailureBits, v.firstTempEntityFailureTick, v.firstTempEntityFailureClass,
      v.firstTempEntityFailurePayloadBits, v.firstTempEntityFailureStage, v.firstTempEntityFailureName,
      v.firstTempEntityFailureType, v.firstTempEntityFailureFlags, v.firstTempEntityFailureBits,
      v.activeEntityCount, v.maxActiveEntityCount, v.entityClassByIndex, v.entityStates, v.entityDormantEnabled,
      v.entityDormantSuppressed, v.entityDormant, v.entityDormantDepartures, v.entityDormantReturns,
      v.entityHistoryEvents, v.entityHistoryCheckpoints, v.entityHistoryPackets, v.entityHistoryDroppedPackets,
      v.entityHistoryDeltaBaseMisses, v.entityHistoryLastTick, v.entityHistoryHasGap, v.entityHistoryGapTick,
      v.entityHistoryArchive, v.archivedEntityHistory, v.entityArchiveDiskWrites, v.entityArchiveDiskFallbacks,
      v.entityBaselineSlotTick, v.entityBaselineUpdatePackets, v.entityBaselineSlotCopies,
      v.entityBaselineEnterWrites, v.entityBaselineSkippedIncomplete, v.entityBaselineEnterAvailable,
      v.entityBaselineEnterMisses, v.entityBaselineEnterFallbacks, v.entityBaselineEnterFallbackMisses,
      v.entityHistoryGapEvents, v.entityHistoryFlushes, v.entityHistoryLimits, v.projectileTrackSamples,
      v.projectileTrackLimits, v.projectileTrackSamplesDropped, v.projectileTrackPacketsScanned,
      v.projectileTrackSlotGeneration, v.projectileTrackSeriesStarted, v.projectileTrackClassMask,
      v.projectileModelIndices, v.projectileModels, v.projectileModelRows, v.projectileModelLimitTick,
      v.captureProjectileModels, v.capturePlayerVisibility, v.captureRenderTrack, v.renderTrack,
      v.renderTrackRows, v.renderTrackLimitTick, v.renderTrackLastTick, v.renderTrackOrdered,
      v.capturePlayerStance, v.playerStance, v.playerStanceRows, v.playerStanceLimitTick,
      v.captureViewModelSequences, v.viewModelSequences, v.viewModelSequenceRows, v.viewModelSequenceLimitTick,
      v.playerVisibility, v.playerVisibilityRows, v.playerVisibilityLimitTick, v.projectileTrackAppendMillis,
      v.projectileTrackAppendEntities, v.projectileTrackAppendGrew, v.cameraTickSamples, v.cameraTrackLimits,
      v.cameraRows, v.cameraRowsDropped, v.cameraRowsNoTick, v.cameraRowsIncompletePacket, v.cameraRowsNoTarget,
      v.cameraRowTickMismatch, v.cameraIdentityMismatch, v.cameraIdentityRebuilt, v.cameraFirstNoTargetTick,
      v.cameraDuplicateTickRows, v.cameraPacketsWithSetView, v.cameraPacketsSetViewBeforeEntities,
      v.cameraPacketsSetViewAfterEntities, v.cameraCaptureSeen, v.cameraCaptureComplete, v.cameraCaptureValid,
      v.cameraCapturePacketTick, v.entityTransformSamples, v.entityTransformLimits, v.entityTransformSlotSample,
      v.entityTransformSlotGeneration, v.entityTransformSlotFlags, v.entityTransformClassMask,
      v.entityTransformAppendMillis, v.entityTransformAppendEntities, v.entityTransformRowsDropped,
      v.entityTransformPacketsScanned, v.entityTransformSlotsWalked, v.entityTransformSlotsSkipped,
      v.entityTransformRowsUnchanged, v.entityTransformRowsStrideSkipped, v.entityTransformLifetimesNotDrawable,
      v.entityTransformCaptureStopped, v.entityTransformFirstTick, v.entityTransformLastTick,
      v.travelledTrackLimits, v.travelledSeries, v.travelledClassMask, v.travelledTrackRows,
      v.travelledRowsDropped, v.travelledTrackPacketsScanned, v.travelledTrackSlotsWalked,
      v.travelledTrackSlotsSkipped, v.travelledTrackResets, v.travelledTrackCaptureStopped,
      v.travelledTrackFirstTick, v.travelledTrackLastTick, v.serverInfoHltv, v.serverInfoDedicated,
      v.serverInfoReplayBit, v.entityOriginStateCount, v.entityHealthStateCount, v.entityTeamStateCount,
      v.entityClassStateCount, v.entityWeaponStateCount, v.entityObserverStateCount, v.gameEventListCount,
      v.gameEventDefinitionCount, v.gameEventCount, v.gameEventPayloadBits, v.gameEventDefinitions,
      v.gameEventDefinitionsParsed, v.gameEvents, v.gameEventDecoded, v.gameEventDecodeFailures,
      v.gameEventUnknownId, v.userMessageCount, v.userMessagePayloadBits, v.prefetchCount, v.stringCommandCount,
      v.fixAngleCount, v.getCvarValueCount, v.entityMessageCount, v.entityMessagePayloadBits, v.sendTableCount,
      v.sendTablePayloadBits, v.dataTablePacketCount, v.dataTableDefinitionCount, v.dataTablePropCount,
      v.dataTableFlattenedPropCount, v.dataTableServerClassCount, v.dataTableNames, v.dataTableServerClassNames,
      v.sendTableSchemas, v.serverClassSchemas, v.sendTableIndexByClass, v.networkProtocol, v.stringTableCount,
      v.stringTableUserDataMaxBytes, v.unknownMessageTypes, v.messageTypeCounts,
      v.stringTableNames, v.soundPrecache, v.modelPrecache, v.modelPrecacheDecodeFailures,
      v.modelPrecacheUpdateCount, v.modelPrecacheTableId, v.modelPrecacheMaxEntries, v.modelPrecacheFixedBits,
      v.modelPrecacheCompressed, v.stringTableById, v.stringTableMaxEntries, v.soundPrecacheDecodeFailures,
      v.soundPrecacheTableId, v.soundPrecacheMaxEntries, v.soundPrecacheFixedBits, v.soundPrecacheCompressed,
      v.soundPrecacheUpdateCount, v.lastStringTableUpdateId, v.lastStringTableUpdateEntries,
      v.lastStringTableUpdateBits, v.stringTableUpdateIds, v.stringTableUpdateEntries, v.instanceBaselines,
      v.instanceBaselineTableId, v.instanceBaselineMaxEntries, v.instanceBaselineFixedUserData,
      v.instanceBaselineFixedUserDataBits, v.instanceBaselineUpdateCount, v.instanceBaselineEntryCount,
      v.instanceBaselineDecodeFailures, v.instanceBaselineCompressedCount, v.instanceBaselineMagic,
      v.instanceBaselineCompressedBytes, v.instanceBaselineDecompressedBytes, v.instanceBaselineAppliedCount,
      v.instanceBaselineLookupMisses, v.firstInstanceBaselineLookupClassId, v.instanceBaselineTableClassHits,
      v.instanceBaselineApplyFailures, v.firstInstanceBaselineClassId, v.firstInstanceBaselineLookupHasTable,
      v.firstInstanceBaselineLookupHasEntry, v.firstInstanceBaselineLookupApplied,
      v.instanceBaselineClassTextCount, v.instanceBaselineClassParseFailures, v.sourceTv, v.serverName,
      v.serverMap, v.userInfos, v.userInfoSamples, v.userInfoTableId, v.userInfoMaxEntries,
      v.userInfoFixedUserDataBits, v.userInfoFixedUserData, v.userInfoCreateCount, v.userInfoUpdateCount,
      v.userInfoEntryCount, v.userInfoDecodeFailures, v.userInfoMissingUserDataCount, v.userInfoUnparsedCount,
      v.userInfoEmptyNameCount, v.userInfoTextSlotMismatchCount, v.userInfoTableResetCount,
      v.userInfoMaxUserDataBits, v.userInfoLayoutMask);
  }
  else if constexpr (std::is_same_v<Type, DemoUserInfoEntry>) {
    return archive(v.entryIndex, v.entityIndex, v.userId, v.name, v.tableText, v.guid, v.friendsId,
      v.friendsName, v.fakePlayer, v.isHltv, v.isReplay, v.firstTick, v.lastTick, v.updateCount,
      v.userDataBytes, v.userData, v.layoutId, v.parsed);
  }
  else if constexpr (std::is_same_v<Type, DemoUserInfoSample>) {
    return archive(v.tick, v.entryIndex, v.userId, v.name);
  }
  else if constexpr (std::is_same_v<Type, DemoViewSample>) {
    return archive(v.tick, v.origin, v.angles, v.hasOrigin, v.hasAngles, v.source, v.fromSignon);
  }
  else if constexpr (std::is_same_v<Type, EntityHistoryCheckpoint>) {
    return archive(v.tick, v.packetOrdinal, v.classByIndex, v.states, v.dormantByIndex, v.diskStates,
      v.sharedStates);
  }
  else if constexpr (std::is_same_v<Type, EntityHistoryEvent>) {
    if constexpr (std::is_const_v<std::remove_reference_t<decltype(v)>>) {
      const bool hasState = v.state.has_value() && (!v.state->properties.empty() || v.state->classId != 0);
      const bool hasChanges = !v.changes.empty();
      const std::uint8_t flags = static_cast<std::uint8_t>(
        (v.removed ? 1u : 0u) | (v.fullState ? 2u : 0u) | (v.dormant ? 4u : 0u)
        | (hasState ? 8u : 0u) | (hasChanges ? 16u : 0u));
      const std::int32_t tickDelta = v.tick - archive.lastEventTick();
      const std::int32_t pktDelta = static_cast<std::int32_t>(v.packetOrdinal - archive.lastEventPacket());
      archive.lastEventTick() = v.tick;
      archive.lastEventPacket() = v.packetOrdinal;
      if (!archive(flags) || !archive.writeVarSint(tickDelta) || !archive.writeVarSint(pktDelta)
          || !archive.writeVarUint(v.entityIndex) || !archive.writeVarSint(v.classId)) return false;
      const std::int32_t prevCurTick = archive.currentEventTick();
      archive.currentEventTick() = v.tick;
      bool ok = true;
      if (hasState) ok = archive(*v.state);
      if (ok && hasChanges) ok = archive(v.changes);
      archive.currentEventTick() = prevCurTick;
      return ok;
    } else {
      std::uint8_t flags = 0;
      std::int32_t tickDelta = 0;
      std::int32_t pktDelta = 0;
      std::uint32_t entIdx = 0;
      if (!archive(flags) || !archive.readVarSint(tickDelta) || !archive.readVarSint(pktDelta)
          || !archive.readVarUint(entIdx) || entIdx > 65535u || !archive.readVarSint(v.classId)) return false;
      v.tick = archive.lastEventTick() + tickDelta;
      v.packetOrdinal = archive.lastEventPacket() + static_cast<std::uint32_t>(pktDelta);
      archive.lastEventTick() = v.tick;
      archive.lastEventPacket() = v.packetOrdinal;
      v.entityIndex = static_cast<std::uint16_t>(entIdx);
      v.removed = (flags & 1u) != 0u;
      v.fullState = (flags & 2u) != 0u;
      v.dormant = (flags & 4u) != 0u;
      const std::int32_t prevCurTick = archive.currentEventTick();
      archive.currentEventTick() = v.tick;
      bool ok = true;
      if ((flags & 8u) != 0u) {
        v.state.emplace();
        ok = archive(*v.state);
      } else {
        v.state.reset();
      }
      if (ok && (flags & 16u) != 0u) ok = archive(v.changes);
      archive.currentEventTick() = prevCurTick;
      return ok;
    }
  }
  else if constexpr (std::is_same_v<Type, EntityHistoryLimits>) {
    return archive(v.maxEvents, v.maxCheckpoints, v.checkpointStride, v.archiveMax, v.archiveOnDisk,
      v.retainArchivedDeltas);
  }
  else if constexpr (std::is_same_v<Type, EntityHistoryPacket>) {
    return archive(v.tick, v.deltaFrom, v.packetOrdinal, v.firstEvent, v.eventCount, v.isDelta);
  }
  else if constexpr (std::is_same_v<Type, EntityPropChange>) {
    if constexpr (std::is_const_v<std::remove_reference_t<decltype(v)>>) {
      return archive.writeVarUint(v.propIndex) && archive(v.value);
    } else {
      return archive.readVarUint(v.propIndex) && archive(v.value);
    }
  }
  else if constexpr (std::is_same_v<Type, EntityPropertyValue>) {
    if constexpr (std::is_const_v<std::remove_reference_t<decltype(v)>>) {
      const bool sameEventTick = v.lastWriteTick != -1 && v.lastWriteTick == archive.currentEventTick();
      const bool hasExplicitTick = v.lastWriteTick != -1 && !sameEventTick;
      const bool int8Fast = v.type == SendPropType::Int && v.intValue >= -128 && v.intValue <= 127;
      const bool int32Fast = v.type == SendPropType::Int && !int8Fast
        && v.intValue >= (std::numeric_limits<std::int32_t>::min)()
        && v.intValue <= (std::numeric_limits<std::int32_t>::max)();
      const std::uint8_t tag = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(v.type) & 0x0Fu)
        | (hasExplicitTick ? 0x80u : 0x00u)
        | (int32Fast ? 0x40u : 0x00u)
        | (sameEventTick ? 0x20u : 0x00u)
        | (int8Fast ? 0x10u : 0x00u));
      if (!archive(tag)) return false;
      if (hasExplicitTick && !archive.writeVarSint(v.lastWriteTick)) return false;
      switch (v.type) {
        case SendPropType::Int:
          if (int8Fast) {
            const auto i8 = static_cast<std::int8_t>(v.intValue);
            return archive(i8);
          }
          if (int32Fast) {
            return archive.writeVarSint(static_cast<std::int32_t>(v.intValue));
          }
          return archive(v.intValue);
        case SendPropType::Float: return archive(v.x);
        case SendPropType::Vector: return archive(v.x, v.y, v.z);
        case SendPropType::VectorXY: return archive(v.x, v.y);
        case SendPropType::String: return archive(v.stringValue());
        case SendPropType::Array: return archive(v.arrayElements());
        default: return true;
      }
    } else {
      std::uint8_t tag = 0;
      if (!archive(tag)) return false;
      const auto rawType = static_cast<std::uint8_t>(tag & 0x0Fu);
      if (rawType > static_cast<std::uint8_t>(SendPropType::DataTable)) return false;
      v.type = static_cast<SendPropType>(rawType);
      if ((tag & 0x20u) != 0u) {
        v.lastWriteTick = archive.currentEventTick();
      } else if ((tag & 0x80u) != 0u) {
        if (!archive.readVarSint(v.lastWriteTick)) return false;
      } else {
        v.lastWriteTick = -1;
      }
      switch (v.type) {
        case SendPropType::Int:
          if ((tag & 0x10u) != 0u) {
            std::int8_t i8 = 0;
            if (!archive(i8)) return false;
            v.intValue = i8;
            return true;
          }
          if ((tag & 0x40u) != 0u) {
            std::int32_t i32 = 0;
            if (!archive.readVarSint(i32)) return false;
            v.intValue = i32;
            return true;
          }
          return archive(v.intValue);
        case SendPropType::Float: return archive(v.x);
        case SendPropType::Vector: return archive(v.x, v.y, v.z);
        case SendPropType::VectorXY: return archive(v.x, v.y);
        case SendPropType::String: {
          std::string str;
          if (!archive(str)) return false;
          if (!str.empty()) v.mutableStringValue() = std::move(str);
          return true;
        }
        case SendPropType::Array: {
          std::vector<EntityPropertyValue> arr;
          if (!archive(arr)) return false;
          if (!arr.empty()) v.mutableArrayElements() = std::move(arr);
          return true;
        }
        default: return true;
      }
    }
  }
  else if constexpr (std::is_same_v<Type, EntityState>) {
    if constexpr (std::is_const_v<std::remove_reference_t<decltype(v)>>) {
      if (!archive.writeVarSint(v.classId) || !archive.writeVarUint(static_cast<std::uint32_t>(v.properties.size()))) return false;
      for (const auto& [key, val] : v.properties) {
        if (!archive.writeInternedString(key) || !archive(val)) return false;
      }
      return true;
    } else {
      std::uint32_t count = 0;
      if (!archive.readVarSint(v.classId) || !archive.readVarUint(count) || count > 65536u) return false;
      v.properties.reserve(count);
      for (std::uint32_t i = 0; i < count; ++i) {
        std::string key;
        EntityPropertyValue val;
        if (!archive.readInternedString(key) || !archive(val)) return false;
        v.properties.emplace(std::move(key), std::move(val));
      }
      return true;
    }
  }
  else if constexpr (std::is_same_v<Type, EntityTransformLimits>) {
    return archive(v.enabled, v.maxSamples, v.minTickStride, v.measureAppendCost, v.interactiveClasses);
  }
  else if constexpr (std::is_same_v<Type, EntityTransformSample>) {
    if constexpr (std::is_const_v<std::remove_reference_t<decltype(v)>>) {
      const std::int32_t td = v.tick - archive.lastTransformTick();
      archive.lastTransformTick() = v.tick;
      return archive.writeVarSint(td) && archive(v.entityIndex, v.flags, v.generation, v.classId, v.origin, v.angles, v.moveParent, v.parentAttachment);
    } else {
      std::int32_t td = 0;
      if (!archive.readVarSint(td)) return false;
      v.tick = archive.lastTransformTick() + td;
      archive.lastTransformTick() = v.tick;
      return archive(v.entityIndex, v.flags, v.generation, v.classId, v.origin, v.angles, v.moveParent, v.parentAttachment);
    }
  }
  else if constexpr (std::is_same_v<Type, GameEventDefinition>) {
    return archive(v.id, v.name, v.entries);
  }
  else if constexpr (std::is_same_v<Type, GameEventEntry>) {
    return archive(v.name, v.kind);
  }
  else if constexpr (std::is_same_v<Type, PlayerAnimEventSample>) {
    return archive(v.tick, v.entity, v.event, v.data, v.weaponEntity);
  }
  else if constexpr (std::is_same_v<Type, PlayerStanceSample>) {
    return archive(v.tick, v.lifetime, v.known, v.crouched, v.eyeOffsetZ, v.eyeOffsetTick);
  }
  else if constexpr (std::is_same_v<Type, PlayerVisibilitySample>) {
    return archive(v.tick, v.visibility, v.zoomed);
  }
  else if constexpr (std::is_same_v<Type, ProjectileModelSample>) {
    return archive(v.tick, v.spawnTick, v.classId, v.modelIndex, v.skin, v.body, v.hideSeconds, v.matrix);
  }
  else if constexpr (std::is_same_v<Type, ProjectileTimelineEvent>) {
    return archive(v.tick, v.className, v.hasOrigin, v.origin, v.hasDirection, v.direction, v.hasWeaponId,
      v.weaponId, v.hasParticleName, v.particleName, v.hasMagnitude, v.magnitude, v.hasScale, v.scale,
      v.hasRadius, v.radius, v.hasVelocity, v.velocity, v.hasModelIndex, v.modelIndex, v.hasOwner, v.owner,
      v.hasLifeTime, v.lifeTime);
  }
  else if constexpr (std::is_same_v<Type, ProjectileTrackLimits>) {
    return archive(v.enabled, v.maxSamples, v.measureAppendCost);
  }
  else if constexpr (std::is_same_v<Type, ProjectileTrackSample>) {
    return archive(v.tick, v.entityIndex, v.generation, v.classId, v.origin, v.hasTeam, v.teamRaw, v.hasOwner,
      v.ownerHandle, v.ownerIndex);
  }
  else if constexpr (std::is_same_v<Type, RawSoundMessage>) {
    return archive(v.tick, v.reliable, v.count, v.payloadBits, v.payload);
  }
  else if constexpr (std::is_same_v<Type, RenderTrackSample>) {
    return archive(v.tick, v.classId, v.sequence, v.cycle, v.playbackRate, v.modelIndex, v.effects, v.hasCycle,
      v.hasPlaybackRate);
  }
  else if constexpr (std::is_same_v<Type, SendPropSchema>) {
    return archive(v.type, v.name, v.ownerTable, v.flags, v.bitCount, v.elementCount, v.arrayElementType,
      v.arrayElementFlags, v.arrayElementBitCount, v.referencedTable, v.lowValue, v.highValue, v.hasFloatRange,
      v.arrayElementLowValue, v.arrayElementHighValue, v.arrayElementHasFloatRange, v.fullName);
  }
  else if constexpr (std::is_same_v<Type, SendTableSchema>) {
    return archive(v.name, v.needsDecoder, v.props, v.flattenedProps);
  }
  else if constexpr (std::is_same_v<Type, ServerClassSchema>) {
    return archive(v.id, v.name, v.dataTable);
  }
  else if constexpr (std::is_same_v<Type, TempEntityEvent>) {
    return archive(v.tick, v.className, v.classId, v.reliable, v.hasDelay, v.delayRaw, v.knownFieldCount,
      v.hasOrigin, v.origin, v.hasAngles, v.angles, v.hasPlayer, v.player, v.hasWeaponId, v.weaponId, v.hasMode,
      v.mode, v.hasSeed, v.seed, v.hasEvent, v.event, v.hasEffectIndex, v.effectIndex, v.hasMagnitude,
      v.magnitude, v.hasScale, v.scale, v.hasRadius, v.radius, v.hasParticleName, v.particleName, v.hasVelocity,
      v.velocity, v.hasModelIndex, v.modelIndex, v.hasOwner, v.owner, v.hasLifeTime, v.lifeTime,
      v.shooterTeam, v.shooterCritState, v.properties);
  }
  else if constexpr (std::is_same_v<Type, TravelledSample>) {
    return archive(v.tick, v.travelled);
  }
  else if constexpr (std::is_same_v<Type, TravelledSeries>) {
    return archive(v.slot, v.generation, v.rows, v.lastTravelled, v.hasPrevOrigin, v.prevOrigin, v.prevTick);
  }
  else if constexpr (std::is_same_v<Type, TravelledTrackLimits>) {
    return archive(v.enabled, v.maxSamples, v.maxStrideUnits);
  }
  else if constexpr (std::is_same_v<Type, ViewModelSequenceSample>) {
    return archive(v.tick, v.startTick, v.sequence, v.owner, v.weapon, v.model, v.weaponModel, v.weaponClass,
      v.viewModelIndex, v.hidden, v.playbackRate, v.cycle, v.hasPlaybackRate, v.hasCycle);
  }
  else if constexpr (std::is_same_v<Type, WearableSlotCaptureEntry>) {
    return archive(v.tick, v.slot, v.generation);
  }
  else {
    static_assert(!sizeof(Type), "Unsupported playback cache field");
  }
