#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <vector>
#include <string>

namespace tf2::native {

class VpkArchive;
class VpkArchiveSet;

// AUTOCFG (owner 2026-12-03): where the startup tf root came from and which
// paths were examined. Kept apart from AssetRoot because the DECISION must be
// testable without a TF2 install: a probe supplies its own validator, so
// "found on the third candidate", "the stored root wins" and "nothing found"
// are assertions on values, not on this machine's disk.
struct StartupTfRootResolution {
  std::filesystem::path root;
  std::vector<std::filesystem::path> searched;
  bool found = false;
  // True when the caller supplied an explicit root. In that case `root` is the
  // caller's path even when it is invalid: a command-line root is an operator
  // decision and the product reports it as missing instead of looking elsewhere.
  bool explicitRoot = false;
};

// Ordered search. With a non-empty explicitRoot it is the only candidate.
// Otherwise the first candidate the validator accepts wins; empty and duplicate
// candidates are skipped, and `searched` records what was examined in order.
// The default validator is AssetRoot::fromPath(candidate).valid().
using TfRootValidator = std::function<bool(const std::filesystem::path&)>;
StartupTfRootResolution resolveStartupTfRoot(
  const std::vector<std::filesystem::path>& candidates,
  const std::filesystem::path& explicitRoot,
  const TfRootValidator& isValid = {});

struct AssetRoot {
  std::filesystem::path tfDirectory;
  // Archives already mounted by the product before the model lookup cache opens.
  std::vector<std::shared_ptr<const VpkArchive>> mountedArchives;
  // Filled on first use by archives(). Shared so that copies of AssetRoot stay
  // cheap and every lookup in one process reuses the same parsed directory
  // trees. See VpkArchiveSet for why re-opening them per lookup was fatal.
  mutable std::shared_ptr<const VpkArchiveSet> vpkArchives;

  static AssetRoot fromPath(const std::filesystem::path& path);
  static AssetRoot findInstalled(const std::vector<std::filesystem::path>& candidates);
  static std::vector<std::filesystem::path> steamLibraryCandidates(
    const std::vector<std::filesystem::path>& steamRoots);
  bool valid() const;
  std::filesystem::path resolve(const std::filesystem::path& relative) const;
  // All *_dir.vpk under tfDirectory, opened once for the lifetime of this root.
  const VpkArchiveSet& archives() const;
  std::string describe() const;
};

} // namespace tf2::native
