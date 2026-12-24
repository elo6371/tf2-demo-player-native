#include "settings_store.h"

#include "ini_section.h"
#include "ui_strings.h"
#include "main_internal.h"
#include "viewmodel.h"
// CA-04 (task-25): kViewModelSourceHorizontalFovInt, the value the switch's own
// default starts at. Kept next to the conversion it belongs to rather than
// duplicated here.
#include "viewmodel_projection.h"

#include <Windows.h>
#include <shlobj.h>
#include <cstdlib>
#include <iterator>

namespace tf2::native {

namespace {
constexpr wchar_t kSection[] = L"renderer";
constexpr wchar_t kDetectionSection[] = L"detection";
// Empty means "resolve automatically". Set by setSettingsFileOverride.
std::filesystem::path g_settingsFileOverride;

int readSectionInt(const std::filesystem::path& file, const wchar_t* section,
    const wchar_t* key, int fallback) {
  return GetPrivateProfileIntW(section, key, fallback, file.c_str());
}

int readInt(const std::filesystem::path& file, const wchar_t* key, int fallback) {
  return readSectionInt(file, kSection, key, fallback);
}

bool readBool(const std::filesystem::path& file, const wchar_t* key, bool fallback) {
  return readInt(file, key, fallback ? 1 : 0) != 0;
}

bool hasSectionKey(const std::filesystem::path& file, const wchar_t* section, const wchar_t* key) {
  wchar_t buffer[4]{};
  const DWORD copied = GetPrivateProfileStringW(section, key, L"\x01", buffer, 4, file.c_str());
  return copied > 0 && buffer[0] != L'\x01';
}

bool hasKey(const std::filesystem::path& file, const wchar_t* key) {
  return hasSectionKey(file, kSection, key);
}

bool writeSectionInt(const std::filesystem::path& file, const wchar_t* section,
    const wchar_t* key, int value) {
  wchar_t buffer[32]{};
  _snwprintf_s(buffer, _TRUNCATE, L"%d", value);
  return WritePrivateProfileStringW(section, key, buffer, file.c_str()) != FALSE;
}

bool writeInt(const std::filesystem::path& file, const wchar_t* key, int value) {
  return writeSectionInt(file, kSection, key, value);
}

bool writeBool(const std::filesystem::path& file, const wchar_t* key, bool value) {
  return writeInt(file, key, value ? 1 : 0);
}

std::filesystem::path localAppDataDirectory() {
  PWSTR appData = nullptr;
  std::filesystem::path base;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &appData))) {
    base = appData;
    CoTaskMemFree(appData);
  } else {
    wchar_t* fallback = nullptr;
    size_t length = 0;
    if (_wdupenv_s(&fallback, &length, L"LOCALAPPDATA") == 0 && fallback) {
      base = fallback;
      free(fallback);
    }
  }
  return base;
}

// Whether a settings file can be created in this directory. A permissions test
// is not enough (an ACL can deny a directory that the read-only attribute does
// not mention), so the answer is the operation itself: create a uniquely named
// probe with DELETE_ON_CLOSE and close it. Failure is the only durable reading
// needed, and no file is left behind on the success path.
bool directoryWritable(const std::filesystem::path& directory) {
  if (directory.empty()) return false;
  wchar_t name[64]{};
  _snwprintf_s(name, _TRUNCATE, L".tf2-settings-probe-%lu-%llu.tmp",
    GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
  const std::filesystem::path probe = directory / name;
  HANDLE handle = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  CloseHandle(handle);
  return true;
}
}

std::filesystem::path executableDirectory() {
  // GetModuleFileNameW can truncate, so grow the buffer until the returned
  // length fits. An empty path means the API failed and the caller must not
  // silently fall back to a bare name.
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(
      nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) return {};
    if (length < buffer.size()) {
      buffer.resize(length);
      return std::filesystem::path(buffer).parent_path();
    }
    buffer.resize(buffer.size() * 2);
  }
}

SettingsPathDecision settingsPathDecision() {
  const auto executable = executableDirectory();
  // The executable cannot move within one process, so the directory probe runs
  // once even though settingsPath() is called on load and on every save.
  static const bool portableWritable = directoryWritable(executable);
  return resolveSettingsPath(g_settingsFileOverride, executable,
    localAppDataDirectory(), portableWritable);
}

SettingsStorage settingsStorage() {
  return settingsPathDecision().storage;
}

std::filesystem::path settingsPath() {
  return settingsPathDecision().path;
}

UiLanguage loadUiLanguage() {
  const auto file = settingsPath();
  if (file.empty()) return UiLanguage::English;
  wchar_t language[8]{};
  GetPrivateProfileStringW(L"ui", L"language", L"", language, 8, file.c_str());
  if (language[0]) {
    if (lstrcmpiW(language, L"ko") == 0) return UiLanguage::Korean;
    if (lstrcmpiW(language, L"zh") == 0) return UiLanguage::Chinese;
    if (lstrcmpiW(language, L"en") == 0) return UiLanguage::English;
  }
  return GetPrivateProfileIntW(L"display", L"english", 1, file.c_str()) != 0
    ? UiLanguage::English : UiLanguage::Chinese;
}

bool saveUiLanguage(UiLanguage language) {
  const auto file = settingsPath();
  if (file.empty()) return false;
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  const wchar_t* codeW = language == UiLanguage::Korean ? L"ko"
    : (language == UiLanguage::Chinese ? L"zh" : L"en");
  const char* codeA = language == UiLanguage::Korean ? "ko"
    : (language == UiLanguage::Chinese ? "zh" : "en");
  if (!WritePrivateProfileStringW(L"ui", L"language", codeW, file.c_str())) return false;
  setUiLanguage(language);
  main_internal::traceFmt("ui: language=%s applied surfaces=6", codeA);
  return true;
}

bool loadUiEnglish() {
  return loadUiLanguage() == UiLanguage::English;
}

bool saveUiEnglish(bool english) {
  return saveUiLanguage(english ? UiLanguage::English : UiLanguage::Chinese);
}

UiTheme loadUiTheme() {
  const auto file = settingsPath();
  if (file.empty()) return UiTheme::Original;
  wchar_t themeBuf[32]{};
  GetPrivateProfileStringW(L"ui", L"theme", L"", themeBuf, 32, file.c_str());
  return parseUiTheme(themeBuf);
}

bool saveUiTheme(UiTheme theme) {
  setUiTheme(theme);
  const auto file = settingsPath();
  if (file.empty()) return false;
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  if (!WritePrivateProfileStringW(L"ui", L"theme", uiThemeKeyW(theme), file.c_str())) return false;
  main_internal::traceFmt("ui: theme=%s saved", uiThemeKey(theme));
  return true;
}

PersistentSettings loadSettings() {
  PersistentSettings result{};
  // W-1 (2026-11-17): the compiled default when there is no settings file at all
  // -- the sky is on. This is the same value the `skybox` key falls back to
  // below; it is set before the early return so "no file" and "file without the
  // key" cannot disagree.
  result.render.skybox = true;
  const auto file = settingsPath();
  if (file.empty()) return result;
  if (readBool(file, L"lowMemoryQuality", false)) {
    result.render = RenderSettings::fromPreset(QualityPreset::LowMemory);
  } else if (readBool(file, L"standardQuality", false)) {
    result.render = RenderSettings::fromPreset(QualityPreset::Standard);
  }
  result.render.skybox = readBool(file, L"skybox", true);
  const auto defaultScalePercent = static_cast<int>(result.render.renderScale * 100.0f + 0.5f);
  result.render.renderScale =
      static_cast<float>(readInt(file, L"renderScalePercent", defaultScalePercent)) / 100.0f;
  // CA-04/N18 (task-25): the two switches. Both default to false, so a file that
  // has never carried them draws the frame the pinned captures came from -- the
  // vertical 90 and the two separate near/far solvers.
  result.render.viewModelSourceFov = readBool(file, L"viewModelSourceFov", false);
  result.render.viewModelUnifiedProjection = readBool(file, L"viewModelUnifiedProjection", false);
  result.render.viewModelFov = static_cast<float>(
    migrateLegacyViewModelFov(readInt(file, L"viewModelFov", kDefaultViewModelFovInt)));
  // CA-04 (task-25): a second key rather than a second meaning for viewModelFov.
  // `viewModelFov` is always vertical and keeps its own history (80 -> 90
  // migration, the 40..120 clamp); the horizontal angle this switch measures from
  // gets its own key, so turning the switch off cannot reinterpret a number the
  // file already carried.
  result.render.viewModelSourceFovDegrees = static_cast<float>(
    clampViewModelFov(static_cast<float>(readInt(file, L"viewModelSourceFovDegrees",
      kViewModelSourceHorizontalFovInt))));
  // World camera FOV uses Source's horizontal-at-4:3 convention. Never inherit
  // viewModelFov here: that legacy coupling made a weapon setting move the map.
  result.render.worldFov = static_cast<float>(readInt(file, L"worldFov", 90));
  result.render.vsync = readBool(file, L"vsync", false);
  // Owner 2026-11-26 19:45: the two texture knobs. Their fallbacks are the
  // compiled defaults (2 and 512), so a file written before these keys existed --
  // or no file at all -- still reads the values every pinned capture was made
  // with. Nothing writes these keys yet except saveSettings below, which is the
  // one ini writer; that is deliberate, the defaults do not move here.
  result.render.textureMipBias = readInt(file, L"textureMipBias", 2);
  result.render.textureAtlasMax = readInt(file, L"textureAtlasMax", 512);
  // A key already in the file is a request the last run made, and this run inherits
  // it; a missing key stays missing, so the writer never invents one from a preset.
  result.textureMipBiasGiven = hasKey(file, L"textureMipBias");
  result.textureAtlasMaxGiven = hasKey(file, L"textureAtlasMax");
  result.antiAliasingQualityGiven = hasKey(file, L"antiAliasingQuality");
  if (result.antiAliasingQualityGiven) {
    result.render.antiAliasingQuality = readInt(file, L"antiAliasingQuality", result.render.antiAliasingQuality);
  }
  result.anisotropicLevelGiven = hasKey(file, L"anisotropicLevel");
  if (result.anisotropicLevelGiven) {
    result.render.anisotropicLevel = readInt(file, L"anisotropicLevel", result.render.anisotropicLevel);
  }
  result.modelLodGiven = hasKey(file, L"modelLod");
  if (result.modelLodGiven) result.render.modelLod = readInt(file, L"modelLod", result.render.modelLod);
  result.worldSky3dGiven = hasKey(file, L"worldSky3d");
  if (result.worldSky3dGiven) result.render.worldSky3d = readBool(file, L"worldSky3d", result.render.worldSky3d);
  result.waterSurfaceGiven = hasKey(file, L"waterSurface");
  if (result.waterSurfaceGiven) result.render.waterSurface = readBool(file, L"waterSurface", result.render.waterSurface);
  result.worldLightsGiven = hasKey(file, L"worldLights");
  if (result.worldLightsGiven) result.render.worldLights = readBool(file, L"worldLights", result.render.worldLights);
  // A16 (2026-12-02): player cosmetics. TRUE fallback: the owner asked for a
  // toggle, and the compiled default must draw them. `cosmeticsGiven` is
  // presence in the file, so a file that never carried the key is not rewritten
  // by the save path below (the same "asked" rule as the two knobs above).
  result.render.cosmetics = readBool(file, L"cosmetics", true);
  result.cosmeticsGiven = hasKey(file, L"cosmetics");
  result.render.halloweenCosmetics = readBool(file, L"halloweenCosmetics", true);
  result.halloweenCosmeticsGiven = hasKey(file, L"halloweenCosmetics");
  // T52: the overlay's two keys. They are read here, with everything else, so a
  // gate that pins its own settings file makes the COMPILED default the input --
  // "no stored value" is then reachable from a gate instead of being whatever
  // this machine happens to have saved.
  result.render.outlineEnabled = readBool(file, L"outline", false);

  result.render.outlineDepthTested = readInt(file, L"outline_depth", 0) == 1;

  // T53: the trajectory overlay. The defaults here are the compiled defaults and
  // they MATTER: projectileTrajectory defaults to false, so a settings file
  // written before this feature existed, or none at all, leaves every existing
  // capture's pixels exactly where they were. That is the whole reason the field
  // is read with a false fallback rather than being enabled anywhere.
  result.render.projectileTrajectory = readBool(file, L"projectileTrajectory", false);
  result.render.playerSightLines = readBool(file, L"playerSightLines", false);
  result.playerSightLinesGiven = hasKey(file, L"playerSightLines");
  result.render.ragdolls = readBool(file, L"ragdolls", true);
  result.ragdollsGiven = hasKey(file, L"ragdolls");
  result.render.workspaceFollowOnlyKills = readBool(file, L"workspaceFollowOnlyKills", true);
  result.render.showDamageNumbers = readBool(file, L"showDamageNumbers", true);
  result.render.burningVignette = readBool(file, L"burningVignette", true);
  result.render.critHitText = readBool(file, L"critHitText", true);
  // -1 is "all players" and it is the fallback, so an unset key means "all", not
  // "entity 0" -- 0 is the world entity and is a real index.
  result.render.selectedPlayerEntity = static_cast<std::int32_t>(
    readInt(file, L"selectedPlayerEntity", -1));
  result.render.trajectoryLingerMs = readInt(file, L"trajectoryLingerMs", 500);
  result.render.trajectoryQuality = readInt(file, L"trajectoryQuality", 1) == 0
    ? RenderSettings::TrajectoryQuality::Low : RenderSettings::TrajectoryQuality::High;
  // SET-1: feature toggles in [renderer], tracked with hasKey() so an untouched
  // settings.ini keeps its exact bytes on save.
  result.features.firstPersonBundle =
    readBool(file, L"firstPersonBundle", result.features.firstPersonBundle);
  result.features.switchAnimation =
    readBool(file, L"switchAnimation", result.features.switchAnimation);
  result.features.bulletTracer =
    readBool(file, L"bulletTracer", result.features.bulletTracer);
  result.features.cosmetics =
    readBool(file, L"cosmetics", result.features.cosmetics);
  result.features.halloweenCosmetics =
    readBool(file, L"halloweenCosmetics", result.features.halloweenCosmetics);
  result.firstPersonBundleGiven = hasKey(file, L"firstPersonBundle");
  result.switchAnimationGiven = hasKey(file, L"switchAnimation");
  result.bulletTracerGiven = hasKey(file, L"bulletTracer");
  result.cosmeticsGiven = hasKey(file, L"cosmetics");
  result.halloweenCosmeticsGiven = hasKey(file, L"halloweenCosmetics");
  result.detection.rapidFireEnabled =
    readSectionInt(file, kDetectionSection, L"rapidFireEnabled", 0) != 0;
  result.detection.sharpTurnDegPerTick = static_cast<double>(
    readSectionInt(file, kDetectionSection, L"sharpTurnDegPerTick", 180));
  if (result.detection.sharpTurnDegPerTick < 45.0 || result.detection.sharpTurnDegPerTick > 360.0) {
    result.detection.sharpTurnDegPerTick = 180.0;
  }
  result.detection.qualificationWindowTicks =
    readSectionInt(file, kDetectionSection, L"qualificationWindowTicks", 20000);
  if (result.detection.qualificationWindowTicks < 0) {
    result.detection.qualificationWindowTicks = 20000;
  }
  result.detection.qualificationMinHits =
    readSectionInt(file, kDetectionSection, L"qualificationMinHits", 2);
  if (result.detection.qualificationMinHits < 1) {
    result.detection.qualificationMinHits = 2;
  }
  result.rapidFireEnabledGiven = hasSectionKey(file, kDetectionSection, L"rapidFireEnabled");
  result.sharpTurnDegGiven = hasSectionKey(file, kDetectionSection, L"sharpTurnDegPerTick");
  result.qualificationWindowGiven = hasSectionKey(file, kDetectionSection, L"qualificationWindowTicks");
  result.qualificationMinHitsGiven = hasSectionKey(file, kDetectionSection, L"qualificationMinHits");
  result.render.normalize();
  std::wstring root(32768, L'\0');
  GetPrivateProfileStringW(kSection, L"tfRoot", L"", root.data(),
    static_cast<DWORD>(root.size()), file.c_str());
  if (root[0] != L'\0') {
    std::error_code error;
    const auto canonical = std::filesystem::weakly_canonical(std::filesystem::path(root.c_str()), error);
    if (!error && !canonical.empty()) result.tfRoot = canonical;
  }
  return result;
}

std::filesystem::path demoCacheDirectory() {
  std::wstring path(32768, L'\0');
  const DWORD length = GetPrivateProfileStringW(L"demo", L"cacheDirectory", L"",
    path.data(), static_cast<DWORD>(path.size()), settingsPath().c_str());
  if (length > 0 && length < path.size() - 1) {
    path.resize(length);
    const std::filesystem::path configured(path);
    if (configured.is_absolute()) return configured;
  }
  return executableDirectory() / L"demo-data";
}

bool setDemoCacheDirectory(const std::filesystem::path& directory) {
  if (!directory.empty() && !directory.is_absolute()) return false;
  std::error_code error;
  if (!directory.empty()) {
    std::filesystem::create_directories(directory, error);
    if (error) return false;
  }
  return WritePrivateProfileStringW(L"demo", L"cacheDirectory",
    directory.empty() ? nullptr : directory.c_str(), settingsPath().c_str()) != 0;
}

bool saveSettings(const PersistentSettings& settings) {
  const auto file = settingsPath();
  if (file.empty()) return false;
  const auto temporary = file.wstring() + L".tmp";
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  if (error) return false;
  RenderSettings render = settings.render;
  render.normalize();
  DeleteFileW(temporary.c_str());
  if (((render.preset == QualityPreset::LowMemory || hasKey(file, L"lowMemoryQuality"))
        && !writeBool(temporary, L"lowMemoryQuality", render.preset == QualityPreset::LowMemory))
      || ((render.preset == QualityPreset::Standard || hasKey(file, L"standardQuality"))
        && !writeBool(temporary, L"standardQuality", render.preset == QualityPreset::Standard))
      || !writeInt(temporary, L"renderScalePercent", static_cast<int>(render.renderScale * 100.0f + 0.5f))
      || !writeInt(temporary, L"viewModelFov", static_cast<int>(render.viewModelFov + 0.5f))
      || !writeInt(temporary, L"worldFov", static_cast<int>(render.worldFov + 0.5f))
      || !writeBool(temporary, L"vsync", render.vsync)
      // Owner 2026-11-26 20:15 (lead): the two texture knobs are a deliberate
      // exception to T53 below, and they are written only when this run ASKED for
      // them (PersistentSettings' two `*Given` flags: the switch was passed, or the
      // file being loaded already carried the key). The gate records the settings
      // file's sha (D-37), so a run that passed neither switch must leave the file
      // byte for byte as it found it. Value-based tests cannot deliver that: the
      // Standard preset rewrites the mip bias to 0 and the exit path saves the
      // renderer's copy, so `--quality standard` would write a key by itself; and a
      // test against the preset's default would still write one for a legacy file
      // whose `preset=1` has no mip key. "Asked" is the only predicate that leaves an
      // unasked file alone, and it keeps a key the user did ask for even when the
      // value happens to equal a default.
      || (settings.textureMipBiasGiven
          && !writeInt(temporary, L"textureMipBias", render.textureMipBias))
      || (settings.textureAtlasMaxGiven
          && !writeInt(temporary, L"textureAtlasMax", render.textureAtlasMax))
      || (settings.antiAliasingQualityGiven
          && !writeInt(temporary, L"antiAliasingQuality", render.antiAliasingQuality))
      || (settings.anisotropicLevelGiven
          && !writeInt(temporary, L"anisotropicLevel", render.anisotropicLevel))
      || (settings.modelLodGiven && !writeInt(temporary, L"modelLod", render.modelLod))
      || (settings.worldSky3dGiven && !writeBool(temporary, L"worldSky3d", render.worldSky3d))
      || (settings.waterSurfaceGiven && !writeBool(temporary, L"waterSurface", render.waterSurface))
      || (settings.worldLightsGiven && !writeBool(temporary, L"worldLights", render.worldLights))
      // A16 (2026-12-02): written only when this run asked for it, for the same
      // reason as the two knobs above and one more: the field defaults to TRUE,
      // so "write when it differs from the default" would add `cosmetics=1` to
      // every old ini the first time it was loaded. `cosmeticsGiven` is the
      // predicate that still persists an explicit --cosmetics off.
      || (settings.cosmeticsGiven
          && !writeBool(temporary, L"cosmetics", render.cosmetics))
      || (settings.halloweenCosmeticsGiven
          && !writeBool(temporary, L"halloweenCosmetics", render.halloweenCosmetics))
      // CA-04/N18 (task-25): the same "asked" rule as the two knobs above, with
      // "asked" = the switch is on OR the file already carries the key. A run that
      // never touched these switches, on a file that never carried the keys, leaves
      // the file byte for byte as it found it; a file that already carries one gets
      // it rewritten, so turning a switch off is a decision the next run can read
      // instead of a key that stays stuck at 1.
      || ((render.viewModelSourceFov || hasKey(file, L"viewModelSourceFov"))
          && !writeBool(temporary, L"viewModelSourceFov", render.viewModelSourceFov))
      || ((render.viewModelSourceFov || hasKey(file, L"viewModelSourceFovDegrees"))
          && !writeInt(temporary, L"viewModelSourceFovDegrees",
                       static_cast<int>(render.viewModelSourceFovDegrees + 0.5f)))
      || ((render.viewModelUnifiedProjection || hasKey(file, L"viewModelUnifiedProjection"))
          && !writeBool(temporary, L"viewModelUnifiedProjection", render.viewModelUnifiedProjection))
      // SET-1: write feature toggles only when asked (*Given) or already present
      // in settings.ini, so existing tests/pins stay byte-for-byte identical.
      || ((settings.firstPersonBundleGiven || hasKey(file, L"firstPersonBundle"))
          && !writeBool(temporary, L"firstPersonBundle", settings.features.firstPersonBundle))
      || ((settings.switchAnimationGiven || hasKey(file, L"switchAnimation"))
          && !writeBool(temporary, L"switchAnimation", settings.features.switchAnimation))
      || ((settings.bulletTracerGiven || hasKey(file, L"bulletTracer"))
          && !writeBool(temporary, L"bulletTracer", settings.features.bulletTracer))
      || ((settings.cosmeticsGiven || hasKey(file, L"cosmetics"))
          && !writeBool(temporary, L"cosmetics", settings.features.cosmetics))
      || ((settings.halloweenCosmeticsGiven || hasKey(file, L"halloweenCosmetics"))
          && !writeBool(temporary, L"halloweenCosmetics", settings.features.halloweenCosmetics))
      || ((settings.playerSightLinesGiven || hasKey(file, L"playerSightLines"))
          && !writeBool(temporary, L"playerSightLines", render.playerSightLines))
      || ((settings.ragdollsGiven || hasKey(file, L"ragdolls"))
          && !writeBool(temporary, L"ragdolls", render.ragdolls))
      // T52: the overlay's two keys, written here so there is ONE ini writer. A
      // second writer racing this one is how a settings file ends up with half of
      // one round's keys.
      || !writeBool(temporary, L"outline", render.outlineEnabled)
      || !writeInt(temporary, L"outline_depth", render.outlineDepthTested ? 1 : 0)
      // T53: the trajectory overlay's four controls. Written on every save so the
      // file always states what the frame was drawn with -- a setting that only
      // appeared when non-default would leave the reader unable to tell "off" from
      // "never written".
      || !writeBool(temporary, L"projectileTrajectory", render.projectileTrajectory)
      || !writeBool(temporary, L"workspaceFollowOnlyKills", render.workspaceFollowOnlyKills)
      || !writeBool(temporary, L"showDamageNumbers", render.showDamageNumbers)
      || !writeBool(temporary, L"burningVignette", render.burningVignette)
      || !writeBool(temporary, L"critHitText", render.critHitText)
      || !writeInt(temporary, L"selectedPlayerEntity", static_cast<int>(render.selectedPlayerEntity))
      || !writeInt(temporary, L"trajectoryLingerMs", render.trajectoryLingerMs)
      || !writeInt(temporary, L"trajectoryQuality",
                   render.trajectoryQuality == RenderSettings::TrajectoryQuality::Low ? 0 : 1)
      || ((settings.rapidFireEnabledGiven || hasSectionKey(file, kDetectionSection, L"rapidFireEnabled"))
          && !writeSectionInt(temporary, kDetectionSection, L"rapidFireEnabled",
                              settings.detection.rapidFireEnabled ? 1 : 0))
      || ((settings.sharpTurnDegGiven || hasSectionKey(file, kDetectionSection, L"sharpTurnDegPerTick"))
          && !writeSectionInt(temporary, kDetectionSection, L"sharpTurnDegPerTick",
                              static_cast<int>(settings.detection.sharpTurnDegPerTick + 0.5)))
      || ((settings.qualificationWindowGiven || hasSectionKey(file, kDetectionSection, L"qualificationWindowTicks"))
          && !writeSectionInt(temporary, kDetectionSection, L"qualificationWindowTicks",
                              settings.detection.qualificationWindowTicks))
      || ((settings.qualificationMinHitsGiven || hasSectionKey(file, kDetectionSection, L"qualificationMinHits"))
          && !writeSectionInt(temporary, kDetectionSection, L"qualificationMinHits",
                              settings.detection.qualificationMinHits))) {
    DeleteFileW(temporary.c_str());
    return false;
  }
  const auto root = settings.tfRoot.lexically_normal();
  if (!WritePrivateProfileStringW(kSection, L"tfRoot", root.c_str(), temporary.c_str())) {
    DeleteFileW(temporary.c_str());
    return false;
  }
  // T50: carry every other section across. The bookmarks ([camera]) and the key
  // table ([keys]) share this file, and this writer rebuilds it from empty, so
  // without this an exit would delete both -- a data loss that reads as "the
  // settings were reset" and that no gate would have caught, because every
  // existing gate reads [renderer] only. The copy runs before the temp file is
  // moved into place, so a failure leaves the old file untouched.
  if (!copyIniSectionsExcept(file, temporary, kSection)) {
    DeleteFileW(temporary.c_str());
    return false;
  }
  WritePrivateProfileStringW(nullptr, nullptr, nullptr, temporary.c_str());
  if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(temporary.c_str());
    return false;
  }
  return true;
}

void setSettingsFileOverride(const std::filesystem::path& file) {
  g_settingsFileOverride = file;
}

} // namespace tf2::native
