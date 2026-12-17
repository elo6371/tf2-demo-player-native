#pragma once

#include <cstdint>
#include <filesystem>

namespace tf2::native {
struct DemoNetworkSummary;
struct WearableSlotCapture;

bool loadDemoPlaybackCache(const std::filesystem::path& path, std::uint32_t profile,
    DemoNetworkSummary& summary, WearableSlotCapture& wearables);
bool saveDemoPlaybackCache(const std::filesystem::path& path, std::uint32_t profile,
    const DemoNetworkSummary& summary, const WearableSlotCapture& wearables);
void pruneDemoCacheDirectory(const std::filesystem::path& dir, const std::filesystem::path& keepPath);
}
