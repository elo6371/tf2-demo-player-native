#include "demo_batch_scan.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <unordered_map>

namespace tf2::native {
namespace {

constexpr std::size_t kHl2DemoHeaderSize = 1072;
constexpr std::int64_t kWindowsToUnixEpochSec = 11644473600LL;

std::int64_t filetimeToUnixSec(const FILETIME& ft) {
  ULARGE_INTEGER u{};
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  const std::uint64_t sec = u.QuadPart / 10000000ULL;
  if (sec <= static_cast<std::uint64_t>(kWindowsToUnixEpochSec)) return 0;
  return static_cast<std::int64_t>(sec - static_cast<std::uint64_t>(kWindowsToUnixEpochSec));
}

std::wstring widenUtf8Local(const std::string& s) {
  if (s.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
  return out;
}

std::string narrowUtf8Local(const std::wstring& s) {
  if (s.empty()) return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed, nullptr, nullptr);
  return out;
}

std::wstring toLowerWide(const std::wstring& s) {
  std::wstring out = s;
  for (wchar_t& ch : out) ch = static_cast<wchar_t>(std::towlower(ch));
  return out;
}

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
    else out.push_back(c);
  }
  return out;
}

bool containsIcase(std::string_view hay, std::string_view needle) {
  return toLowerAscii(hay).find(needle) != std::string::npos;
}

std::string sanitizeFixedAscii(const char* buf, std::size_t offset, std::size_t maxLen) {
  std::string out;
  out.reserve(64);
  for (std::size_t i = 0; i < maxLen; ++i) {
    const unsigned char c = static_cast<unsigned char>(buf[offset + i]);
    if (c == 0) break;
    if (c >= 0x20u && c < 0x7Fu) out.push_back(static_cast<char>(c));
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string sanitizeFixedUtf8(const char* buf, std::size_t offset, std::size_t maxLen) {
  std::size_t len = 0;
  while (len < maxLen && buf[offset + len] != '\0') ++len;
  std::string out;
  out.reserve(len);
  for (std::size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(buf[offset + i]);
    if (c == '\t' || c == '\r' || c == '\n') {
      out.push_back(' ');
      continue;
    }
    if (c < 0x20u || c == 0x7Fu) continue;
    out.push_back(static_cast<char>(c));
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::wstring normalizePathKey(const std::filesystem::path& path) {
  std::wstring key = path.wstring();
  for (wchar_t& ch : key) {
    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    else if (ch == L'/') ch = L'\\';
  }
  return key;
}

bool hasDemExtension(const std::filesystem::path& path) {
  const std::wstring ext = toLowerWide(path.extension().wstring());
  return ext == L".dem";
}

std::wstring formatLocalDateCompact(std::int64_t epochSec) {
  if (epochSec <= 0) return {};
  ULARGE_INTEGER u{};
  u.QuadPart = static_cast<std::uint64_t>(epochSec + kWindowsToUnixEpochSec) * 10000000ULL;
  FILETIME utcFt{u.LowPart, u.HighPart};
  FILETIME localFt{};
  SYSTEMTIME st{};
  if (!FileTimeToLocalFileTime(&utcFt, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
    return {};
  }
  wchar_t buf[32]{};
  std::swprintf(buf, 32, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
  return buf;
}

std::string escapeTsv(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '\t' || c == '\r' || c == '\n') out.push_back(' ');
    else out.push_back(c);
  }
  return out;
}

std::vector<std::string> splitTsv(const std::string& line) {
  std::vector<std::string> cols;
  std::size_t start = 0;
  while (true) {
    const std::size_t pos = line.find('\t', start);
    if (pos == std::string::npos) {
      cols.push_back(line.substr(start));
      break;
    }
    cols.push_back(line.substr(start, pos - start));
    start = pos + 1;
  }
  return cols;
}

}  // namespace

std::wstring formatLocalDate(std::int64_t epochSec) {
  if (epochSec <= 0) return {};
  ULARGE_INTEGER u{};
  u.QuadPart = static_cast<std::uint64_t>(epochSec + kWindowsToUnixEpochSec) * 10000000ULL;
  FILETIME utcFt{u.LowPart, u.HighPart};
  FILETIME localFt{};
  SYSTEMTIME st{};
  if (!FileTimeToLocalFileTime(&utcFt, &localFt) || !FileTimeToSystemTime(&localFt, &st)) return {};
  wchar_t buf[24]{};
  std::swprintf(buf, 24, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
  return buf;
}

std::wstring formatLocalTime(std::int64_t epochSec) {
  if (epochSec <= 0) return {};
  ULARGE_INTEGER u{};
  u.QuadPart = static_cast<std::uint64_t>(epochSec + kWindowsToUnixEpochSec) * 10000000ULL;
  FILETIME utcFt{u.LowPart, u.HighPart};
  FILETIME localFt{};
  SYSTEMTIME st{};
  if (!FileTimeToLocalFileTime(&utcFt, &localFt) || !FileTimeToSystemTime(&localFt, &st)) return {};
  wchar_t buf[16]{};
  std::swprintf(buf, 16, L"%02u:%02u", st.wHour, st.wMinute);
  return buf;
}

std::wstring formatFileSize(std::uint64_t bytes) {
  wchar_t buf[32]{};
  if (bytes >= 1073741824ULL) {
    std::swprintf(buf, 32, L"%.2f GB", static_cast<double>(bytes) / 1073741824.0);
  } else if (bytes >= 1048576ULL) {
    std::swprintf(buf, 32, L"%.1f MB", static_cast<double>(bytes) / 1048576.0);
  } else if (bytes >= 1024ULL) {
    std::swprintf(buf, 32, L"%.0f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::swprintf(buf, 32, L"%llu B", static_cast<unsigned long long>(bytes));
  }
  return buf;
}

std::wstring formatLocalDateTime(std::int64_t epochSec) {
  if (epochSec <= 0) return {};
  ULARGE_INTEGER u{};
  u.QuadPart = static_cast<std::uint64_t>(epochSec + kWindowsToUnixEpochSec) * 10000000ULL;
  FILETIME utcFt{u.LowPart, u.HighPart};
  FILETIME localFt{};
  SYSTEMTIME st{};
  if (!FileTimeToLocalFileTime(&utcFt, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
    return {};
  }
  wchar_t buf[32]{};
  std::swprintf(buf, 32, L"%04u-%02u-%02u %02u:%02u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
  return buf;
}

bool readDemoHeaderFast(const std::filesystem::path& path, ScannedDemoEntry& out) {
  out = {};
  out.path = path;
  out.fileName = path.filename().wstring();
  if (out.fileName.empty()) out.fileName = path.wstring();

  const HANDLE handle = CreateFileW(
    path.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
    nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;

  BY_HANDLE_FILE_INFORMATION info{};
  if (GetFileInformationByHandle(handle, &info)) {
    ULARGE_INTEGER sz{};
    sz.LowPart = info.nFileSizeLow;
    sz.HighPart = info.nFileSizeHigh;
    out.fileSizeBytes = sz.QuadPart;
    out.createdEpochSec = filetimeToUnixSec(info.ftCreationTime);
    out.modifiedEpochSec = filetimeToUnixSec(info.ftLastWriteTime);
    out.displayEpochSec = out.createdEpochSec > 0 ? out.createdEpochSec : out.modifiedEpochSec;
  }

  char header[kHl2DemoHeaderSize]{};
  DWORD bytesRead = 0;
  const BOOL readOk = ReadFile(handle, header, static_cast<DWORD>(sizeof(header)), &bytesRead, nullptr);
  CloseHandle(handle);

  if (!readOk || bytesRead < kHl2DemoHeaderSize) return false;
  if (std::memcmp(header, "HL2DEMO\0", 8) != 0) return false;

  const std::string serverName = sanitizeFixedUtf8(header, 16, 260);
  out.recorderName = sanitizeFixedUtf8(header, 276, 260);
  out.mapName = sanitizeFixedAscii(header, 536, 260);

  float playbackTime = 0.0f;
  std::int32_t ticks = 0;
  std::memcpy(&playbackTime, header + 1056, sizeof(float));
  std::memcpy(&ticks, header + 1060, sizeof(std::int32_t));
  if (out.mapName.empty() || !std::isfinite(playbackTime) || playbackTime < 0.0f || ticks < 0) {
    return false;
  }
  out.playbackSeconds = playbackTime;
  out.ticks = ticks;

  const bool isStv = containsIcase(serverName, "sourcetv")
    || containsIcase(serverName, "hltv")
    || containsIcase(out.recorderName, "sourcetv")
    || containsIcase(out.recorderName, "hltv");
  if (isStv) {
    out.recordingType = ScannedRecordingType::SourceTv;
  } else if (!out.recorderName.empty()) {
    out.recordingType = ScannedRecordingType::Pov;
  } else {
    out.recordingType = ScannedRecordingType::Unknown;
  }

  out.valid = true;
  return true;
}

void DemoLibrary::finalizeEntry(ScannedDemoEntry& entry) {
  if (entry.fileName.empty()) {
    entry.fileName = entry.path.filename().wstring();
    if (entry.fileName.empty()) entry.fileName = entry.path.wstring();
  }
  if (entry.displayEpochSec <= 0) {
    entry.displayEpochSec = entry.createdEpochSec > 0 ? entry.createdEpochSec : entry.modifiedEpochSec;
  }
  entry.mapNameW = widenUtf8Local(entry.mapName);
  entry.recorderNameW = widenUtf8Local(entry.recorderName);
  entry.localDateW = formatLocalDate(entry.displayEpochSec);
  entry.localTimeW = formatLocalTime(entry.displayEpochSec);
  entry.localDateTimeW = formatLocalDateTime(entry.displayEpochSec);
  entry.fileSizeW = formatFileSize(entry.fileSizeBytes);

  std::wstring key;
  key.reserve(256);
  key += toLowerWide(entry.fileName);
  key.push_back(L' ');
  key += toLowerWide(entry.mapNameW);
  key.push_back(L' ');
  key += toLowerWide(entry.recorderNameW);
  key.push_back(L' ');
  if (entry.recordingType == ScannedRecordingType::SourceTv) key += L"stv sourcetv hltv ";
  else if (entry.recordingType == ScannedRecordingType::Pov) key += L"pov ";
  if (!entry.localDateTimeW.empty()) {
    key += entry.localDateTimeW;
    key.push_back(L' ');
    key += formatLocalDateCompact(entry.displayEpochSec);
    key.push_back(L' ');
  }
  if (entry.modifiedEpochSec > 0 && entry.modifiedEpochSec != entry.displayEpochSec) {
    key += formatLocalDateTime(entry.modifiedEpochSec);
    key.push_back(L' ');
    key += formatLocalDateCompact(entry.modifiedEpochSec);
    key.push_back(L' ');
  }
  entry.searchKeyW = std::move(key);
}

DemoLibrary::~DemoLibrary() {
  cancelScan();
}

void DemoLibrary::cancelScan() {
  cancelRequested_.store(true, std::memory_order_relaxed);
  if (worker_.joinable()) {
    worker_.join();
  }
  scanning_.store(false, std::memory_order_relaxed);
}

void DemoLibrary::startScan(const std::filesystem::path& folder,
                            const std::filesystem::path& indexPath) {
  cancelScan();
  if (folder.empty()) return;
  cancelRequested_.store(false, std::memory_order_relaxed);
  discovered_.store(0, std::memory_order_relaxed);
  scanned_.store(0, std::memory_order_relaxed);
  validCount_.store(0, std::memory_order_relaxed);
  invalidCount_.store(0, std::memory_order_relaxed);
  elapsedMs_.store(0, std::memory_order_relaxed);
  scanning_.store(true, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    lastFolder_ = folder;
  }
  worker_ = std::thread(&DemoLibrary::runScanWorker, this, folder, indexPath);
}

std::size_t DemoLibrary::scanFolderBlocking(const std::filesystem::path& folder,
                                            const std::filesystem::path& indexPath) {
  cancelScan();
  if (folder.empty()) return 0;
  cancelRequested_.store(false, std::memory_order_relaxed);
  discovered_.store(0, std::memory_order_relaxed);
  scanned_.store(0, std::memory_order_relaxed);
  validCount_.store(0, std::memory_order_relaxed);
  invalidCount_.store(0, std::memory_order_relaxed);
  elapsedMs_.store(0, std::memory_order_relaxed);
  scanning_.store(true, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    lastFolder_ = folder;
  }
  runScanWorker(folder, indexPath);
  return entryCount();
}

void DemoLibrary::runScanWorker(std::filesystem::path folder, std::filesystem::path indexPath) {
  const auto t0 = std::chrono::steady_clock::now();

  std::unordered_map<std::wstring, ScannedDemoEntry> existing;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    existing.reserve(entries_.size());
    for (const auto& e : entries_) {
      existing.emplace(normalizePathKey(e.path), e);
    }
  }

  std::vector<std::filesystem::path> files;
  std::error_code ec;
  std::filesystem::recursive_directory_iterator it(
    folder, std::filesystem::directory_options::skip_permission_denied, ec);
  std::filesystem::recursive_directory_iterator end;
  while (!ec && it != end) {
    if (cancelRequested_.load(std::memory_order_relaxed)) break;
    const auto& de = *it;
    std::error_code typeEc;
    if (de.is_regular_file(typeEc) && !typeEc && hasDemExtension(de.path())) {
      files.push_back(de.path());
      discovered_.store(files.size(), std::memory_order_relaxed);
    }
    it.increment(ec);
    if (ec) {
      ec.clear();
      continue;
    }
  }

  std::vector<ScannedDemoEntry> results;
  results.reserve(files.size());
  std::size_t validN = 0;
  std::size_t invalidN = 0;

  for (std::size_t i = 0; i < files.size(); ++i) {
    if (cancelRequested_.load(std::memory_order_relaxed)) break;
    const auto& p = files[i];
    const std::wstring key = normalizePathKey(p);
    ScannedDemoEntry entry;
    bool reused = false;

    auto found = existing.find(key);
    if (found != existing.end() && found->second.valid) {
      WIN32_FILE_ATTRIBUTE_DATA fad{};
      if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) {
        ULARGE_INTEGER sz{};
        sz.LowPart = fad.nFileSizeLow;
        sz.HighPart = fad.nFileSizeHigh;
        const std::int64_t modSec = filetimeToUnixSec(fad.ftLastWriteTime);
        if (sz.QuadPart == found->second.fileSizeBytes
            && modSec == found->second.modifiedEpochSec) {
          entry = found->second;
          reused = true;
        }
      }
    }

    if (!reused) {
      (void)readDemoHeaderFast(p, entry);
      finalizeEntry(entry);
    }

    if (entry.valid) ++validN;
    else ++invalidN;
    results.push_back(std::move(entry));

    if ((i & 31u) == 31u || i + 1u == files.size()) {
      scanned_.store(i + 1u, std::memory_order_relaxed);
      validCount_.store(validN, std::memory_order_relaxed);
      invalidCount_.store(invalidN, std::memory_order_relaxed);
      const auto now = std::chrono::steady_clock::now();
      elapsedMs_.store(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count()),
        std::memory_order_relaxed);
    }
  }

  std::sort(results.begin(), results.end(), [](const ScannedDemoEntry& a, const ScannedDemoEntry& b) {
    const int rankA = (a.valid && a.recordingType == ScannedRecordingType::Pov) ? 0
      : (a.valid ? 1 : 2);
    const int rankB = (b.valid && b.recordingType == ScannedRecordingType::Pov) ? 0
      : (b.valid ? 1 : 2);
    if (rankA != rankB) return rankA < rankB;
    if (a.displayEpochSec != b.displayEpochSec) return a.displayEpochSec > b.displayEpochSec;
    return a.fileName < b.fileName;
  });

  if (!cancelRequested_.load(std::memory_order_relaxed)) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      entries_ = std::move(results);
    }
    version_.fetch_add(1u, std::memory_order_release);
    if (!indexPath.empty()) {
      saveIndex(indexPath);
    }
  }

  const auto endT = std::chrono::steady_clock::now();
  elapsedMs_.store(static_cast<std::uint64_t>(
    std::chrono::duration_cast<std::chrono::milliseconds>(endT - t0).count()),
    std::memory_order_relaxed);
  scanning_.store(false, std::memory_order_relaxed);
}

BatchScanProgress DemoLibrary::progress() const {
  BatchScanProgress p;
  p.scanning = scanning_.load(std::memory_order_relaxed);
  p.discovered = discovered_.load(std::memory_order_relaxed);
  p.scanned = scanned_.load(std::memory_order_relaxed);
  p.validCount = validCount_.load(std::memory_order_relaxed);
  p.invalidCount = invalidCount_.load(std::memory_order_relaxed);
  p.elapsedMs = elapsedMs_.load(std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(mutex_);
  p.lastFolder = lastFolder_;
  return p;
}

std::size_t DemoLibrary::entryCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

void DemoLibrary::snapshotEntries(std::vector<ScannedDemoEntry>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out = entries_;
}

void DemoLibrary::loadIndex(const std::filesystem::path& indexPath) {
  if (indexPath.empty()) return;
  std::ifstream in(indexPath, std::ios::binary);
  if (!in.is_open()) return;
  std::vector<ScannedDemoEntry> loaded;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const auto cols = splitTsv(line);
    if (cols.size() < 10) continue;
    ScannedDemoEntry e;
    e.path = std::filesystem::path(widenUtf8Local(cols[0]));
    if (e.path.empty()) continue;
    e.mapName = cols[1];
    e.recorderName = cols[2];
    const int t = std::atoi(cols[3].c_str());
    e.recordingType = t == 2 ? ScannedRecordingType::SourceTv
      : (t == 1 ? ScannedRecordingType::Pov : ScannedRecordingType::Unknown);
    e.ticks = static_cast<std::int32_t>(std::strtol(cols[4].c_str(), nullptr, 10));
    e.playbackSeconds = static_cast<float>(std::strtod(cols[5].c_str(), nullptr));
    e.fileSizeBytes = static_cast<std::uint64_t>(std::strtoull(cols[6].c_str(), nullptr, 10));
    e.createdEpochSec = std::strtoll(cols[7].c_str(), nullptr, 10);
    e.modifiedEpochSec = std::strtoll(cols[8].c_str(), nullptr, 10);
    e.valid = cols[9] == "1";
    finalizeEntry(e);
    loaded.push_back(std::move(e));
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_ = std::move(loaded);
  }
  version_.fetch_add(1u, std::memory_order_release);
}

void DemoLibrary::saveIndex(const std::filesystem::path& indexPath) const {
  if (indexPath.empty()) return;
  std::error_code ec;
  if (!indexPath.parent_path().empty()) {
    std::filesystem::create_directories(indexPath.parent_path(), ec);
  }
  std::filesystem::path tmp = indexPath;
  tmp += L".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;
    std::vector<ScannedDemoEntry> copy;
    snapshotEntries(copy);
    for (const auto& e : copy) {
      out << escapeTsv(narrowUtf8Local(e.path.wstring())) << '\t'
          << escapeTsv(e.mapName) << '\t'
          << escapeTsv(e.recorderName) << '\t'
          << static_cast<int>(e.recordingType) << '\t'
          << e.ticks << '\t'
          << e.playbackSeconds << '\t'
          << e.fileSizeBytes << '\t'
          << e.createdEpochSec << '\t'
          << e.modifiedEpochSec << '\t'
          << (e.valid ? '1' : '0') << '\n';
    }
  }
  MoveFileExW(tmp.c_str(), indexPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

void DemoLibrary::clear(const std::filesystem::path& indexPath) {
  cancelScan();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
  }
  version_.fetch_add(1u, std::memory_order_release);
  if (!indexPath.empty()) {
    std::error_code ec;
    std::filesystem::remove(indexPath, ec);
  }
}

}  // namespace tf2::native
