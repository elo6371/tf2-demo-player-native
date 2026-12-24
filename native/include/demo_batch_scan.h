#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tf2::native {

enum class ScannedRecordingType : std::uint8_t {
  Unknown = 0,
  Pov = 1,
  SourceTv = 2,
};

struct ScannedDemoEntry {
  std::filesystem::path path;
  std::wstring fileName;
  std::string mapName;
  std::string recorderName;
  std::wstring mapNameW;
  std::wstring recorderNameW;
  std::wstring localDateW;      // YYYY-MM-DD (local time)
  std::wstring localTimeW;      // HH:MM (local time)
  std::wstring localDateTimeW;  // YYYY-MM-DD HH:MM (local time)
  std::wstring fileSizeW;       // e.g. 18.4 MB
  std::wstring searchKeyW;      // lowercased composite key (name/map/recorder/type/dates)
  ScannedRecordingType recordingType = ScannedRecordingType::Unknown;
  float playbackSeconds = 0.0f;
  std::int32_t ticks = 0;
  std::uint64_t fileSizeBytes = 0;
  std::int64_t createdEpochSec = 0;
  std::int64_t modifiedEpochSec = 0;
  std::int64_t displayEpochSec = 0;
  bool valid = false;
};

struct BatchScanProgress {
  bool scanning = false;
  std::size_t discovered = 0;
  std::size_t scanned = 0;
  std::size_t validCount = 0;
  std::size_t invalidCount = 0;
  std::uint64_t elapsedMs = 0;
  std::filesystem::path lastFolder;
};

// Reads only the 1072-byte HL2DEMO header and local file timestamps.
// Safe on truncated, corrupt, locked, or missing files; never throws.
bool readDemoHeaderFast(const std::filesystem::path& path, ScannedDemoEntry& out);

// Formats a Unix epoch timestamp into local "YYYY-MM-DD HH:MM".
std::wstring formatLocalDateTime(std::int64_t epochSec);
std::wstring formatLocalDate(std::int64_t epochSec);
std::wstring formatLocalTime(std::int64_t epochSec);
std::wstring formatFileSize(std::uint64_t bytes);

class DemoLibrary {
public:
  DemoLibrary() = default;
  ~DemoLibrary();

  DemoLibrary(const DemoLibrary&) = delete;
  DemoLibrary& operator=(const DemoLibrary&) = delete;

  void startScan(const std::filesystem::path& folder,
                 const std::filesystem::path& indexPath = {});
  void cancelScan();

  void loadIndex(const std::filesystem::path& indexPath);
  void saveIndex(const std::filesystem::path& indexPath) const;
  void clear(const std::filesystem::path& indexPath = {});

  bool isScanning() const { return scanning_.load(std::memory_order_relaxed); }
  std::uint64_t version() const { return version_.load(std::memory_order_acquire); }
  BatchScanProgress progress() const;
  std::size_t entryCount() const;
  void snapshotEntries(std::vector<ScannedDemoEntry>& out) const;

  // Synchronous scan helper used by probes/tests.
  std::size_t scanFolderBlocking(const std::filesystem::path& folder,
                                 const std::filesystem::path& indexPath = {});

private:
  void runScanWorker(std::filesystem::path folder, std::filesystem::path indexPath);
  static void finalizeEntry(ScannedDemoEntry& entry);

  mutable std::mutex mutex_;
  std::vector<ScannedDemoEntry> entries_;
  std::filesystem::path lastFolder_;
  std::atomic<bool> scanning_{false};
  std::atomic<bool> cancelRequested_{false};
  std::atomic<std::size_t> discovered_{0};
  std::atomic<std::size_t> scanned_{0};
  std::atomic<std::size_t> validCount_{0};
  std::atomic<std::size_t> invalidCount_{0};
  std::atomic<std::uint64_t> elapsedMs_{0};
  std::atomic<std::uint64_t> version_{0};
  std::thread worker_;
};

}  // namespace tf2::native
