#include "main_mesh_staging.h"

#include "model_loader.h"

#include <limits>
#include <type_traits>

namespace tf2::native::main_internal {
namespace {

static_assert(std::is_trivially_copyable_v<ModelDrawVertex>);

HANDLE createStagingFile() {
  wchar_t directory[MAX_PATH]{};
  const DWORD length = GetTempPathW(MAX_PATH, directory);
  if (length == 0 || length >= MAX_PATH) return INVALID_HANDLE_VALUE;
  wchar_t path[MAX_PATH]{};
  if (!GetTempFileNameW(directory, L"tfm", 0, path)) return INVALID_HANDLE_VALUE;
  const HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
      OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (file == INVALID_HANDLE_VALUE) DeleteFileW(path);
  return file;
}

bool seek(HANDLE file, std::uint64_t offset) {
  LARGE_INTEGER position{};
  position.QuadPart = static_cast<LONGLONG>(offset);
  return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

}  // namespace

MeshStagingFile::~MeshStagingFile() {
  if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
}

bool MeshStagingFile::stage(std::vector<ModelDrawVertex>& vertices, StagedMeshVertices& staged) {
  if (staged.count != 0 || vertices.empty()
      || vertices.size() > (std::numeric_limits<DWORD>::max)() / sizeof(ModelDrawVertex)) return false;
  const auto bytes = static_cast<DWORD>(vertices.size() * sizeof(ModelDrawVertex));
  if (size_ > static_cast<std::uint64_t>((std::numeric_limits<LONGLONG>::max)()) - bytes) return false;
  if (file_ == INVALID_HANDLE_VALUE) file_ = createStagingFile();
  DWORD written = 0;
  if (file_ == INVALID_HANDLE_VALUE || !seek(file_, size_)
      || !WriteFile(file_, vertices.data(), bytes, &written, nullptr) || written != bytes) return false;
  staged = {size_, static_cast<std::uint32_t>(vertices.size())};
  size_ += bytes;
  std::vector<ModelDrawVertex>{}.swap(vertices);
  return true;
}

bool MeshStagingFile::read(const StagedMeshVertices& staged, std::vector<ModelDrawVertex>& out) const {
  out.clear();
  const std::uint64_t bytes = static_cast<std::uint64_t>(staged.count) * sizeof(ModelDrawVertex);
  if (file_ == INVALID_HANDLE_VALUE || bytes == 0 || bytes > (std::numeric_limits<DWORD>::max)()
      || staged.offset > size_ || bytes > size_ - staged.offset || !seek(file_, staged.offset)) return false;
  out.resize(staged.count);
  DWORD read = 0;
  if (!ReadFile(file_, out.data(), static_cast<DWORD>(bytes), &read, nullptr) || read != bytes) {
    out.clear();
    return false;
  }
  return true;
}

}  // namespace tf2::native::main_internal
