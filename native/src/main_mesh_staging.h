#pragma once

#include <Windows.h>
#include <cstdint>
#include <vector>

namespace tf2::native {
struct ModelDrawVertex;

namespace main_internal {

struct StagedMeshVertices {
  std::uint64_t offset = 0;
  std::uint32_t count = 0;
};

// Stores the prepared vertices for this replay, including any baked transforms.
// Appended during initial asset preparation and read during GPU uploads.
class MeshStagingFile {
public:
  MeshStagingFile() = default;
  ~MeshStagingFile();
  MeshStagingFile(const MeshStagingFile&) = delete;
  MeshStagingFile& operator=(const MeshStagingFile&) = delete;

  bool stage(std::vector<ModelDrawVertex>& vertices, StagedMeshVertices& staged);
  bool read(const StagedMeshVertices& staged, std::vector<ModelDrawVertex>& out) const;
  std::uint64_t size() const { return size_; }

private:
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::uint64_t size_ = 0;
};

}  // namespace main_internal
}  // namespace tf2::native
