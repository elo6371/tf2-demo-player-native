// startup_root_selftest.cpp -- AUTOCFG (owner 2026-12-03) contract tests.
//
// The two decisions this feature adds are values, not window behaviour:
//   * resolveStartupTfRoot -- which candidate is the startup tf root, what was
//     searched, and whether an explicit --tf-root won without a search;
//   * resolveSettingsPath -- where settings.ini lives (beside the exe, the
//     %LOCALAPPDATA% fallback, or an explicit --settings-file) and why.
// A probe validates both with fake paths, so "TF2 is installed on this host"
// is not part of the measurement, and the missing-root case needs no rename of
// a real install. ASCII only; no filesystem access.
#include "asset_root.h"
#include "settings_store.h"

#include <cstdio>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace {

using tf2::native::SettingsPathDecision;
using tf2::native::SettingsStorage;
using tf2::native::StartupTfRootResolution;

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL %s:%d  %s\n", __FILE__, line, expression);
  }
}

template <typename A, typename B>
void checkEqual(const A& actual, const B& expected, const char* expression, int line) {
  ++g_checks;
  if (!(actual == expected)) {
    ++g_failures;
    std::printf("FAIL %s:%d  %s\n", __FILE__, line, expression);
  }
}

#define CHECK_TRUE(cond) checkTrue((cond), #cond, __LINE__)
#define CHECK_EQ(actual, expected) checkEqual((actual), (expected), #actual " == " #expected, __LINE__)

// The validator the probe hands to resolveStartupTfRoot: a candidate is "valid"
// when its normalized spelling is in this set. No directory is touched.
tf2::native::TfRootValidator accepting(const std::set<std::wstring>& valid) {
  return [valid](const std::filesystem::path& candidate) {
    return valid.count(candidate.lexically_normal().wstring()) != 0;
  };
}

void testStartupRootFound() {
  const std::filesystem::path missing = L"Z:\\no-such\\tf";
  const std::filesystem::path found = L"D:\\Games\\tf";
  const std::vector<std::filesystem::path> candidates = {missing, found};
  const StartupTfRootResolution result =
    tf2::native::resolveStartupTfRoot(candidates, {}, accepting({found.lexically_normal().wstring()}));
  CHECK_TRUE(result.found);
  CHECK_TRUE(!result.explicitRoot);
  CHECK_EQ(result.root.wstring(), found.wstring());
  // The miss is reported before the hit: the popup and the trace both list what
  // was examined in order, not only the winner.
  CHECK_EQ(result.searched.size(), std::size_t{2});
  CHECK_EQ(result.searched[0].wstring(), missing.wstring());
  CHECK_EQ(result.searched[1].wstring(), found.wstring());
}

void testStoredRootWins() {
  // The stored key is first in the helper's list; the decision must stop there
  // even when a later candidate is valid too, or "instant next launch" would be
  // a scan of every Steam library on every start.
  const std::filesystem::path stored = L"C:\\Saved\\tf";
  const std::filesystem::path steam = L"D:\\SteamLibrary\\steamapps\\common\\Team Fortress 2\\tf";
  const std::vector<std::filesystem::path> candidates = {stored, steam};
  const StartupTfRootResolution result = tf2::native::resolveStartupTfRoot(
    candidates, {}, accepting({stored.lexically_normal().wstring(), steam.lexically_normal().wstring()}));
  CHECK_TRUE(result.found);
  CHECK_EQ(result.root.wstring(), stored.wstring());
  CHECK_EQ(result.searched.size(), std::size_t{1});
}

void testStartupRootMissing() {
  const std::vector<std::filesystem::path> candidates = {L"Z:\\a\\tf", L"Z:\\b\\tf"};
  const StartupTfRootResolution result =
    tf2::native::resolveStartupTfRoot(candidates, {}, accepting({}));
  CHECK_TRUE(!result.found);
  CHECK_TRUE(!result.explicitRoot);
  CHECK_TRUE(result.root.empty());
  // Both were tried; a popup that listed the first one only would be lying.
  CHECK_EQ(result.searched.size(), std::size_t{2});
}

void testExplicitRootWinsWithoutSearch() {
  const std::filesystem::path explicitRoot = L"Z:\\operator\\tf";
  const std::filesystem::path steam = L"D:\\SteamLibrary\\steamapps\\common\\Team Fortress 2\\tf";
  const std::vector<std::filesystem::path> candidates = {steam};
  // The explicit path is invalid and the candidate is valid. The explicit path
  // still wins: T4's rule is that an operator path is reported as missing, not
  // silently replaced.
  StartupTfRootResolution result = tf2::native::resolveStartupTfRoot(
    candidates, explicitRoot, accepting({steam.lexically_normal().wstring()}));
  CHECK_TRUE(result.explicitRoot);
  CHECK_TRUE(!result.found);
  CHECK_EQ(result.root.wstring(), explicitRoot.wstring());
  CHECK_EQ(result.searched.size(), std::size_t{1});
  CHECK_EQ(result.searched[0].wstring(), explicitRoot.wstring());

  result = tf2::native::resolveStartupTfRoot(candidates, explicitRoot,
    accepting({explicitRoot.lexically_normal().wstring()}));
  CHECK_TRUE(result.explicitRoot);
  CHECK_TRUE(result.found);
  CHECK_EQ(result.root.wstring(), explicitRoot.wstring());
}

void testEmptyAndDuplicateCandidatesSkipped() {
  const std::filesystem::path tf = L"D:\\Games\\tf";
  const std::vector<std::filesystem::path> candidates = {
    {}, tf, std::filesystem::path(tf.wstring() + L"\\")};
  // Nothing is valid, so the walk reaches every entry: that is what lets the
  // dedupe be observed. A run that stopped at the first hit would hide it.
  const StartupTfRootResolution result =
    tf2::native::resolveStartupTfRoot(candidates, {}, accepting({}));
  CHECK_TRUE(!result.found);
  // Empty is not a location that was searched; the trailing-slash duplicate is
  // the same location and must not be reported twice.
  CHECK_EQ(result.searched.size(), std::size_t{1});
  CHECK_EQ(result.searched[0].wstring(), tf.wstring());
}

void testSettingsPathOverrideWins() {
  const std::filesystem::path overridePath = L"R:\\gates\\run-settings.ini";
  const SettingsPathDecision decision = tf2::native::resolveSettingsPath(
    overridePath, L"C:\\Software", L"C:\\Users\\u\\AppData\\Local", true);
  CHECK_EQ(decision.storage, SettingsStorage::Override);
  CHECK_EQ(decision.path.wstring(), overridePath.wstring());
}

void testSettingsPathPortableExe() {
  const std::filesystem::path exe = L"C:\\Software\\TF2 Demo Player";
  const SettingsPathDecision decision = tf2::native::resolveSettingsPath(
    {}, exe, L"C:\\Users\\u\\AppData\\Local", true);
  CHECK_EQ(decision.storage, SettingsStorage::PortableExe);
  CHECK_EQ(decision.path.wstring(), (exe / L"settings.ini").wstring());
}

void testSettingsPathLocalAppDataFallback() {
  const std::filesystem::path local = L"C:\\Users\\u\\AppData\\Local";
  const SettingsPathDecision decision = tf2::native::resolveSettingsPath(
    {}, L"C:\\Program Files\\TF2 Demo Player", local, false);
  CHECK_EQ(decision.storage, SettingsStorage::LocalAppData);
  CHECK_EQ(decision.path.wstring(),
    (local / L"TF2 Demo Player" / L"settings.ini").wstring());
}

void testSettingsPathUnavailable() {
  const SettingsPathDecision decision = tf2::native::resolveSettingsPath(
    {}, L"C:\\Program Files\\TF2 Demo Player", {}, false);
  CHECK_EQ(decision.storage, SettingsStorage::Unavailable);
  CHECK_TRUE(decision.path.empty());
  CHECK_EQ(std::string(tf2::native::settingsStorageName(SettingsStorage::Unavailable)),
    std::string("unavailable"));
}

}  // namespace

int main() {
  testStartupRootFound();
  testStoredRootWins();
  testStartupRootMissing();
  testExplicitRootWinsWithoutSearch();
  testEmptyAndDuplicateCandidatesSkipped();
  testSettingsPathOverrideWins();
  testSettingsPathPortableExe();
  testSettingsPathLocalAppDataFallback();
  testSettingsPathUnavailable();
  if (g_failures == 0) {
    std::printf("SELFTEST=PASS %d/%d passed\n", g_checks, g_checks);
    return 0;
  }
  std::printf("SELFTEST=FAIL %d failures of %d checks\n", g_failures, g_checks);
  return 1;
}
