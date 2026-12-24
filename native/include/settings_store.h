#pragma once

#include "native_renderer.h"
#include "ui_theme.h"

#include <filesystem>

namespace tf2::native {

// SET-1 (2026-12-02): UI-exposed feature toggles persisted in [renderer] of
// settings.ini with "asked" write protection. Stored here instead of
// RenderSettings so native_renderer.h stays untouched and legacy settings.ini
// files without these keys stay byte-for-byte identical.
struct FeatureSettings {
  bool firstPersonBundle = true;
  bool switchAnimation = true;
  bool bulletTracer = true;
  bool cosmetics = true;
  bool halloweenCosmetics = true;
};

struct DetectionSettings {
  bool rapidFireEnabled = false;
  double sharpTurnDegPerTick = 180.0;
  std::int32_t qualificationWindowTicks = 20000;
  std::int32_t qualificationMinHits = 2;
};

struct PersistentSettings {
  RenderSettings render;
  FeatureSettings features;
  DetectionSettings detection;
  bool rapidFireEnabledGiven = false;
  bool sharpTurnDegGiven = false;
  bool qualificationWindowGiven = false;
  bool qualificationMinHitsGiven = false;
  // Owner 2026-11-26 20:15 (lead): whether this run ASKED for the two texture keys
  // -- the command line passed the switch, or the file being loaded already carried
  // the key. Only an asked-for key is written back. Deriving "asked" from the value
  // is what made a `--quality standard` run materialise `textureMipBias=0`: the
  // preset rewrites the field, the exit path saves the renderer's copy, and a
  // comparison against the compiled default sees a difference the run never asked
  // for. Comparing against the preset's default instead would just move the leak to
  // a legacy file whose `preset=1` has no mip key.
  bool textureMipBiasGiven = false;
  bool textureAtlasMaxGiven = false;
  bool antiAliasingQualityGiven = false;
  bool anisotropicLevelGiven = false;
  bool modelLodGiven = false;
  bool worldSky3dGiven = false;
  bool waterSurfaceGiven = false;
  bool worldLightsGiven = false;
  // SET-1: same "asked" guard for the four feature toggles above. Because all
  // four default to true, value-based checks cannot tell "never asked" from
  // "enabled", so each key has an explicit *Given flag set when loaded from
  // settings.ini or toggled by the UI/CLI.
  bool firstPersonBundleGiven = false;
  bool switchAnimationGiven = false;
  bool bulletTracerGiven = false;
  // A16: whether this run ASKED for the cosmetics key -- `--cosmetics` was
  // passed, or the file being loaded already carried it. Default-on means a
  // value-based "write when it differs" test would add the key to every old
  // ini; the "asked" predicate leaves an untouched file alone while still
  // persisting an explicit off/on.
  bool cosmeticsGiven = false;
  bool halloweenCosmeticsGiven = false;
  bool playerSightLinesGiven = false;
  bool ragdollsGiven = false;
  std::filesystem::path tfRoot;
  // T50: the two sections this struct does NOT own but must not destroy. They
  // live in the same file, and saveSettings rewrites the file through a
  // temporary, so a writer that only knew [renderer] deleted [camera] and [keys]
  // on every exit. saveSettings now carries every other section across; this
  // comment is here so the next reader does not add a third file for the same
  // reason.
};

// AUTOCFG (owner 2026-12-03): the portable package keeps settings.ini beside
// the executable, so double-clicking the exe creates a configuration file in
// the software folder instead of hiding it in %LOCALAPPDATA%. An explicit
// --settings-file still wins; when the executable's directory is not writable
// (Program Files, a read-only medium) the old per-user location is used and the
// product traces that fallback.
enum class SettingsStorage { Override, PortableExe, LocalAppData, Unavailable };

constexpr const char* settingsStorageName(SettingsStorage storage) {
  switch (storage) {
    case SettingsStorage::Override: return "override";
    case SettingsStorage::PortableExe: return "portable-exe";
    case SettingsStorage::LocalAppData: return "localappdata";
    case SettingsStorage::Unavailable: return "unavailable";
  }
  return "unavailable";
}

struct SettingsPathDecision {
  std::filesystem::path path;
  SettingsStorage storage = SettingsStorage::Unavailable;
};

// The resolution rule as a value, so a probe can assert all four branches
// without creating a read-only directory or touching the user's real files.
inline SettingsPathDecision resolveSettingsPath(
    const std::filesystem::path& overridePath,
    const std::filesystem::path& exeDirectory,
    const std::filesystem::path& localAppDataDirectory,
    bool exeDirectoryWritable) {
  if (!overridePath.empty()) {
    return {overridePath, SettingsStorage::Override};
  }
  if (!exeDirectory.empty() && exeDirectoryWritable) {
    return {exeDirectory / L"settings.ini", SettingsStorage::PortableExe};
  }
  if (!localAppDataDirectory.empty()) {
    return {localAppDataDirectory / L"TF2 Demo Player" / L"settings.ini",
      SettingsStorage::LocalAppData};
  }
  return {{}, SettingsStorage::Unavailable};
}

// Where this process's settings live and why. settingsPath() is the path alone;
// settingsStorage() is the provenance the startup trace records.
SettingsPathDecision settingsPathDecision();
SettingsStorage settingsStorage();
// The directory the running executable sits in. Empty when Windows cannot
// answer; callers must not fall back to a bare name.
std::filesystem::path executableDirectory();
inline constexpr bool kDemoDiskCacheEnabled = true;
std::filesystem::path demoCacheDirectory();
bool setDemoCacheDirectory(const std::filesystem::path& directory);
std::filesystem::path settingsPath();
bool loadUiEnglish();
bool saveUiEnglish(bool english);
UiLanguage loadUiLanguage();
bool saveUiLanguage(UiLanguage language);
UiTheme loadUiTheme();
bool saveUiTheme(UiTheme theme);
// Read settings from, and write them to, this path for the whole process. For
// callers that must not touch the user's real settings file: an acceptance run
// pins its own FOV contract, and a gate whose expected value came out of
// `%LOCALAPPDATA%` would be reading the machine rather than the build. Passing a
// path that does not exist is the useful case -- it makes the compiled defaults
// the input. Must be set before `loadSettings()`; a later call changes where the
// exit-time save goes and nothing else.
void setSettingsFileOverride(const std::filesystem::path& file);
PersistentSettings loadSettings();
bool saveSettings(const PersistentSettings& settings);

} // namespace tf2::native
