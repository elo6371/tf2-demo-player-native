#include "native_renderer.h"
#include "native_renderer_shaders.h"
#include "renderer_internal.h"

#include "entity_model.h"
#include "hud_font.h"
#include "hud_text.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <DirectXMath.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {

namespace {

constexpr std::uint32_t kDxbcCacheMagic = 0x31434244u;  // "DBC1"
constexpr std::uint32_t kDxbcCacheVersion = 1u;

std::uint64_t fnv1a64(const void* data, std::size_t size, std::uint64_t seed) noexcept {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::uint64_t h = seed;
  for (std::size_t i = 0; i < size; ++i) {
    h ^= static_cast<std::uint64_t>(bytes[i]);
    h *= 1099511628211ull;
  }
  return h;
}

void hashShaderKey(const char* source, std::size_t sourceLen, const char* entry, const char* target,
    UINT flags, std::uint64_t& outA, std::uint64_t& outB) noexcept {
  const auto hashOne = [&](std::uint64_t seed) {
    std::uint64_t h = fnv1a64(target, std::strlen(target), seed);
    h = fnv1a64("|", 1, h);
    h = fnv1a64(entry, std::strlen(entry), h);
    h = fnv1a64(&flags, sizeof(flags), h);
    h = fnv1a64(&sourceLen, sizeof(sourceLen), h);
    return fnv1a64(source, sourceLen, h);
  };
  outA = hashOne(14695981039346656037ull);
  outB = hashOne(0x9e3779b97f4a7c15ull);
}

std::filesystem::path dxbcCacheDirectory() {
  const char* disabled = std::getenv("TF2_DISABLE_SHADER_CACHE");
  if (disabled && disabled[0] == '1' && disabled[1] == '\0') return {};
  if (const char* overrideDir = std::getenv("TF2_SHADER_CACHE_DIR")) {
    if (overrideDir[0] != '\0') return std::filesystem::path(overrideDir);
  }
  if (const char* localAppData = std::getenv("LOCALAPPDATA")) {
    if (localAppData[0] != '\0') {
      return std::filesystem::path(localAppData) / "TF2DemoPlayer" / "shader_cache";
    }
  }
  std::error_code ec;
  const auto tmp = std::filesystem::temp_directory_path(ec);
  if (ec || tmp.empty()) return {};
  return tmp / "TF2DemoPlayer" / "shader_cache";
}

struct DxbcCacheHeader {
  std::uint32_t magic = kDxbcCacheMagic;
  std::uint32_t version = kDxbcCacheVersion;
  std::uint64_t hashA = 0;
  std::uint64_t hashB = 0;
  std::uint64_t sourceLen = 0;
  std::uint64_t bytecodeSize = 0;
  std::uint64_t bytecodeHash = 0;
};

bool tryLoadCachedDxbc(const std::filesystem::path& cachePath, std::uint64_t hashA,
    std::uint64_t hashB, std::size_t sourceLen, Microsoft::WRL::ComPtr<ID3DBlob>& bytecode) {
  if (cachePath.empty()) return false;
  std::ifstream input(cachePath, std::ios::binary);
  if (!input) return false;
  DxbcCacheHeader header{};
  if (!input.read(reinterpret_cast<char*>(&header), sizeof(header))) return false;
  if (header.magic != kDxbcCacheMagic || header.version != kDxbcCacheVersion
      || header.hashA != hashA || header.hashB != hashB
      || header.sourceLen != static_cast<std::uint64_t>(sourceLen)
      || header.bytecodeSize == 0 || header.bytecodeSize > 16ull * 1024ull * 1024ull) {
    return false;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(header.bytecodeSize));
  if (!input.read(reinterpret_cast<char*>(bytes.data()),
          static_cast<std::streamsize>(bytes.size()))) {
    return false;
  }
  if (fnv1a64(bytes.data(), bytes.size(), 14695981039346656037ull) != header.bytecodeHash) {
    return false;
  }
  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  if (FAILED(D3DCreateBlob(bytes.size(), blob.GetAddressOf())) || !blob) return false;
  std::memcpy(blob->GetBufferPointer(), bytes.data(), bytes.size());
  bytecode = std::move(blob);
  return true;
}

void saveCachedDxbc(const std::filesystem::path& cachePath, std::uint64_t hashA,
    std::uint64_t hashB, std::size_t sourceLen, ID3DBlob* bytecode) {
  if (cachePath.empty() || !bytecode) return;
  const auto size = bytecode->GetBufferSize();
  const auto* ptr = bytecode->GetBufferPointer();
  if (size == 0 || !ptr) return;
  std::error_code ec;
  std::filesystem::create_directories(cachePath.parent_path(), ec);
  if (ec) return;
  const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
  auto tempPath = cachePath;
  tempPath += "." + std::to_string(tid) + ".tmp";
  {
    std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
    if (!output) return;
    DxbcCacheHeader header{};
    header.hashA = hashA;
    header.hashB = hashB;
    header.sourceLen = static_cast<std::uint64_t>(sourceLen);
    header.bytecodeSize = static_cast<std::uint64_t>(size);
    header.bytecodeHash = fnv1a64(ptr, size, 14695981039346656037ull);
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    output.write(static_cast<const char*>(ptr), static_cast<std::streamsize>(size));
    output.flush();
    if (!output) {
      output.close();
      std::filesystem::remove(tempPath, ec);
      return;
    }
  }
  if (!MoveFileExW(tempPath.c_str(), cachePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    std::filesystem::remove(tempPath, ec);
  }
}

bool compileShader(const char* source, const char* entry, const char* target,
    Microsoft::WRL::ComPtr<ID3DBlob>& bytecode, HRESULT* compileResult = nullptr) {
  const std::size_t sourceLen = std::strlen(source);
  constexpr UINT kFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
  std::uint64_t hashA = 0;
  std::uint64_t hashB = 0;
  hashShaderKey(source, sourceLen, entry, target, kFlags, hashA, hashB);
  std::filesystem::path cachePath;
  const auto dir = dxbcCacheDirectory();
  if (!dir.empty()) {
    char nameBuf[48];
    std::snprintf(nameBuf, sizeof(nameBuf), "%016llx_%016llx.dxbc",
      static_cast<unsigned long long>(hashA), static_cast<unsigned long long>(hashB));
    cachePath = dir / nameBuf;
    if (tryLoadCachedDxbc(cachePath, hashA, hashB, sourceLen, bytecode)) {
      if (compileResult) *compileResult = S_OK;
      return true;
    }
  }
  Microsoft::WRL::ComPtr<ID3DBlob> errors;
  const HRESULT result = D3DCompile(source, sourceLen, nullptr, nullptr, nullptr,
    entry, target, kFlags, 0, bytecode.GetAddressOf(), errors.GetAddressOf());
  if (compileResult) *compileResult = result;
  if (SUCCEEDED(result) && bytecode) {
    saveCachedDxbc(cachePath, hashA, hashB, sourceLen, bytecode.Get());
  }
  if (FAILED(result) && errors) {
    // OutputDebugString is invisible to every caller in this repo, and a shader
    // is compiled at run time, so a bad edit surfaces as a bare rc=12 from
    // initialize() with no reason attached. Write the HLSL diagnostic to stderr
    // as well: the gate scripts and every manual run redirect it to a log, which
    // is what turns "it exited 12" into "the entity vertex shader failed on
    // line N".
    OutputDebugStringA(static_cast<const char*>(errors->GetBufferPointer()));
    std::fputs("[shader-compile] ", stderr);
    std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
  }
  return SUCCEEDED(result);
}

struct CompiledBlob {
  std::vector<std::uint8_t> data;
  const void* GetBufferPointer() const { return data.data(); }
  SIZE_T GetBufferSize() const { return data.size(); }
  const CompiledBlob* operator->() const { return this; }
};

struct PrecompiledStartupShaders {
  struct Slot {
    CompiledBlob blob;
    HRESULT hr = S_OK;
    bool ok = false;
  };
  std::array<Slot, 23> slots{};
};

PrecompiledStartupShaders compileAllStartupShaders() {
  using namespace tf2::native::shaders;
  struct ShaderSpec {
    const char* source;
    const char* target;
  };
  const std::array<ShaderSpec, 23> specs{{
    {vertexSource, "vs_5_0"},
    {pixelSource, "ps_5_0"},
    {worldVertexSource, "vs_5_0"},
    {worldPixelSource, "ps_5_0"},
    {skyPixelSource, "ps_5_0"},
    {worldClipCaptureGeometrySource, "gs_5_0"},
    {modelVertexSource, "vs_5_0"},
    {modelPixelSource, "ps_5_0"},
    {entityModelVertexSource, "vs_5_0"},
    {overlayVertexSource, "vs_5_0"},
    {overlayPixelSource, "ps_5_0"},
    {overlayLineVertexSource, "vs_5_0"},
    {gameplayFxVertexSource, "vs_5_0"},
    {gameplayFxPixelSource, "ps_5_0"},
    {viewModelVertexSource, "vs_5_0"},
    {viewModelPixelSource, "ps_5_0"},
    {hudVertexSource, "vs_5_0"},
    {hudPixelSource, "ps_5_0"},
    {worldDynamicBrushVertexSource, "vs_5_0"},
    {blurVertexSource, "vs_5_0"},
    {heatVignettePixelSource, "ps_5_0"},
    {trajectoryRibbonVertexSource, "vs_5_0"},
    {trajectoryRibbonPixelSource, "ps_5_0"},
  }};
  PrecompiledStartupShaders result;
  const unsigned hw = std::thread::hardware_concurrency();
  const std::size_t workers = std::min<std::size_t>(
    specs.size(), std::clamp<std::size_t>(hw == 0 ? 4u : hw, 2u, 6u));
  std::atomic<std::size_t> nextJob{0};
  auto runJobs = [&]() {
    while (true) {
      const std::size_t idx = nextJob.fetch_add(1, std::memory_order_relaxed);
      if (idx >= specs.size()) break;
      Microsoft::WRL::ComPtr<ID3DBlob> blob;
      result.slots[idx].ok = compileShader(
        specs[idx].source, "main", specs[idx].target, blob, &result.slots[idx].hr);
      if (result.slots[idx].ok && blob) {
        const auto* bytes = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
        result.slots[idx].blob.data.assign(bytes, bytes + blob->GetBufferSize());
      }
    }
  };
  std::vector<std::future<void>> tasks;
  tasks.reserve(workers > 0 ? workers - 1 : 0);
  for (std::size_t w = 1; w < workers; ++w) tasks.push_back(std::async(std::launch::async, runJobs));
  runJobs();
  for (auto& task : tasks) task.get();
  return result;
}

std::shared_future<PrecompiledStartupShaders> startupShadersFuture() {
  static std::once_flag once;
  static std::shared_future<PrecompiledStartupShaders> future;
  std::call_once(once, []() {
    future = std::async(std::launch::async, compileAllStartupShaders).share();
  });
  return future;
}
}


namespace {
// F0-c: "0" in a fault plan means every call, not "never" -- a pass that retries
// the same surface every frame is the case a single hit cannot exercise.
constexpr unsigned kFaultEveryCall = ~0u;
}  // namespace

// ---- F0-c: the resource-failure seam --------------------------------------
void Renderer::setResourceFaultPlan(const std::string& spec) {
  resourceFaultPlan_.clear();
  std::size_t start = 0;
  while (start < spec.size()) {
    const std::size_t comma = spec.find(',', start);
    const std::string entry = spec.substr(
      start, comma == std::string::npos ? std::string::npos : comma - start);
    start = comma == std::string::npos ? spec.size() : comma + 1;
    if (entry.empty()) continue;
    const std::size_t equals = entry.find('=');
    const std::string name = entry.substr(0, equals);
    if (name.empty()) continue;
    unsigned hits = 1;
    if (equals != std::string::npos) {
      const std::string digits = entry.substr(equals + 1);
      bool parsed = !digits.empty();
      unsigned value = 0;
      for (const char character : digits) {
        if (character < '0' || character > '9') {
          parsed = false;
          break;
        }
        value = value * 10u + static_cast<unsigned>(character - '0');
      }
      // A malformed count stays at one hit instead of quietly becoming every
      // call: a run that armed the wrong number of failures would still pass a
      // "something was refused" check while proving less than it claimed.
      if (parsed) {
        hits = value == 0u ? kFaultEveryCall : value;
      } else {
        std::fprintf(stderr, "[renderer-resource] fault plan: ignoring count in '%s'\n",
          entry.c_str());
      }
    }
    resourceFaultPlan_[name] = hits;
  }
}

bool Renderer::resourceFaultHit(const char* surface) {
  if (resourceFaultPlan_.empty() || !surface) return false;
  const auto entry = resourceFaultPlan_.find(surface);
  if (entry == resourceFaultPlan_.end() || entry->second == 0) return false;
  if (entry->second != kFaultEveryCall) --entry->second;
  return true;
}

bool Renderer::renderTargetBound() const {
  if (!context_) return false;
  // OMGetRenderTargets is a getter: it hands back a reference to whatever is
  // bound right now and changes nothing, so asking between a frame and a
  // resize neither creates nor clears the condition the resize test looks for.
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bound;
  context_->OMGetRenderTargets(1, bound.GetAddressOf(), nullptr);
  return bound != nullptr;
}

bool Renderer::initialize(HWND window) {
  lastError_ = S_OK;
  settings_.normalize();
  window_ = window;
  RECT client{};
  GetClientRect(window_, &client);
  width_ = static_cast<UINT>(client.right - client.left);
  height_ = static_cast<UINT>(client.bottom - client.top);

  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 2;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window_;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  const bool wantWaitable = !deterministicDeviceScheduling_ && !useWarpDevice_;
  swapChainFlags_ = wantWaitable ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0u;
  desc.Flags = swapChainFlags_;

  constexpr std::array<D3D_FEATURE_LEVEL, 2> levels = {
    D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
  };
  constexpr std::array<D3D_FEATURE_LEVEL, 1> legacyLevels = {
    D3D_FEATURE_LEVEL_11_0,
  };
  D3D_FEATURE_LEVEL selected{};
  // D-95 (J): the runtime's internal-thread optimizations are the last source of
  // run-to-run variance once depth, poses and the scene state are identical
  // (D95-P1-FINDINGS section 3). The flag is only accepted at creation, so the
  // decision is taken here, once, from the setter the product calls before
  // initialize(). 0 is today's value and stays 0 for every non-capture run.
  UINT deviceFlags = deterministicDeviceScheduling_
    ? static_cast<UINT>(D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS)
    : 0u;
  // D2D step 2: Direct2D's CreateDevice refuses a D3D11 device that was not
  // created with BGRA support. Only the opt-in D2D shell asks for the flag, so
  // every other run keeps the device flags it pinned.
  if (direct2DInterop_) deviceFlags |= D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  auto create = [&](D3D_DRIVER_TYPE driver, const D3D_FEATURE_LEVEL* requested,
                    UINT requestedCount) {
    return D3D11CreateDeviceAndSwapChain(
      nullptr, driver, nullptr, deviceFlags, requested, requestedCount,
      D3D11_SDK_VERSION, &desc,
      swapChain_.GetAddressOf(), device_.GetAddressOf(), &selected,
      context_.GetAddressOf());
  };
  auto createWithFallback = [&](D3D_DRIVER_TYPE driver) {
    HRESULT result = create(driver, levels.data(), static_cast<UINT>(levels.size()));
    if (FAILED(result) && swapChainFlags_ != 0u) {
      swapChain_.Reset();
      device_.Reset();
      context_.Reset();
      swapChainFlags_ = 0u;
      desc.Flags = 0u;
      result = create(driver, levels.data(), static_cast<UINT>(levels.size()));
    }
    if (result == E_INVALIDARG) {
      swapChain_.Reset();
      device_.Reset();
      context_.Reset();
      result = create(driver, legacyLevels.data(), static_cast<UINT>(legacyLevels.size()));
    }
    return result;
  };
  initStage_ = "createDeviceAndSwapChain";
  HRESULT result = createWithFallback(useWarpDevice_ ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
  if (FAILED(result) && !useWarpDevice_) {
    swapChain_.Reset();
    device_.Reset();
    context_.Reset();
    result = createWithFallback(D3D_DRIVER_TYPE_WARP);
  }
  if (FAILED(result)) { lastError_ = result; return false; }
  deviceCreationFlags_ = deviceFlags;
  // Which device produced the bytes. The fallback chain above may have landed on
  // WARP; a reading that claims "capture ran on the hardware adapter" has to name
  // the adapter it actually got.
  {
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    Microsoft::WRL::ComPtr<IDXGIAdapter> dxgiAdapter;
    if (SUCCEEDED(device_.As(&dxgiDevice)) && dxgiDevice
        && SUCCEEDED(dxgiDevice->GetAdapter(dxgiAdapter.GetAddressOf())) && dxgiAdapter) {
      DXGI_ADAPTER_DESC adapterDesc{};
      if (SUCCEEDED(dxgiAdapter->GetDesc(&adapterDesc))) {
        const int nameBytes = WideCharToMultiByte(CP_UTF8, 0, adapterDesc.Description, -1,
          nullptr, 0, nullptr, nullptr);
        if (nameBytes > 1) {
          std::string name(static_cast<std::size_t>(nameBytes), '\0');
          WideCharToMultiByte(CP_UTF8, 0, adapterDesc.Description, -1,
            name.data(), nameBytes, nullptr, nullptr);
          name.resize(static_cast<std::size_t>(nameBytes - 1));
          deviceAdapterName_ = name;
        }
      }
    }
  }
  // S1 (2026-11-23): DXGI watches this window's message queue and, left alone,
  // answers Alt+Enter by putting the swap chain into EXCLUSIVE fullscreen itself.
  // Nothing in the renderer handles that transition (no ResizeBuffers on the mode
  // change, no SetFullscreenState(FALSE) before release), and the product's
  // fullscreen is borderless and owned by the window (main_ui.cpp). So DXGI is
  // told to keep out. The factory is the swap chain's own parent: the association
  // only takes effect on the factory that created it. Best effort -- a failure
  // leaves today's behaviour, it does not stop the renderer.
  {
    Microsoft::WRL::ComPtr<IDXGIFactory> factory;
    if (SUCCEEDED(swapChain_->GetParent(__uuidof(IDXGIFactory),
          reinterpret_cast<void**>(factory.GetAddressOf()))) && factory) {
      factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
    }
  }
  if ((swapChainFlags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0u) {
    Microsoft::WRL::ComPtr<IDXGISwapChain2> swapChain2;
    if (SUCCEEDED(swapChain_.As(&swapChain2)) && swapChain2) {
      swapChain2->SetMaximumFrameLatency(1u);
      frameLatencyWaitable_ = swapChain2->GetFrameLatencyWaitableObject();
    }
  }
  initStage_ = "createTarget";
  if (!createTarget(width_, height_)) {
    lastError_ = E_FAIL;
    return false;
  }
  initStage_ = "createPipeline";
  if (!createPipeline()) {
    lastError_ = E_FAIL;
    return false;
  }
  initStage_ = "ready";
  return true;
}

void Renderer::precompileStartupShadersAsync() {
  (void)startupShadersFuture();
}

bool Renderer::createPipeline() {
  // T77: the programs are compiled from src/native_renderer_shaders.cpp;
  // this function now only creates the state that uses them.
  using namespace tf2::native::shaders;
  const auto& precompiled = startupShadersFuture().get();
  const auto& shaderJobs = precompiled.slots;
  const auto& vertexBytecode = shaderJobs[0].blob;
  const auto& pixelBytecode = shaderJobs[1].blob;
  const auto& worldVertexBytecode = shaderJobs[2].blob;
  const auto& worldPixelBytecode = shaderJobs[3].blob;
  const auto& skyPixelBytecode = shaderJobs[4].blob;
  const auto& worldClipCaptureBytecode = shaderJobs[5].blob;
  const auto& modelVertexBytecode = shaderJobs[6].blob;
  const auto& modelPixelBytecode = shaderJobs[7].blob;
  const auto& entityModelVertexBytecode = shaderJobs[8].blob;
  const auto& overlayVertexBytecode = shaderJobs[9].blob;
  const auto& overlayPixelBytecode = shaderJobs[10].blob;
  const auto& overlayLineVertexBytecode = shaderJobs[11].blob;
  const auto& fxVertexBytecode = shaderJobs[12].blob;
  const auto& fxPixelBytecode = shaderJobs[13].blob;
  const auto& viewModelVertexBytecode = shaderJobs[14].blob;
  const auto& viewModelPixelBytecode = shaderJobs[15].blob;
  const auto& hudVertexBytecode = shaderJobs[16].blob;
  const auto& hudPixelBytecode = shaderJobs[17].blob;
  if (!shaderJobs[0].ok || !shaderJobs[1].ok) {
    lastError_ = !shaderJobs[0].ok ? shaderJobs[0].hr : shaderJobs[1].hr;
    return false;
  }
  initStage_ = "compileShaders.world";
  if (!shaderJobs[2].ok || !shaderJobs[3].ok || !shaderJobs[4].ok) {
    lastError_ = !shaderJobs[2].ok ? shaderJobs[2].hr
      : !shaderJobs[3].ok ? shaderJobs[3].hr : shaderJobs[4].hr;
    return false;
  }
  initStage_ = "compileShaders.worldClipCapture";
  if (!shaderJobs[5].ok) { lastError_ = shaderJobs[5].hr; return false; }
  if (!shaderJobs[6].ok) { lastError_ = shaderJobs[6].hr; return false; }
  if (!shaderJobs[7].ok) { lastError_ = shaderJobs[7].hr; return false; }
  if (!shaderJobs[8].ok) { lastError_ = shaderJobs[8].hr; return false; }
  initStage_ = "compileShaders.overlay";
  {
    if (!shaderJobs[9].ok || !shaderJobs[10].ok) {
      lastError_ = !shaderJobs[9].ok ? shaderJobs[9].hr : shaderJobs[10].hr;
      return false;
    }
    if (FAILED(device_->CreateVertexShader(overlayVertexBytecode->GetBufferPointer(),
          overlayVertexBytecode->GetBufferSize(), nullptr, overlayVertexShader_.GetAddressOf()))
        || FAILED(device_->CreatePixelShader(overlayPixelBytecode->GetBufferPointer(),
          overlayPixelBytecode->GetBufferSize(), nullptr, overlayPixelShader_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }

  initStage_ = "compileShaders.overlayLine";
  {
    if (!shaderJobs[11].ok) {
      lastError_ = shaderJobs[11].hr;
      return false;
    }
    if (FAILED(device_->CreateVertexShader(overlayLineVertexBytecode->GetBufferPointer(),
          overlayLineVertexBytecode->GetBufferSize(), nullptr, overlayLineVertexShader_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    // The line program's input layout: position plus a colour, nothing else.
    const D3D11_INPUT_ELEMENT_DESC overlayLineElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateInputLayout(overlayLineElements, 2,
          overlayLineVertexBytecode->GetBufferPointer(), overlayLineVertexBytecode->GetBufferSize(),
          overlayLineInputLayout_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }

  // P4 (2026-11-22): the gameplay-effects program. Compiled at startup with the
  // others so a bad edit names its stage here instead of failing mid-frame.
  initStage_ = "compileShaders.gameplayFx";
  {
    if (!shaderJobs[12].ok || !shaderJobs[13].ok) {
      lastError_ = !shaderJobs[12].ok ? shaderJobs[12].hr : shaderJobs[13].hr;
      return false;
    }
    if (FAILED(device_->CreateVertexShader(fxVertexBytecode->GetBufferPointer(),
          fxVertexBytecode->GetBufferSize(), nullptr, gameplayFxVertexShader_.GetAddressOf()))
        || FAILED(device_->CreatePixelShader(fxPixelBytecode->GetBufferPointer(),
          fxPixelBytecode->GetBufferSize(), nullptr, gameplayFxPixelShader_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    // WorldVertex: position at 0, colour at 12, uv at 28 (renderer_internal.h).
    const D3D11_INPUT_ELEMENT_DESC fxElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateInputLayout(fxElements, 4,
          fxVertexBytecode->GetBufferPointer(), fxVertexBytecode->GetBufferSize(),
          gameplayFxInputLayout_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }

  initStage_ = "compileShaders.t8Effects";
  {
    const auto& hvVertexBytecode = shaderJobs[19].blob;
    const auto& hvPixelBytecode = shaderJobs[20].blob;
    const auto& trVertexBytecode = shaderJobs[21].blob;
    if (!shaderJobs[19].ok || !shaderJobs[20].ok || !shaderJobs[21].ok) {
      lastError_ = !shaderJobs[19].ok ? shaderJobs[19].hr
        : (!shaderJobs[20].ok ? shaderJobs[20].hr : shaderJobs[21].hr);
      return false;
    }
    if (FAILED(device_->CreateVertexShader(hvVertexBytecode->GetBufferPointer(),
          hvVertexBytecode->GetBufferSize(), nullptr, heatVignetteVertexShader_.GetAddressOf()))
        || FAILED(device_->CreatePixelShader(hvPixelBytecode->GetBufferPointer(),
          hvPixelBytecode->GetBufferSize(), nullptr, heatVignettePixelShader_.GetAddressOf()))
        || FAILED(device_->CreateVertexShader(trVertexBytecode->GetBufferPointer(),
          trVertexBytecode->GetBufferSize(), nullptr, trajectoryRibbonVertexShader_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    const D3D11_INPUT_ELEMENT_DESC trElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateInputLayout(trElements, 4,
          trVertexBytecode->GetBufferPointer(), trVertexBytecode->GetBufferSize(),
          trajectoryRibbonInputLayout_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    const auto& trPixelBytecode = shaderJobs[22].blob;
    if (!shaderJobs[22].ok) {
      lastError_ = shaderJobs[22].hr;
      return false;
    }
    if (FAILED(device_->CreatePixelShader(trPixelBytecode->GetBufferPointer(),
          trPixelBytecode->GetBufferSize(), nullptr, trajectoryRibbonPixelShader_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }

  initStage_ = "compileShaders.viewModel";
  if (!shaderJobs[14].ok || !shaderJobs[15].ok) {
    lastError_ = !shaderJobs[14].ok ? shaderJobs[14].hr : shaderJobs[15].hr;
    return false;
  }
  initStage_ = "compileShaders.hud";
  {
    if (!shaderJobs[16].ok || !shaderJobs[17].ok) {
      lastError_ = !shaderJobs[16].ok ? shaderJobs[16].hr : shaderJobs[17].hr;
      return false;
    }
    const D3D11_INPUT_ELEMENT_DESC hudElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateVertexShader(hudVertexBytecode->GetBufferPointer(),
          hudVertexBytecode->GetBufferSize(), nullptr, hudVertexShader_.GetAddressOf()))
        || FAILED(device_->CreatePixelShader(hudPixelBytecode->GetBufferPointer(),
          hudPixelBytecode->GetBufferSize(), nullptr, hudPixelShader_.GetAddressOf()))
        || FAILED(device_->CreateInputLayout(hudElements, 5,
          hudVertexBytecode->GetBufferPointer(), hudVertexBytecode->GetBufferSize(),
          hudInputLayout_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }
  initStage_ = "createShaders.singleModel";
  if (FAILED(device_->CreateVertexShader(vertexBytecode->GetBufferPointer(), vertexBytecode->GetBufferSize(),
      nullptr, vertexShader_.GetAddressOf()))
      || FAILED(device_->CreatePixelShader(pixelBytecode->GetBufferPointer(), pixelBytecode->GetBufferSize(),
      nullptr, pixelShader_.GetAddressOf()))) return false;
  {
    const bool shadersCreated = SUCCEEDED(device_->CreateVertexShader(worldVertexBytecode->GetBufferPointer(), worldVertexBytecode->GetBufferSize(), nullptr, worldVertexShader_.GetAddressOf()))
      && SUCCEEDED(device_->CreatePixelShader(worldPixelBytecode->GetBufferPointer(), worldPixelBytecode->GetBufferSize(), nullptr, worldPixelShader_.GetAddressOf()))
      && SUCCEEDED(device_->CreatePixelShader(skyPixelBytecode->GetBufferPointer(), skyPixelBytecode->GetBufferSize(), nullptr, skyPixelShader_.GetAddressOf()))
      && shaderJobs[18].ok
      && SUCCEEDED(device_->CreateVertexShader(shaderJobs[18].blob->GetBufferPointer(), shaderJobs[18].blob->GetBufferSize(), nullptr, worldDynamicBrushVertexShader_.GetAddressOf()));
    if (!shadersCreated) { lastError_ = E_FAIL; return false; }
    // N05 step 3: the stream output object. pSignature is NULL because the GS's
    // input signature is already in its own bytecode; the stream output
    // declaration narrows what is written to position (clip xyzw) alone, and
    // RasterizedStream=0 keeps the same triangle going on to the rasteriser --
    // a declaration with D3D11_SO_NO_RASTERIZED_STREAM would capture the vertices
    // and draw nothing, which is a frame that cannot be compared to the CPU.
    initStage_ = "createShaders.worldClipCapture";
    {
      const D3D11_SO_DECLARATION_ENTRY clipEntry = {
        0, "SV_POSITION", 0, 0, 4, 0
      };
      const UINT clipStride = sizeof(float) * 4u;
      const bool clipCreated = SUCCEEDED(device_->CreateGeometryShaderWithStreamOutput(
        worldClipCaptureBytecode->GetBufferPointer(), worldClipCaptureBytecode->GetBufferSize(),
        &clipEntry, 1, &clipStride, 1, 0, nullptr,
        worldClipCaptureGeometryShader_.GetAddressOf()));
      if (!clipCreated) {
        worldVertexShader_.Reset(); worldPixelShader_.Reset(); skyPixelShader_.Reset();
        lastError_ = E_FAIL;
        return false;
      }
      // The capture target and its read-back twin. Both are sized for one
      // triangle because the draw they hook is --world-triangle, whose index
      // buffer holds exactly three indices (native_renderer_world.cpp:1000).
      D3D11_BUFFER_DESC clipTarget{};
      clipTarget.ByteWidth = static_cast<UINT>(clipStride * 3u);
      clipTarget.Usage = D3D11_USAGE_DEFAULT;
      clipTarget.BindFlags = D3D11_BIND_STREAM_OUTPUT;
      if (FAILED(device_->CreateBuffer(&clipTarget, nullptr, worldClipCaptureBuffer_.GetAddressOf()))) {
        worldClipCaptureGeometryShader_.Reset();
        lastError_ = E_FAIL;
        return false;
      }
      D3D11_BUFFER_DESC clipReadback{};
      clipReadback.ByteWidth = clipTarget.ByteWidth;
      clipReadback.Usage = D3D11_USAGE_STAGING;
      clipReadback.BindFlags = 0;
      clipReadback.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(device_->CreateBuffer(&clipReadback, nullptr, worldClipCaptureReadback_.GetAddressOf()))) {
        worldClipCaptureGeometryShader_.Reset();
        worldClipCaptureBuffer_.Reset();
        lastError_ = E_FAIL;
        return false;
      }
    }
    const D3D11_INPUT_ELEMENT_DESC worldElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
      // T12: the terrain blend weight and the "this material has a modulate
      // mask" flag. Both are per-vertex rather than per-draw because the whole
      // world is one draw call over an atlas, so there is no per-material
      // constant to put them in.
      {"TEXCOORD", 4, DXGI_FORMAT_R32_FLOAT, 0, 56, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 5, DXGI_FORMAT_R32_FLOAT, 0, 60, D3D11_INPUT_PER_VERTEX_DATA, 0},
      // T27: the per-material feature mask/params and the face's tangent frame.
      // Same reason as the blend fields above -- the world is a handful of
      // atlas draws, so the material's own feature inputs travel on the vertex.
      {"TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 7, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 80, D3D11_INPUT_PER_VERTEX_DATA, 0},
      // G7: the tile rectangle, so the pixel shader can do the wrap itself.
      {"TEXCOORD", 8, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 96, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    initStage_ = "layout.world";
    const bool layoutCreated = SUCCEEDED(device_->CreateInputLayout(worldElements, static_cast<UINT>(std::size(worldElements)), worldVertexBytecode->GetBufferPointer(), worldVertexBytecode->GetBufferSize(), worldInputLayout_.GetAddressOf()));
    if (!layoutCreated) {
      worldVertexShader_.Reset(); worldPixelShader_.Reset(); skyPixelShader_.Reset(); worldInputLayout_.Reset();
      worldClipCaptureGeometryShader_.Reset();
      worldClipCaptureBuffer_.Reset();
      worldClipCaptureReadback_.Reset();
      lastError_ = E_FAIL;
      return false;
    }
    const D3D11_INPUT_ELEMENT_DESC modelElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, 60, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    const bool modelShaderCreated = SUCCEEDED(device_->CreateVertexShader(modelVertexBytecode->GetBufferPointer(), modelVertexBytecode->GetBufferSize(), nullptr, modelVertexShader_.GetAddressOf()))
      && SUCCEEDED(device_->CreatePixelShader(modelPixelBytecode->GetBufferPointer(), modelPixelBytecode->GetBufferSize(), nullptr, modelPixelShader_.GetAddressOf()));
    initStage_ = "layout.model";
    const bool modelLayoutCreated = modelShaderCreated && SUCCEEDED(device_->CreateInputLayout(modelElements, 6,
      modelVertexBytecode->GetBufferPointer(), modelVertexBytecode->GetBufferSize(), modelInputLayout_.GetAddressOf()));
    if (!modelLayoutCreated) {
      worldVertexShader_.Reset(); worldPixelShader_.Reset(); skyPixelShader_.Reset(); worldInputLayout_.Reset(); modelVertexShader_.Reset(); modelPixelShader_.Reset(); modelInputLayout_.Reset();
      lastError_ = E_FAIL;
      return false;
    }
    const D3D11_INPUT_ELEMENT_DESC entityElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 64, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 80, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 96, D3D11_INPUT_PER_INSTANCE_DATA, 1},
      // boneOffset / skinEnabled / padding, read as one uint4 so the layout has
      // no gap the runtime has to guess about.
      {"TEXCOORD", 7, DXGI_FORMAT_R32G32B32A32_UINT, 1, 112, D3D11_INPUT_PER_INSTANCE_DATA, 1},
    };
    initStage_ = "createShaders.entity";
    const bool entityShaderCreated = SUCCEEDED(device_->CreateVertexShader(
      entityModelVertexBytecode->GetBufferPointer(), entityModelVertexBytecode->GetBufferSize(),
      nullptr, entityModelVertexShader_.GetAddressOf()));
    // The element count is derived, not written a second time. It was a literal
    // 11 while this array already had 13 entries, so the layout stopped at
    // TEXCOORD5; CreateInputLayout then refused because the shader also reads
    // TEXCOORD6, COLOR0 and TEXCOORD7, and the only symptom was initialize()
    // returning E_FAIL with the entity path never running at all.
    static_assert(sizeof(entityElements) / sizeof(entityElements[0]) == 13,
      "entity input layout element count");
    constexpr UINT entityElementCount =
      static_cast<UINT>(sizeof(entityElements) / sizeof(entityElements[0]));
    initStage_ = "layout.entity";
    const bool entityLayoutCreated = entityShaderCreated && SUCCEEDED(device_->CreateInputLayout(
      entityElements, entityElementCount, entityModelVertexBytecode->GetBufferPointer(),
      entityModelVertexBytecode->GetBufferSize(), entityModelInputLayout_.GetAddressOf()));
    if (!entityLayoutCreated) {
      worldVertexShader_.Reset(); worldPixelShader_.Reset(); skyPixelShader_.Reset(); worldInputLayout_.Reset();
      modelVertexShader_.Reset(); modelPixelShader_.Reset(); modelInputLayout_.Reset();
      entityModelVertexShader_.Reset(); entityModelInputLayout_.Reset();
      lastError_ = E_FAIL;
      return false;
    }
    // First-person pass objects. Its input layout is per-vertex only: the
    // ViewModel has one instance, so the instance rows the entity layout carries
    // (TEXCOORD1..7) would be a stream nothing ever binds.
    const D3D11_INPUT_ELEMENT_DESC viewModelElements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    constexpr UINT viewModelElementCount =
      static_cast<UINT>(sizeof(viewModelElements) / sizeof(viewModelElements[0]));
    initStage_ = "createShaders.viewModelObjects";
    const bool viewModelShaderCreated = SUCCEEDED(device_->CreateVertexShader(
      viewModelVertexBytecode->GetBufferPointer(), viewModelVertexBytecode->GetBufferSize(),
      nullptr, viewModelVertexShader_.GetAddressOf()))
      && SUCCEEDED(device_->CreatePixelShader(
      viewModelPixelBytecode->GetBufferPointer(), viewModelPixelBytecode->GetBufferSize(),
      nullptr, viewModelPixelShader_.GetAddressOf()));
    initStage_ = "layout.viewModel";
    const bool viewModelLayoutCreated = viewModelShaderCreated && SUCCEEDED(device_->CreateInputLayout(
      viewModelElements, viewModelElementCount, viewModelVertexBytecode->GetBufferPointer(),
      viewModelVertexBytecode->GetBufferSize(), viewModelInputLayout_.GetAddressOf()));
    if (!viewModelLayoutCreated) {
      viewModelVertexShader_.Reset(); viewModelPixelShader_.Reset(); viewModelInputLayout_.Reset();
      lastError_ = E_FAIL;
      return false;
    }
    // The pass's own constant buffer and depth state. The depth state writes and
    // tests less-equal, and the pass clears depth before drawing, so the weapon
    // is never clipped by the map around it.
    D3D11_BUFFER_DESC viewModelConstantsDescription{};
    viewModelConstantsDescription.ByteWidth = sizeof(ViewModelConstantsData);
    viewModelConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
    viewModelConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    initStage_ = "createBuffers.viewModelConstants";
    if (FAILED(device_->CreateBuffer(&viewModelConstantsDescription, nullptr,
        viewModelConstants_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    D3D11_DEPTH_STENCIL_DESC viewModelDepthDescription{};
    viewModelDepthDescription.DepthEnable = TRUE;
    viewModelDepthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    viewModelDepthDescription.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    viewModelDepthDescription.StencilEnable = FALSE;
    initStage_ = "createDepthState.viewModel";
    if (FAILED(device_->CreateDepthStencilState(&viewModelDepthDescription,
        viewModelDepthStencilState_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    viewModelDepthWrite_ = viewModelDepthDescription.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
    viewModelDepthFunc_ = viewModelDepthDescription.DepthFunc == D3D11_COMPARISON_LESS_EQUAL
      ? "less_equal" : "other";
    D3D11_RASTERIZER_DESC viewModelRasterDescription{};
    viewModelRasterDescription.FillMode = D3D11_FILL_SOLID;
    viewModelRasterDescription.CullMode = D3D11_CULL_NONE;
    viewModelRasterDescription.FrontCounterClockwise =
      horizontalFlipCorrectionEnabled() ? TRUE : FALSE;
    viewModelRasterDescription.DepthClipEnable = TRUE;
    initStage_ = "createRasterState.viewModel";
    if (FAILED(device_->CreateRasterizerState(&viewModelRasterDescription,
        viewModelRasterizerState_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    // The alpha state a `$translucent` material switches to. Created here rather
    // than lazily at the first translucent range: a state object created inside
    // the draw path would be a per-frame creation of exactly the kind this pass
    // is now monitored for.
    D3D11_BLEND_DESC viewModelBlendDescription{};
    viewModelBlendDescription.RenderTarget[0].BlendEnable = TRUE;
    viewModelBlendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    viewModelBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    viewModelBlendDescription.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    viewModelBlendDescription.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    viewModelBlendDescription.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    viewModelBlendDescription.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    viewModelBlendDescription.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    initStage_ = "createBlendState.viewModel";
    if (FAILED(device_->CreateBlendState(&viewModelBlendDescription,
        viewModelAlphaBlendState_.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
  }
  initStage_ = "samplerStates";
  D3D11_SAMPLER_DESC samplerDescription{};
  samplerDescription.Filter = settings_.anisotropicLevel > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.MaxAnisotropy = static_cast<UINT>(settings_.anisotropicLevel);
  samplerDescription.MipLODBias = static_cast<FLOAT>(settings_.textureMipBias);
  samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
  if (FAILED(device_->CreateSamplerState(&samplerDescription, sampler_.GetAddressOf()))) return false;
  // LT-3: the 1D lightwarp LUT needs CLAMP, not the shared WRAP sampler. The LUT
  // is sampled at u in [0,1]; under WRAP the u=1 edge blends texel 0 back in.
  // This is a separate object rather than a refresh of sampler_ so the world
  // path keeps its exact sampling, and it is never read unless
  // lightingParams.z arms the warp.
  D3D11_SAMPLER_DESC warpSamplerDescription{};
  warpSamplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  warpSamplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  warpSamplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  warpSamplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  warpSamplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
  warpSamplerDescription.MinLOD = 0.0f;
  warpSamplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
  if (FAILED(device_->CreateSamplerState(&warpSamplerDescription,
      lightwarpClampSampler_.GetAddressOf()))) return false;
  // ---- T52: the overlay pass's own state ----------------------------------
  // Stated here rather than borrowed from the world pass: the overlay must be
  // unable to change the world's depth, and a borrowed state is a state whose
  // writes somebody else chose.
  {
    D3D11_BUFFER_DESC overlayConstantsDescription{};
    overlayConstantsDescription.ByteWidth = 96;  // mvp + cameraPositionAndExpand + mode
    overlayConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
    overlayConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&overlayConstantsDescription, nullptr,
        overlayConstants_.GetAddressOf()))) return false;
  }
  {
    D3D11_DEPTH_STENCIL_DESC overlayDescription{};
    overlayDescription.DepthEnable = FALSE;
    overlayDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    overlayDescription.DepthFunc = D3D11_COMPARISON_ALWAYS;
    overlayDescription.StencilEnable = FALSE;
    // What we ASK for, kept beside what we GET: the pair is the only way to tell a
    // state that drifted from a reading that was never wired to it.
    overlayXRayStateCreatedDepthEnable_ = overlayDescription.DepthEnable ? 1u : 0u;
    overlayXRayStateCreatedWriteMask_ = static_cast<std::uint32_t>(overlayDescription.DepthWriteMask);
    if (FAILED(device_->CreateDepthStencilState(&overlayDescription,
        overlayXRayDepthState_.GetAddressOf()))) return false;
    if (overlayXRayDepthState_) {
      D3D11_DEPTH_STENCIL_DESC created{};
      overlayXRayDepthState_->GetDesc(&created);
      overlayXRayStateReadDepthEnable_ = created.DepthEnable ? 1u : 0u;
      overlayXRayStateReadWriteMask_ = static_cast<std::uint32_t>(created.DepthWriteMask);
    }
    // The control the depth-awareness mutation needs: ordinary depth test, still
    // no depth write, so a silhouette behind a wall disappears exactly as the
    // wall says it should.
    overlayDescription.DepthEnable = TRUE;
    overlayDescription.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    overlayDepthTestedStateCreatedDepthEnable_ = overlayDescription.DepthEnable ? 1u : 0u;
    overlayDepthTestedStateCreatedWriteMask_ = static_cast<std::uint32_t>(overlayDescription.DepthWriteMask);
    if (FAILED(device_->CreateDepthStencilState(&overlayDescription,
        overlayDepthTestedState_.GetAddressOf()))) return false;
    for (std::size_t index = 0; index < overlayOutlineMaskState_.size(); ++index) {
      auto outline = overlayDescription;
      outline.DepthEnable = index != 0;
      outline.StencilEnable = TRUE;
      outline.StencilReadMask = kOutlineStencilBit;
      outline.StencilWriteMask = kOutlineStencilBit;
      outline.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
        D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
      outline.BackFace = outline.FrontFace;
      if (FAILED(device_->CreateDepthStencilState(&outline,
          overlayOutlineMaskState_[index].GetAddressOf()))) return false;
      outline.StencilWriteMask = 0;
      outline.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
      outline.FrontFace.StencilFunc = D3D11_COMPARISON_EQUAL;
      outline.BackFace = outline.FrontFace;
      if (FAILED(device_->CreateDepthStencilState(&outline,
          overlayOutlineEdgeState_[index].GetAddressOf()))) return false;
    }
    if (overlayDepthTestedState_) {
      D3D11_DEPTH_STENCIL_DESC created{};
      overlayDepthTestedState_->GetDesc(&created);
      overlayDepthTestedStateReadDepthEnable_ = created.DepthEnable ? 1u : 0u;
      overlayDepthTestedStateReadWriteMask_ = static_cast<std::uint32_t>(created.DepthWriteMask);
    }
    // Read both states BACK. The contract says x-ray is "depth test OFF and
    // depth write OFF"; with this readback that sentence is a number in the
    // trace instead of a comment beside the lines that set it, and a state whose
    // description drifted cannot stay silent while the picture stays plausible.
    // ID3D11DepthStencilState::GetDesc returns void, not HRESULT (D3D11 differs
    // from the D3D12-style getters here): the state object is immutable once
    // created, so the readback cannot fail and needs no SUCCEEDED wrapper. The
    // first attempt wrapped it anyway and did not compile.
    D3D11_DEPTH_STENCIL_DESC overlayReadback{};
    if (overlayXRayDepthState_) {
      overlayXRayDepthState_->GetDesc(&overlayReadback);
      overlayXRayStateReadDepthEnable_ = overlayReadback.DepthEnable ? 1u : 0u;
      overlayXRayStateReadWriteMask_ = static_cast<std::uint32_t>(overlayReadback.DepthWriteMask);
      overlayXRayDepthTestEnabled_ = overlayReadback.DepthEnable != FALSE;
      // The EFFECT, not the mask: a state whose DepthEnable is FALSE writes nothing
      // whatever its mask says -- and the runtime reports that mask as ALL, which is
      // what made this reading say "writes depth" for a pass that cannot write depth.
      overlayXRayDepthWriteEnabled_ = overlayReadback.DepthEnable != FALSE
        && overlayReadback.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
    }
    if (overlayDepthTestedState_) {
      overlayDepthTestedState_->GetDesc(&overlayReadback);
      overlayDepthTestedStateReadDepthEnable_ = overlayReadback.DepthEnable ? 1u : 0u;
      overlayDepthTestedStateReadWriteMask_ = static_cast<std::uint32_t>(overlayReadback.DepthWriteMask);
      overlayDepthTestedDepthTestEnabled_ = overlayReadback.DepthEnable != FALSE;
      overlayDepthTestedDepthWriteEnabled_ = overlayReadback.DepthEnable != FALSE
        && overlayReadback.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
    }
    // What this block exists for: the device must report what we asked for. Measured
    // 2026-10-23 on this machine, a state created with DepthEnable=FALSE and
    // WRITE_MASK_ZERO reads back with WRITE_MASK_ALL -- the runtime treats the mask as
    // "no opinion" when depth is off. So agreement is checked where it means something:
    // the enable flag always, the mask only when depth is enabled.
    overlayStateReadbackAgrees_ =
      overlayXRayStateCreatedDepthEnable_ == overlayXRayStateReadDepthEnable_
      && overlayDepthTestedStateCreatedDepthEnable_ == overlayDepthTestedStateReadDepthEnable_
      && (overlayXRayStateReadDepthEnable_ == 0
          || overlayXRayStateCreatedWriteMask_ == overlayXRayStateReadWriteMask_)
      && (overlayDepthTestedStateReadDepthEnable_ == 0
          || overlayDepthTestedStateCreatedWriteMask_ == overlayDepthTestedStateReadWriteMask_);
  }
  {
    D3D11_RASTERIZER_DESC overlayRasterizer{};
    overlayRasterizer.FillMode = D3D11_FILL_SOLID;
    overlayRasterizer.CullMode = D3D11_CULL_NONE;
    overlayRasterizer.FrontCounterClockwise = FALSE;
    overlayRasterizer.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&overlayRasterizer,
        overlayRasterizerState_.GetAddressOf()))) return false;
  }

  D3D11_DEPTH_STENCIL_DESC depthDescription{};
  depthDescription.DepthEnable = TRUE;
  depthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  depthDescription.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
  if (FAILED(device_->CreateDepthStencilState(&depthDescription, depthStencilState_.GetAddressOf()))) return false;
  D3D11_DEPTH_STENCIL_DESC skyDepthDescription = depthDescription;
  skyDepthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  if (FAILED(device_->CreateDepthStencilState(&skyDepthDescription,
      worldSkyDepthStencilState_.GetAddressOf()))) return false;
  // T96: the world alpha pass's two device objects. The depth state is the
  // world's own test with writes cleared -- a translucent surface must still be
  // hidden by an opaque one in front of it, but must not hide a second
  // translucent surface behind it. The blend state is the same SrcAlpha /
  // InvSrcAlpha recipe the viewmodel pass uses for its `$translucent` ranges;
  // created once here rather than lazily in the draw path, for the same reason
  // that block states.
  D3D11_DEPTH_STENCIL_DESC worldBlendedDepthDescription = depthDescription;
  worldBlendedDepthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  initStage_ = "createDepthState.worldBlended";
  if (FAILED(device_->CreateDepthStencilState(&worldBlendedDepthDescription,
      worldBlendedDepthStencilState_.GetAddressOf()))) return false;
  D3D11_DEPTH_STENCIL_DESC decalDepthDescription = depthDescription;
  decalDepthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  decalDepthDescription.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
  if (FAILED(device_->CreateDepthStencilState(&decalDepthDescription,
      worldDecalDepthStencilState_.GetAddressOf()))) return false;
  D3D11_BLEND_DESC worldAlphaBlendDescription{};
  worldAlphaBlendDescription.RenderTarget[0].BlendEnable = TRUE;
  worldAlphaBlendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
  worldAlphaBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  worldAlphaBlendDescription.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  worldAlphaBlendDescription.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  worldAlphaBlendDescription.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  worldAlphaBlendDescription.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  worldAlphaBlendDescription.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  initStage_ = "createBlendState.world";
  if (FAILED(device_->CreateBlendState(&worldAlphaBlendDescription,
      worldAlphaBlendState_.GetAddressOf()))) return false;
  // Map holograms are material models, not particle effects. These states
  // follow UnlitTwoTexture's SRC_ALPHA/ONE and Modulate's DST_COLOR/{ZERO,SRC_COLOR}.
  auto mapBlendDescription = worldAlphaBlendDescription;
  mapBlendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
  mapBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
  if (FAILED(device_->CreateBlendState(&mapBlendDescription,
      mapAdditiveBlendState_.GetAddressOf()))) return false;
  mapBlendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_DEST_COLOR;
  mapBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
  if (FAILED(device_->CreateBlendState(&mapBlendDescription,
      mapModulateBlendState_.GetAddressOf()))) return false;
  mapBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
  if (FAILED(device_->CreateBlendState(&mapBlendDescription,
      mapModulate2xBlendState_.GetAddressOf()))) return false;
  if (!createRasterizerStates()) return false;
  D3D11_BUFFER_DESC constantsDescription{};
  // ByteWidth must equal sizeof(WorldConstantsData) in drawFrame(): mvp (64
  // bytes) plus eight float4 blocks (128) is 192. It was 160 -- "rounded up so
  // the next block added does not quietly fall off the end" -- and that padding
  // was never harmless: UpdateSubresource copies ByteWidth bytes out of a
  // 144-byte struct, so every frame read 16 bytes past the end of it. The same
  // comment was here when the buffer was 128 and the struct 144, and it did not
  // stop *that* over-read either, which is why the invariant is now a
  // static_assert beside the struct (native_renderer_frame.cpp) and this number
  // is exactly the sizeof rather than a round number above it.
  //
  // T101 added the three fog blocks (fogParams, fogColor, fogScale) to the
  // struct and this number together, in one commit, for the same reason: a
  // field added without the ByteWidth is a field the constant buffer never
  // carries, and a ByteWidth raised without a field is an over-read.
  // N21 raised this from 192 to 1280 with the struct: four float4 light
  // headers (64 bytes) plus four 16-float4 arrays (1024). task-37/LT-2 appended
  // the BSP Top-4 block (one float4 header plus five 4-float4 arrays, 336), so
  // 1616 = 1280 + 336. The static_assert beside the struct is what holds the
  // two numbers together -- this is the only ByteWidth every world-layout buffer
  // (world, sky, 3D skybox) is created from.
  constantsDescription.ByteWidth = 1616;
  constantsDescription.Usage = D3D11_USAGE_DEFAULT;
  constantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&constantsDescription, nullptr, worldConstants_.GetAddressOf()))) return false;
  D3D11_BUFFER_DESC proxyConstantsDescription{};
  proxyConstantsDescription.ByteWidth = 48;
  proxyConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
  proxyConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&proxyConstantsDescription, nullptr,
      worldMaterialProxyConstants_.GetAddressOf()))) return false;
  D3D11_BUFFER_DESC dynBrushConstantsDescription{};
  dynBrushConstantsDescription.ByteWidth = 80;
  dynBrushConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
  dynBrushConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&dynBrushConstantsDescription, nullptr,
      worldDynamicBrushConstants_.GetAddressOf()))) return false;
  // The sky's own copy of the same layout, because the sky draw needs a
  // different mvp (translation removed) from the one the world draw is using in
  // the same frame, and two UpdateSubresource calls into one buffer would make
  // whichever ran second the truth for both passes.
  if (FAILED(device_->CreateBuffer(&constantsDescription, nullptr, worldSkyConstants_.GetAddressOf()))) return false;
  // T105: the 3D skybox draws through the world's own shaders, so it needs a
  // block in the world's own layout -- only the numbers differ (a camera moved
  // into the skybox, no sun, no fog). Same reason as the line above for it being
  // a third copy: the world, the box and the skybox are all in one frame.
  if (FAILED(device_->CreateBuffer(&constantsDescription, nullptr, worldSky3dConstants_.GetAddressOf()))) return false;
  // T105: the model lighting block, 128 bytes -- six ambient-cube faces, the
  // sun and the switch (see ModelLightingConstantsData). It has its own
  // description for the same reason the proxy above does: it is NOT the world
  // layout, and reusing that desc would silently give it a 1616-byte buffer
  // that the 128-byte struct never fills.
  D3D11_BUFFER_DESC lightingConstantsDescription{};
  lightingConstantsDescription.ByteWidth = 128;
  lightingConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
  lightingConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&lightingConstantsDescription, nullptr,
      modelLightingConstants_.GetAddressOf()))) return false;
  // ---- T51: the HUD pass's constants, states and vertex buffer -----------
  //
  // Depth test and depth write are both OFF, and the rasteriser culls nothing:
  // a HUD panel is screen-space geometry whose winding is an implementation
  // detail of the quad builder, and letting it be culled would silently drop
  // panels. Blending is standard src-alpha so a panel colour can be translucent
  // without inventing a second rule.
  D3D11_BUFFER_DESC hudConstantsDescription{};
  hudConstantsDescription.ByteWidth = 16;   // one float4: screenSize
  hudConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
  hudConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&hudConstantsDescription, nullptr, hudConstants_.GetAddressOf()))) return false;
  D3D11_DEPTH_STENCIL_DESC hudDepthDescription{};
  hudDepthDescription.DepthEnable = FALSE;
  hudDepthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  hudDepthDescription.DepthFunc = D3D11_COMPARISON_ALWAYS;
  hudDepthDescription.StencilEnable = FALSE;
  if (FAILED(device_->CreateDepthStencilState(&hudDepthDescription, hudDepthStencilState_.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC hudRasterDescription{};
  hudRasterDescription.FillMode = D3D11_FILL_SOLID;
  hudRasterDescription.CullMode = D3D11_CULL_NONE;
  hudRasterDescription.FrontCounterClockwise = FALSE;
  // DepthClipEnable FALSE keeps a rect whose coordinates are exactly on the
  // edge from being clipped by rounding: the layout already clipped it to the
  // client, and a second clip here would make the drawn region differ from the
  // region the gate excludes.
  hudRasterDescription.DepthClipEnable = FALSE;
  hudRasterDescription.ScissorEnable = TRUE;
  if (FAILED(device_->CreateRasterizerState(&hudRasterDescription, hudRasterizerState_.GetAddressOf()))) return false;
  D3D11_BLEND_DESC hudBlendDescription{};
  hudBlendDescription.AlphaToCoverageEnable = FALSE;
  hudBlendDescription.IndependentBlendEnable = FALSE;
  hudBlendDescription.RenderTarget[0].BlendEnable = TRUE;
  hudBlendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
  hudBlendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  hudBlendDescription.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  hudBlendDescription.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  hudBlendDescription.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  hudBlendDescription.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  hudBlendDescription.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  if (FAILED(device_->CreateBlendState(&hudBlendDescription, hudBlendState_.GetAddressOf()))) return false;
  // T67: the embedded font atlas, uploaded once. R8_UNORM and immutable: the
  // table is compiled into the binary, so nothing can fail at draw time and
  // nothing needs updating. Point sampling with clamp addressing makes a texel
  // fetch exact -- a filter that blended neighbouring cells would make the
  // frame-versus-table comparison meaningless.
  {
    const unsigned char* atlas = hudFontAtlas();
    const UINT atlasWidth = static_cast<UINT>(hudFontAtlasWidth());
    const UINT atlasHeight = static_cast<UINT>(hudFontAtlasHeight());
    if (!atlas || atlasWidth == 0 || atlasHeight == 0) { lastError_ = E_FAIL; return false; }
    D3D11_TEXTURE2D_DESC atlasDescription{};
    atlasDescription.Width = atlasWidth;
    atlasDescription.Height = atlasHeight;
    atlasDescription.MipLevels = 1;
    atlasDescription.ArraySize = 1;
    atlasDescription.Format = DXGI_FORMAT_R8_UNORM;
    atlasDescription.SampleDesc.Count = 1;
    atlasDescription.Usage = D3D11_USAGE_IMMUTABLE;
    atlasDescription.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA atlasData{atlas, atlasWidth, 0};
    if (FAILED(device_->CreateTexture2D(&atlasDescription, &atlasData, hudFontTexture_.GetAddressOf()))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
    viewDescription.Format = atlasDescription.Format;
    viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    viewDescription.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(hudFontTexture_.Get(), &viewDescription, hudFontView_.GetAddressOf()))) return false;
    D3D11_SAMPLER_DESC hudSamplerDescription{};
    hudSamplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    hudSamplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    hudSamplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    hudSamplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    hudSamplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
    hudSamplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&hudSamplerDescription, hudSampler_.GetAddressOf()))) return false;
  }
  D3D11_BUFFER_DESC modelConstantsDescription{};
  modelConstantsDescription.ByteWidth = 8208;
  modelConstantsDescription.Usage = D3D11_USAGE_DEFAULT;
  modelConstantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  if (FAILED(device_->CreateBuffer(&modelConstantsDescription, nullptr, modelSkinningConstants_.GetAddressOf()))) return false;
  initStage_ = "testTexture";
  const std::vector<std::uint8_t> testPixels = {
    180, 40, 35, 255, 35, 45, 60, 255,
    35, 45, 60, 255, 180, 40, 35, 255,
  };
  if (!texture_.create(device_.Get(), testPixels, 2, 2)) {
    lastError_ = E_FAIL;
    return false;
  }
  return true;
}

// T101: what the world pass was uploaded with. The two scales are derived from
// the same members the vertex convert uses (native_renderer_world.cpp:93-101,
// :188), which is the point: a caller that recomputed them could disagree with
// the buffer, and then the fog would sit at a different depth than the geometry
// it is fogging.
WorldFogUploadState Renderer::worldFogState() const {
  WorldFogUploadState state;
  state.fog = worldFog_;
  if (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f) {
    state.boxToMapXZ = 1.0f / worldHorizontalScale_;
  }
  if (std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f) {
    state.boxToMapZ = 1.0f / worldHorizontalScale_;
  }
  state.verticesFogged = worldFogVertices_;
  return state;
}

// T105: what the 3D skybox pass has to work with. Reported rather than guessed,
// for the same reason as the fog above: the trace has to describe the buffer
// that was actually built, not the entity it was built from.
WorldSky3dUploadState Renderer::worldSky3dState() const {
  WorldSky3dUploadState state;
  state.enabled = worldSky3d_.enabled;
  state.present = worldSky3d_.present;
  state.scale = worldSky3d_.scale;
  state.cluster = worldSky3d_.cluster;
  state.fog = worldSky3d_.fog;
  state.vertexCount = static_cast<std::size_t>(worldSky3dVertexCount_);
  state.triangleCount = worldSky3dTriangleCount_;
  state.batches = worldSky3dBatches_.size();
  state.drawnTriangles = worldSky3dDrawnTriangles_;
  state.drewThisFrame = worldSky3dDrewThisFrame_;
  return state;
}

bool Renderer::uploadTexture(const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  std::string error;
  const bool uploaded = device_ && (settings_.daModelLighting
    ? texture_.createMipped(device_.Get(), context_.Get(), rgba, width, height, &error,
        64ull * 1024ull * 1024ull, 2048)
    : texture_.create(device_.Get(), rgba, width, height, &error));
  if (!uploaded) {
    if (!error.empty()) OutputDebugStringA(("Texture2D upload failed: " + error + "\n").c_str());
    lastError_ = E_INVALIDARG;
    return false;
  }
  return true;
}

// T68: the HUD's one sampled image (the basemap). Created once and then *updated
// in place* when the size matches: recreating the texture on every upload churned
// device objects, and the failure path is the reason everything is created before
// anything is replaced -- a rejected upload must leave the previous texture, the
// previous tag and the bound SRV exactly as they were.
bool Renderer::setHudImageTexture(UINT width, UINT height, const std::uint8_t* rgba,
    const std::string& tag, std::string* error) {
  if (!device_) { if (error) *error = "no-device"; return false; }
  if (!rgba || width == 0 || height == 0) { if (error) *error = "empty"; return false; }
  if (width > 16384 || height > 16384) { if (error) *error = "too-large"; return false; }
  if (hudImageTexture_ && hudImageWidth_ == width && hudImageHeight_ == height) {
    // Stride width*4 with no padding: the source is the decoder's straight RGBA
    // run, and a padded stride would shear the image by one texel per row.
    context_->UpdateSubresource(hudImageTexture_.Get(), 0, nullptr, rgba, width * 4, 0);
    // The texture carries a generated mip chain (see the create path), so the
    // new base level must rebuild it or the 250 px panel would sample a stale
    // high-mip average from the previous image.
    if (hudImageView_) context_->GenerateMips(hudImageView_.Get());
    hudImageTag_ = tag;
    if (error) *error = "ok";
    return true;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  // MipLevels = 0 + GENERATE_MIPS: the basemap is up to 2099 px and lands in a
  // 250 px panel, so MIN_MAG_MIP_LINEAR needs real mips to avoid the moire a
  // point/min-mag-only sample produces. This is the "not a nearest-neighbour
  // mosaic" part of the contract; hudImageSamplerMode() publishes it.
  description.MipLevels = 0;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  description.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (FAILED(device_->CreateTexture2D(&description, nullptr, texture.GetAddressOf()))) {
    if (error) *error = "create-texture";
    return false;
  }
  // A mip-mapped texture cannot take its base level through the creation call
  // when the desc says 'all mips' on this feature level, so upload level 0 and
  // let the runtime derive the rest.
  context_->UpdateSubresource(texture.Get(), 0, nullptr, rgba, width * 4, 0);
  UINT mipLevels = 1;
  for (UINT size = width > height ? width : height; size > 1; size >>= 1) ++mipLevels;
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
  viewDescription.Format = description.Format;
  viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDescription.Texture2D.MipLevels = static_cast<UINT>(-1);
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  if (FAILED(device_->CreateShaderResourceView(texture.Get(), &viewDescription, view.GetAddressOf()))) {
    if (error) *error = "create-view";
    return false;
  }
  if (!hudImageSampler_) {
    // Linear: the basemap is rendered larger than the panel it lands in, and a
    // point-sampled 1835x1103 map squeezed into 250 px aliases into noise. Clamp:
    // the quad's uvs are a crop, so wrap addressing would drag the opposite edge
    // into the visible edge.
    D3D11_SAMPLER_DESC samplerDescription{};
    samplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&samplerDescription, hudImageSampler_.GetAddressOf()))) {
      if (error) *error = "create-sampler";
      return false;
    }
  }
  context_->GenerateMips(view.Get());
  hudImageTexture_ = texture;
  hudImageView_ = view;
  hudImageWidth_ = width;
  hudImageHeight_ = height;
  hudImageMipLevels_ = mipLevels;
  hudImageTag_ = tag;
  if (error) *error = "ok";
  return true;
}

// F0 (2026-11-23): the DirectWrite glyph atlas. Created on the first frame that
// draws UI-font text, updated whenever hud_text's revision moves (a new glyph or
// a cleared atlas). DEFAULT usage + UpdateSubresource: it changes rarely --
// glyphs are rasterised once and stay -- so a dynamic map every frame would be
// the wrong trade. Linear filtering, because the texels are antialiased coverage.
bool Renderer::hudUiEnsureAtlas() {
  if (!device_ || !context_) return false;
  const std::uint8_t* pixels = hudTextAtlasPixels();
  if (!pixels) return false;
  if (!hudUiTexture_ || !hudUiView_ || !hudUiSampler_) {
    D3D11_TEXTURE2D_DESC description{};
    description.Width = static_cast<UINT>(kHudTextAtlasSize);
    description.Height = static_cast<UINT>(kHudTextAtlasSize);
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    const HRESULT created = resourceFaultHit("hud.uiatlas.create")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateTexture2D(&description, nullptr, texture.GetAddressOf());
    if (FAILED(created)) {
      ++resourceRefusals_;
      std::fprintf(stderr, "[renderer-resource] refuse surface=hud.uiatlas.create kind=create hresult=0x%08lX size=%d\n",
        static_cast<unsigned long>(created), kHudTextAtlasSize);
      std::fflush(stderr);
      return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
    viewDescription.Format = description.Format;
    viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    viewDescription.Texture2D.MipLevels = 1;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateShaderResourceView(texture.Get(), &viewDescription, view.GetAddressOf()))) return false;
    D3D11_SAMPLER_DESC samplerDescription{};
    samplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
    if (FAILED(device_->CreateSamplerState(&samplerDescription, sampler.GetAddressOf()))) return false;
    hudUiTexture_ = std::move(texture);
    hudUiView_ = std::move(view);
    hudUiSampler_ = std::move(sampler);
    hudUiAtlasRevision_ = ~static_cast<std::uint64_t>(0);  // force the first upload
  }
  const std::uint64_t revision = hudTextAtlasRevision();
  if (revision != hudUiAtlasRevision_) {
    context_->UpdateSubresource(hudUiTexture_.Get(), 0, nullptr, pixels,
      static_cast<UINT>(kHudTextAtlasSize), 0);
    hudUiAtlasRevision_ = revision;
  }
  return true;
}

void Renderer::clearHudImageTexture() {
  // Unbind before releasing: the pass leaves the view in slot 1, and binding a
  // released view is an immediate-context error the next draw would inherit.
  if (context_) {
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(1, 1, &none);
  }
  hudImageView_.Reset();
  hudImageTexture_.Reset();
  hudImageWidth_ = 0;
  hudImageHeight_ = 0;
  hudImageMipLevels_ = 0;
  hudImageTag_.clear();
}

std::string Renderer::hudImageTextureFormat() const {
  return hudImageView_ ? "DXGI_FORMAT_R8G8B8A8_UNORM" : "none";
}

std::string Renderer::hudImageSamplerMode() const {
  if (!hudImageSampler_) return "none";
  return "linear-mip";
}

double Renderer::displayRefreshHz() const {
  if (!swapChain_) return 0.0;
  Microsoft::WRL::ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC desc{};
  if (FAILED(swapChain_->GetContainingOutput(output.GetAddressOf()))
      || FAILED(output->GetDesc(&desc))) return 0.0;
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  if (!EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode)
      || mode.dmDisplayFrequency <= 1) return 0.0;
  return static_cast<double>(mode.dmDisplayFrequency);
}

void Renderer::resize(UINT width, UINT height) {
  if (!swapChain_ || width == 0 || height == 0 || (width == width_ && height == height_)) return;
  // F0-c: ResizeBuffers refuses with DXGI_ERROR_INVALID_CALL (0x887A0001) while
  // the immediate context still references a back buffer, and releasing the views
  // this renderer owns was never enough -- the context binding is the reference.
  // Unbind first, then release, then resize. The count is what lets a self-test
  // observe that the unbind ran instead of inferring it from a resize that worked.
  if (context_) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
  }
  ++resizeUnbindCount_;
  releaseTarget();
  const HRESULT result = swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, swapChainFlags_);
  if (FAILED(result)) { lastError_ = result; return; }
  if (!createTarget(width, height)) lastError_ = E_FAIL;
  else lastError_ = S_OK;
}

bool Renderer::createPopoutTarget(UINT width, UINT height) {
  if (!popoutSwapChain_ || !device_ || width == 0 || height == 0) return false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
  if (FAILED(popoutSwapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) return false;
  if (FAILED(device_->CreateRenderTargetView(backBuffer.Get(), nullptr, popoutTarget_.GetAddressOf()))) return false;
  D3D11_TEXTURE2D_DESC depthDesc{};
  depthDesc.Width = width;
  depthDesc.Height = height;
  depthDesc.MipLevels = 1;
  depthDesc.ArraySize = 1;
  depthDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  depthDesc.SampleDesc.Count = 1;
  depthDesc.Usage = D3D11_USAGE_DEFAULT;
  depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  if (FAILED(device_->CreateTexture2D(&depthDesc, nullptr, popoutDepthTexture_.GetAddressOf()))) {
    releasePopoutTarget();
    return false;
  }
  if (FAILED(device_->CreateDepthStencilView(popoutDepthTexture_.Get(), nullptr, popoutDepthStencilView_.GetAddressOf()))) {
    releasePopoutTarget();
    return false;
  }
  popoutWidth_ = width;
  popoutHeight_ = height;
  return true;
}

void Renderer::releasePopoutTarget() {
  popoutDepthStencilView_.Reset();
  popoutDepthTexture_.Reset();
  popoutTarget_.Reset();
  popoutWidth_ = 0;
  popoutHeight_ = 0;
}

bool Renderer::attachPopoutWindow(HWND window) {
  if (!device_ || !window || !IsWindow(window)) return false;
  if (popoutWindow_ == window && popoutSwapChain_ && popoutTarget_) return true;
  detachPopoutWindow();
  RECT client{};
  if (!GetClientRect(window, &client)) return false;
  const UINT width = static_cast<UINT>((std::max)(2L, client.right - client.left));
  const UINT height = static_cast<UINT>((std::max)(2L, client.bottom - client.top));
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
  if (FAILED(device_.As(&dxgiDevice)) || !dxgiDevice) return false;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (FAILED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) || !adapter) return false;
  Microsoft::WRL::ComPtr<IDXGIFactory> factory;
  if (FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf()))) || !factory) return false;
  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 2;
  desc.BufferDesc.Width = width;
  desc.BufferDesc.Height = height;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  desc.Flags = 0u;
  HRESULT hr = factory->CreateSwapChain(device_.Get(), &desc, popoutSwapChain_.GetAddressOf());
  if (FAILED(hr)) {
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    hr = factory->CreateSwapChain(device_.Get(), &desc, popoutSwapChain_.GetAddressOf());
  }
  if (FAILED(hr) || !popoutSwapChain_) {
    popoutSwapChain_.Reset();
    return false;
  }
  factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
  popoutWindow_ = window;
  if (!createPopoutTarget(width, height)) {
    detachPopoutWindow();
    return false;
  }
  return true;
}

void Renderer::resizePopoutWindow(UINT width, UINT height) {
  if (!popoutSwapChain_ || width < 2u || height < 2u
      || (width == popoutWidth_ && height == popoutHeight_)) return;
  if (context_) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
  }
  releasePopoutTarget();
  const HRESULT hr = popoutSwapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0u);
  if (FAILED(hr)) return;
  createPopoutTarget(width, height);
}

void Renderer::detachPopoutWindow() {
  if (context_) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->Flush();
  }
  releasePopoutTarget();
  popoutSwapChain_.Reset();
  popoutWindow_ = nullptr;
}


void Renderer::shutdown() {
  resetGpuFrameTiming();
  if (context_) context_->ClearState();
  releaseTarget();
  detachPopoutWindow();
  texture_.reset();
  worldTexture_.reset();
  worldBlendTexture_.reset();
  worldBlendModulateTexture_.reset();
  worldBumpTexture_.reset();
  worldBumpAtlasTextures_.clear();
  worldBump2AtlasTextures_.clear();
  worldBumpFeature_ = WorldFeatureState{};
  worldBump2Feature_ = WorldFeatureState{};
  worldDetailFeature_ = WorldFeatureState{};
  worldDetailAtlasTextures_.clear();
  worldEnvTexture_.reset();
  worldLightmapTexture_.reset();
  worldCubemapTexture_.Reset();
  worldCubemapView_.Reset();
  worldCubemapSize_ = 0;
  worldSkyTexture_.Reset();
  worldSkyView_.Reset();
  worldSkyVertexBuffer_.Reset();
  worldSkyConstants_.Reset();
  worldSkyRasterizerState_.Reset();
  worldNoCullRasterizerState_.Reset();
  worldSkyVertexCount_ = 0;
  worldSkySide_ = 0;
  worldSkyIndexCapacity_ = 0;
  worldSkyResampled_ = false;
  worldSkyState_ = WorldSkyState::Unavailable;
  worldSkyReason_ = "no sky box was uploaded";
  worldSkyDrewThisFrame_ = false;
  // T105: the 3D skybox's buffers go with the box's. worldSky3d_ itself is left
  // alone: it is what the caller asked for, not what was uploaded, and the map
  // load that follows re-reports it before the world is uploaded again.
  worldSky3dVertexBuffer_.Reset();
  worldSky3dIndexBuffer_.Reset();
  worldSky3dConstants_.Reset();
  worldSky3dVertexCount_ = 0;
  worldSky3dTriangleCount_ = 0;
  worldSky3dBatches_.clear();
  worldSky3dDrawnTriangles_ = 0;
  worldSky3dDrewThisFrame_ = false;
  // ---- T2 (2026-10-14): the water surface --------------------------------
  // Reset with the rest of the world's GPU state so a new map starts from
  // "no water was uploaded" rather than from the previous map's surface.
  worldWaterVertexBuffer_.Reset();
  worldWaterTexture_.reset();
  worldWaterRasterizerState_.Reset();
  worldDecalRasterizerState_.Reset();
  worldTranslucentRasterizerState_.Reset();
  worldTranslucentNoCullRasterizerState_.Reset();
  worldDecalDepthStencilState_.Reset();
  worldWaterVertexCount_ = 0;
  worldWaterTextureSide_ = 0;
  worldWaterTextureBound_ = false;
  worldWaterDrewThisFrame_ = false;
  worldWaterState_ = WorldWaterSurfaceState::Unavailable;
  worldWaterReflectionState_ = WorldWaterSurfaceState::Unavailable;
  worldWaterRefractionState_ = WorldWaterSurfaceState::Unavailable;
  worldWaterReason_ = "no water geometry was uploaded";
  waterSurfaceSample_ = WaterSurfaceSampleState{};
  // T2 (2026-10-14): the ViewModel's advanced-material GPU state. The counters
  // go back to zero with the resources they describe; the cumulative upload
  // counter does not, because it is a whole-run reading.
  viewModelBumpTexture_.Reset();
  viewModelBumpView_.Reset();
  viewModelSelfillumMaskTexture_.Reset();
  viewModelSelfillumMaskView_.Reset();
  viewModelBumpBound_ = false;
  viewModelSelfillumMaskBound_ = false;
  viewModelMaterialEffects_ = ViewModelMaterialEffects{};
  viewModelMaterialEffectsSet_ = false;
  viewModelMaterialSample_ = ViewModelMaterialSampleState{};
  worldIndexBuffer_.Reset();
  worldIndexCapacity_ = 0;
  worldIndexCount_ = 0;
  worldVisClipApplied_ = false;
  worldVisDrawnTriangles_ = 0;
  worldVisHiddenTriangles_ = 0;
  worldVisTrianglesWithoutCluster_ = 0;
  worldVisInputTriangles_ = 0;
  worldVisCameraCluster_ = -1;
  worldVisClipState_ = WorldVisClipState::Unavailable;
  worldVisClipReason_ = "no pvs draw list was handed to the renderer";
  worldVisDrewIndexed_ = false;
  worldDisplacedTriangleCount_ = 0;
  worldWaterTriangleCount_ = 0;
  worldVertexBuffer_.Reset();
  worldDynamicBrushVertexBuffer_.Reset();
  worldDynamicBrushConstants_.Reset();
  worldDynamicBrushVertexCount_ = 0;
  worldDynamicBrushVertexCapacity_ = 0;
  worldDynamicBrushStaticTriangles_ = nullptr;
  worldDynamicBrushStaticTriangleCount_ = 0;
  worldDynamicBrushStaticModels_ = nullptr;
  worldDynamicBrushStaticModelCount_ = 0;
  worldDynamicBrushModelSpans_.clear();
  worldDynamicBrushDrawEntries_.clear();
  worldDynamicBrushDrawCalls_ = 0;
  worldDynamicBrushSampleVertex_[0] = worldDynamicBrushSampleVertex_[1] = worldDynamicBrushSampleVertex_[2] = 0.0f;
  // N05 step 3: the clip-capture channel. The cached reading describes a device
  // that no longer exists, so it goes with the resources -- a stale clip quad
  // surviving a device reset would be read as "this frame's vertex stage". The
  // request flag is a caller setting like worldIsolatedTriangle_ and survives.
  worldClipCaptureGeometryShader_.Reset();
  worldClipCaptureBuffer_.Reset();
  worldClipCaptureReadback_.Reset();
  worldClipCaptureValid_ = false;
  worldClipCaptureAttempted_ = false;
  worldClipCaptureFailure_ = "no capture has run on this device";
  for (int i = 0; i < 12; ++i) worldClipCaptureVertex_[i] = 0.0f;
  for (int i = 0; i < 3; ++i) worldClipCaptureIndex_[i] = 0u;
  worldClipCaptureViewport_[0] = 0.0f; worldClipCaptureViewport_[1] = 0.0f;
  worldClipCaptureViewport_[2] = 0.0f; worldClipCaptureViewport_[3] = 0.0f;
  projectileVertexBuffer_.Reset();
  projectileVertexCapacity_ = 0;
  projectileVertexCount_ = 0;
  particleVertexBuffer_.Reset();
  particleVertexCapacity_ = 0;
  particleVertexCount_ = 0;
  projectileTrackVertexBuffer_.Reset();
  projectileTrackVertexCapacity_ = 0;
  projectileTrackVertexCount_ = 0;
  gameplayFxVertexBuffer_.Reset();
  gameplayFxVertexCapacity_ = 0;
  hudUiView_.Reset();
  hudUiTexture_.Reset();
  hudUiSampler_.Reset();
  hudUiAtlasRevision_ = 0;
  projectileTrackPointCount_ = 0;
  entityMarkerVertexBuffer_.Reset();
  entityMarkerVertexCapacity_ = 0;
  entityMarkerVertexCount_ = 0;
  entityModelInstanceBuffer_.Reset();
  entityBoneView_.Reset();
  entityBoneBuffer_.Reset();
  entityBoneCapacity_ = 0;
  entityBoneMatrixCount_ = 0;
  leafAmbientCubeView_.Reset();
  leafAmbientCubeBuffer_.Reset();
  leafAmbientCubeCapacity_ = 0;
  leafAmbientSlotCount_ = 0;
  entityModelInstanceCapacity_ = 0;
  entityModelVertexCount_ = 0;
  entityModelInstanceCount_ = 0;
  entityModelInstanceSlotCount_ = 0;
  entityModelSkinnedInstanceCount_ = 0;
  entityModelUntexturedRangeCount_ = 0;
  entityModelMeshFrame_ = 0;
  mapStaticPropInstanceCount_ = 0;
  worldPropIdInstanceCount_ = 0;
  entityModelTexturedRangeCount_ = 0;
  entityModelTexturedInstanceCount_ = 0;
  entityModelMeshTruncatedCount_ = 0;
  entityModelTextureCount_ = 0;
  entityModelDrawRanges_.clear();
  entityModelMeshes_.clear();
  modelVertexBuffer_.Reset();
  modelGpuStatus_ = ModelGpuStatus::NotLoaded;
  // First-person pass objects.
  viewModelVertexBuffer_.Reset();
  viewModelVertexCount_ = 0;
  viewModelOffhandVertexBuffer_.Reset();
  viewModelOffhandVertexCount_ = 0;
  viewModelOffhandDrawRanges_.clear();
  setViewModelOffhandPose(0, 0);
  viewModelWeaponVertexBuffer_.Reset();
  viewModelWeaponVertexCount_ = 0;
  viewModelWeaponMeshRadius_ = 0.0f;
  viewModelWeaponState_ = ViewModelDrawState{};
  viewModelWeaponDrawReason_ = "the weapon body pass never ran";
  viewModelWeaponCenterClip_.fill(0.0f);
  viewModelDrawRanges_.clear();
  // The cache goes with the device that owns the textures. Unlike the upload
  // counter, `viewModelTexturesReused_` is reset too: a reuse is a statement
  // about a texture that exists, and after a device reset none do.
  viewModelMaterialTextures_.clear();
  viewModelTexturesReused_ = 0;
  viewModelFallbackRanges_ = 0;
  viewModelBoundSlots_ = 0;
  viewModelBlendedRanges_ = 0;
  viewModelAlphaTestedRanges_ = 0;
  viewModelAlphaBlendState_.Reset();
  viewModelBoneView_.Reset();
  viewModelBoneBuffer_.Reset();
  viewModelBoneCapacity_ = 0;
  viewModelBoneUploadCount_ = 0;
  viewModelConstants_.Reset();
  viewModelDepthStencilState_.Reset();
  viewModelRasterizerState_.Reset();
  viewModelInputLayout_.Reset();
  viewModelVertexShader_.Reset();
  viewModelPixelShader_.Reset();
  viewModelState_ = ViewModelDrawState{};
  viewModelDrawReason_ = "the pass never ran";
  worldBoundsValid_ = false;
  worldLightmapStatus_ = WorldLightmapStatus::Unavailable;
  worldLightmapIntensity_ = 1.0f;
  worldConstants_.Reset();
  worldMaterialProxyConstants_.Reset();
  worldDynamicBrushConstants_.Reset();
  worldDynamicBrushVertexBuffer_.Reset();
  worldDynamicBrushVertexCount_ = 0;
  worldDynamicBrushVertexCapacity_ = 0;
  worldDynamicBrushStaticTriangles_ = nullptr;
  worldDynamicBrushStaticTriangleCount_ = 0;
  worldDynamicBrushStaticModels_ = nullptr;
  worldDynamicBrushStaticModelCount_ = 0;
  worldDynamicBrushModelSpans_.clear();
  worldDynamicBrushDrawEntries_.clear();
  modelSkinningConstants_.Reset();
  modelLightingConstants_.Reset();
  worldInputLayout_.Reset();
  modelInputLayout_.Reset();
  entityModelInputLayout_.Reset();
  worldPixelShader_.Reset();
  skyPixelShader_.Reset();
  worldVertexShader_.Reset();
  worldDynamicBrushVertexShader_.Reset();
  modelVertexShader_.Reset();
  entityModelVertexShader_.Reset();
  modelPixelShader_.Reset();
  worldVertexCount_ = 0;
  worldLightmappedVertexCount_ = 0;
  projectileVertexCount_ = 0;
  particleVertexCount_ = 0;
  projectileTrackVertexCount_ = 0;
  projectileTrackPointCount_ = 0;
  modelVertexCount_ = 0;
  sampler_.Reset();
  depthStencilState_.Reset();
  worldSkyDepthStencilState_.Reset();
  rasterizerState_.Reset();
  pixelShader_.Reset();
  vertexShader_.Reset();
  if (frameLatencyWaitable_ != nullptr) {
    CloseHandle(frameLatencyWaitable_);
    frameLatencyWaitable_ = nullptr;
  }
  target_.Reset();
  multisampleScene_.Reset();
  resolveDestination_.Reset();
  resolvedTarget_.Reset();
  depthTexture_.Reset();
  depthCopyTexture_.Reset();
  depthCopySrv_.Reset();
  depthStencilView_.Reset();
  popoutSwapChain_.Reset();
  popoutDepthTexture_.Reset();
  popoutTarget_.Reset();
  popoutDepthStencilView_.Reset();
  bulletTracerVertexBuffer_.Reset();
  bulletTracerVertexCapacity_ = 0;
  bulletTracerVertexCount_ = 0;
  bulletTracerSegmentCount_ = 0;
  overlayVertexShader_.Reset();
  overlayLineVertexShader_.Reset();
  overlayLineInputLayout_.Reset();
  overlayPixelShader_.Reset();
  overlayConstants_.Reset();
  overlayXRayDepthState_.Reset();
  overlayDepthTestedState_.Reset();
  for (auto& s : overlayOutlineMaskState_) s.Reset();
  for (auto& s : overlayOutlineEdgeState_) s.Reset();
  overlayRasterizerState_.Reset();
  overlayInstanceBuffer_.Reset();
  overlayInstanceCapacity_ = 0;
  overlayInstanceCount_ = 0;
  overlayLineBuffer_.Reset();
  overlayLineCapacity_ = 0;
  overlayLineVertexCount_ = 0;
  gameplayFxVertexShader_.Reset();
  gameplayFxPixelShader_.Reset();
  gameplayFxInputLayout_.Reset();
  flameSpriteTexture_.Reset();
  flameSpriteSrv_.Reset();
  heatVignetteVertexShader_.Reset();
  heatVignettePixelShader_.Reset();
  trajectoryRibbonVertexShader_.Reset();
  trajectoryRibbonPixelShader_.Reset();
  trajectoryRibbonInputLayout_.Reset();
  modelWorldLightBuffer_.Reset();
  modelWorldLightView_.Reset();
  modelWorldLightCapacity_ = 0;
  modelWorldLightCount_ = 0;
  viewModelAttachmentVertexBuffer_.Reset();
  viewModelAttachmentVertexCount_ = 0;
  viewModelArmDrawCallCount_ = 0;
  viewModelWeaponDrawCallCount_ = 0;
  viewModelDrawCallCount_ = 0;
  viewModelDrawCount_ = 0;
  viewModelEffectiveBoneCount_ = 0;
  viewModelOffhandBoneCount_ = 0;
  worldAtlasTextures_.clear();
  worldAtlasCount_ = 0;
  worldBlendedBatchCount_ = 0;
  worldBlendedTriangleCount_ = 0;
  worldCutoutTriangleCount_ = 0;
  worldBlendAtlasTextures_.clear();
  worldModulateAtlasTextures_.clear();
  worldWaterBumpTexture_.reset();
  worldDrawBatches_.clear();
  worldTriangleBatch_.clear();
  lastSlot0View_ = nullptr;
  modelLightwarpLutTexture_.Reset();
  modelLightwarpLutView_.Reset();
  lightwarpClampSampler_.Reset();
  worldAlphaBlendState_.Reset();
  mapAdditiveBlendState_.Reset();
  mapModulateBlendState_.Reset();
  mapModulate2xBlendState_.Reset();
  worldBlendedDepthStencilState_.Reset();
  rangeDepthStaging_.Reset();
  hudVertexShader_.Reset();
  hudPixelShader_.Reset();
  hudInputLayout_.Reset();
  hudVertexBuffer_.Reset();
  hudRectCapacity_ = 0;
  hudRectVertexCount_ = 0;
  hudGlyphCount_ = 0;
  hudConstants_.Reset();
  hudRasterizerState_.Reset();
  hudDepthStencilState_.Reset();
  hudBlendState_.Reset();
  hudFontTexture_.Reset();
  hudFontView_.Reset();
  hudSampler_.Reset();
  hudImageTexture_.Reset();
  hudImageView_.Reset();
  hudImageSampler_.Reset();
  blurVertexShader_.Reset();
  blurPixelShader_.Reset();
  blurConstants_.Reset();
  blurSampler_.Reset();
  blurSnapshot_.Reset();
  blurSnapshotView_.Reset();
  blurTextureA_.Reset();
  blurViewA_.Reset();
  blurTargetA_.Reset();
  blurTextureB_.Reset();
  blurViewB_.Reset();
  blurTargetB_.Reset();
  for (auto& q : gpuFrameQueries_) {
    q.disjoint.Reset();
    q.begin.Reset();
    q.end.Reset();
    q.frame = 0;
  }
  activeGpuFrameQuery_ = nullptr;
  staticModelLightCache_.clear();
  staticModelLightCacheWorldValid_ = false;
  entityModelUploadedRowsHash_.clear();
  overlayModelUploadedRowsHash_.clear();
  overlayDrawRanges_.clear();
  overlayInstances_.clear();
  modelWorldLights_.clear();
  entityScratchLeafCubes_.clear();
  projectedSceneText_.clear();
  entityModelFirstUntexturedRange_.clear();
  daViewModelMap_ = nullptr;
  prePresentHook_ = nullptr;
  prePresentUser_ = nullptr;
  swapChainFlags_ = 0u;
  swapChain_.Reset();
  context_.Reset();
  device_.Reset();
  window_ = nullptr;
  lastError_ = S_OK;
}

double Renderer::waitForFrameLatency(DWORD timeoutMs) {
  if (frameLatencyWaitable_ == nullptr) return 0.0;
  LARGE_INTEGER freq{};
  LARGE_INTEGER t0{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);
  WaitForSingleObjectEx(frameLatencyWaitable_, timeoutMs, TRUE);
  LARGE_INTEGER t1{};
  QueryPerformanceCounter(&t1);
  return freq.QuadPart > 0
    ? 1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(freq.QuadPart)
    : 0.0;
}

// ---- D-33a: the sampler is the one device state the settings reach once ------
// `samplerDescription.MipLODBias` is read from settings_ inside initialize and
// handed to CreateSamplerState there; nothing rebuilt it afterwards. A mip bias
// applied after startup (the command line applies --texture-mip-bias after
// --quality, see main.cpp) therefore lived in settings_ only: the switch was
// parsed, saved and traced, and no pixel changed. The description below is the
// initialize one, rebuilt from the current settings; a caller with no device
// (settings set before initialize) has nothing to rebuild and succeeds.
bool Renderer::refreshSamplerState() {
  if (!device_) return true;
  D3D11_SAMPLER_DESC samplerDescription{};
  samplerDescription.Filter = settings_.anisotropicLevel > 1
    ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
  samplerDescription.MaxAnisotropy = static_cast<UINT>(settings_.anisotropicLevel);
  samplerDescription.MipLODBias = static_cast<FLOAT>(settings_.textureMipBias);
  samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> rebuilt;
  const HRESULT hr = device_->CreateSamplerState(&samplerDescription, rebuilt.GetAddressOf());
  if (FAILED(hr)) {
    // A failed refresh leaves the previous sampler in use: settings_ carries the new
    // bias but the device still samples with the old one. The trace has to say so,
    // otherwise source=--texture-mip-bias claims a value the device never received.
    lastError_ = E_FAIL;
    wchar_t message[160];
    swprintf_s(message, L"texture: sampler refresh failed hr=0x%08lX using stale\n",
      static_cast<unsigned long>(hr));
    OutputDebugStringW(message);
    return false;
  }
  sampler_ = rebuilt;
  return true;
}

bool Renderer::createRasterizerStates() {
  if (!device_) return true;
  D3D11_RASTERIZER_DESC rasterDescription{};
  rasterDescription.FillMode = D3D11_FILL_SOLID;
  rasterDescription.CullMode = D3D11_CULL_BACK;
  rasterDescription.FrontCounterClockwise = horizontalFlipCorrectionEnabled() ? TRUE : FALSE;
  rasterDescription.DepthClipEnable = TRUE;
  rasterDescription.MultisampleEnable = multisampleScene_ != nullptr;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> mainState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> skyState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> noCullState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> waterState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> decalState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> translucentState;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> translucentNoCullState;
  if (FAILED(device_->CreateRasterizerState(&rasterDescription, mainState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC skyRasterDescription = rasterDescription;
  skyRasterDescription.CullMode = D3D11_CULL_NONE;
  if (FAILED(device_->CreateRasterizerState(&skyRasterDescription, skyState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC worldNoCullDescription = rasterDescription;
  worldNoCullDescription.CullMode = D3D11_CULL_NONE;
  if (FAILED(device_->CreateRasterizerState(&worldNoCullDescription, noCullState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC waterRasterDescription = rasterDescription;
  waterRasterDescription.DepthBias = -256;
  waterRasterDescription.SlopeScaledDepthBias = -2.0f;
  if (FAILED(device_->CreateRasterizerState(&waterRasterDescription, waterState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC decalRasterDescription = rasterDescription;
  decalRasterDescription.DepthBias = -32;
  decalRasterDescription.SlopeScaledDepthBias = -2.5f;
  decalRasterDescription.DepthBiasClamp = -0.002f;
  if (FAILED(device_->CreateRasterizerState(&decalRasterDescription, decalState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC translucentRasterDescription = rasterDescription;
  translucentRasterDescription.DepthBias = -12;
  translucentRasterDescription.SlopeScaledDepthBias = -1.5f;
  translucentRasterDescription.DepthBiasClamp = -0.001f;
  if (FAILED(device_->CreateRasterizerState(&translucentRasterDescription, translucentState.GetAddressOf()))) return false;
  D3D11_RASTERIZER_DESC translucentNoCullDescription = translucentRasterDescription;
  translucentNoCullDescription.CullMode = D3D11_CULL_NONE;
  if (FAILED(device_->CreateRasterizerState(&translucentNoCullDescription, translucentNoCullState.GetAddressOf()))) return false;
  rasterizerState_ = mainState;
  worldSkyRasterizerState_ = skyState;
  worldNoCullRasterizerState_ = noCullState;
  worldWaterRasterizerState_ = waterState;
  worldDecalRasterizerState_ = decalState;
  worldTranslucentRasterizerState_ = translucentState;
  worldTranslucentNoCullRasterizerState_ = translucentNoCullState;
  return true;
}

bool Renderer::refreshMultisampleTarget() {
  if (!device_ || !swapChain_ || width_ == 0 || height_ == 0) return true;
  if (context_) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
  }
  releaseTarget();
  if (!createTarget(width_, height_)) {
    lastError_ = E_FAIL;
    return false;
  }
  if (!createRasterizerStates()) {
    lastError_ = E_FAIL;
    return false;
  }
  return true;
}

// ---- T-125 §21: the minimap blur, behind TF2_BLUR_MINIMAP -----------------
//
// This renderer has no post-processing: the scene is drawn straight into the back
// buffer and the HUD is drawn over it. The minimum honest blur is this -- the
// scene pass is copied to an offscreen snapshot, run through a separable gaussian
// (horizontal into A, vertical A into B, repeated `passes` times) and copied back
// over the scene at the one point where the HUD has not drawn yet. Nothing below
// runs unless TF2_BLUR_MINIMAP is set to a non-zero value, so the default frame is
// byte-identical to the frame this tree produced before the feature existed.
namespace {
// A knob that cannot be parsed keeps the default: a broken environment must not
// quietly become "blur with radius 0", which would look like the feature ran.
float blurKnobFloat(const char* name, float fallback) {
  const char* text = std::getenv(name);
  if (!text || !*text) return fallback;
  char* end = nullptr;
  const double value = std::strtod(text, &end);
  if (end == text || !std::isfinite(value) || !(value > 0.0)) return fallback;
  return static_cast<float>(value);
}

unsigned blurKnobUnsigned(const char* name, unsigned fallback) {
  const char* text = std::getenv(name);
  if (!text || !*text) return fallback;
  char* end = nullptr;
  const long value = std::strtol(text, &end, 10);
  if (end == text || value <= 0) return fallback;
  return static_cast<unsigned>(value);
}
}  // namespace

bool Renderer::ensureBlurResources() {
  if (!device_ || !context_ || !swapChain_ || width_ == 0 || height_ == 0) return false;
  if (!blurVertexShader_ || !blurPixelShader_ || !blurConstants_ || !blurSampler_) {
    Microsoft::WRL::ComPtr<ID3DBlob> vertexBytecode;
    Microsoft::WRL::ComPtr<ID3DBlob> pixelBytecode;
    HRESULT result = S_OK;
    const bool compiled =
      compileShader(shaders::blurVertexSource, "main", "vs_5_0", vertexBytecode, &result) &&
      compileShader(shaders::blurPixelSource, "main", "ps_5_0", pixelBytecode, &result);
    if (!compiled) {
      lastError_ = result;
      blurState_ = 0;
      std::printf("blur: state=unavailable reason=compile hresult=0x%08lX\n",
        static_cast<unsigned long>(result));
      return false;
    }
    if (FAILED(device_->CreateVertexShader(vertexBytecode->GetBufferPointer(),
          vertexBytecode->GetBufferSize(), nullptr, blurVertexShader_.GetAddressOf())) ||
        FAILED(device_->CreatePixelShader(pixelBytecode->GetBufferPointer(),
          pixelBytecode->GetBufferSize(), nullptr, blurPixelShader_.GetAddressOf()))) {
      blurState_ = 0;
      std::printf("blur: state=unavailable reason=shader-object\n");
      return false;
    }
    D3D11_BUFFER_DESC constantsDescription{};
    constantsDescription.ByteWidth = 16;   // one float4: the per-tap uv offset
    constantsDescription.Usage = D3D11_USAGE_DEFAULT;
    constantsDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&constantsDescription, nullptr, blurConstants_.GetAddressOf()))) {
      blurState_ = 0;
      return false;
    }
    D3D11_SAMPLER_DESC samplerDescription{};
    samplerDescription.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDescription.MaxLOD = 0.0f;   // the targets have one mip; more would sample nothing
    if (FAILED(device_->CreateSamplerState(&samplerDescription, blurSampler_.GetAddressOf()))) {
      blurState_ = 0;
      return false;
    }
  }
  // The size is the back buffer's, not the window's: a pane split renders into
  // the same surface, and a resize changes it. Comparing against the cached size
  // is what makes the targets follow a resize instead of stretching a stale one.
  if (blurSnapshot_ && blurTextureA_ && blurTextureB_ && blurWidth_ == width_ && blurHeight_ == height_) {
    return true;
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) {
    blurState_ = 0;
    return false;
  }
  D3D11_TEXTURE2D_DESC description{};
  backBuffer->GetDesc(&description);
  description.Usage = D3D11_USAGE_DEFAULT;
  description.CPUAccessFlags = 0;
  description.MiscFlags = 0;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.SampleDesc.Count = 1;
  description.SampleDesc.Quality = 0;
  description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  // Replacing the ComPtrs releases the previous size's targets before the new
  // ones are created, so a resize never holds both sets at once.
  releaseBlurTargets();
  D3D11_TEXTURE2D_DESC snapshotDescription = description;
  snapshotDescription.BindFlags = D3D11_BIND_SHADER_RESOURCE;   // only ever read back
  if (FAILED(device_->CreateTexture2D(&snapshotDescription, nullptr, blurSnapshot_.GetAddressOf())) ||
      FAILED(device_->CreateShaderResourceView(blurSnapshot_.Get(), nullptr, blurSnapshotView_.GetAddressOf())) ||
      FAILED(device_->CreateTexture2D(&description, nullptr, blurTextureA_.GetAddressOf())) ||
      FAILED(device_->CreateShaderResourceView(blurTextureA_.Get(), nullptr, blurViewA_.GetAddressOf())) ||
      FAILED(device_->CreateRenderTargetView(blurTextureA_.Get(), nullptr, blurTargetA_.GetAddressOf())) ||
      FAILED(device_->CreateTexture2D(&description, nullptr, blurTextureB_.GetAddressOf())) ||
      FAILED(device_->CreateShaderResourceView(blurTextureB_.Get(), nullptr, blurViewB_.GetAddressOf())) ||
      FAILED(device_->CreateRenderTargetView(blurTextureB_.Get(), nullptr, blurTargetB_.GetAddressOf()))) {
    lastError_ = E_FAIL;
    blurState_ = 0;
    releaseBlurTargets();
    std::printf("blur: state=unavailable reason=targets\n");
    return false;
  }
  blurWidth_ = width_;
  blurHeight_ = height_;
  std::printf("blur: targets=%ux%u radius=%.2f passes=%u\n", blurWidth_, blurHeight_,
    static_cast<double>(blurRadius_), blurPasses_);
  return true;
}

void Renderer::releaseBlurTargets() {
  blurSnapshot_.Reset();
  blurSnapshotView_.Reset();
  blurTextureA_.Reset();
  blurViewA_.Reset();
  blurTargetA_.Reset();
  blurTextureB_.Reset();
  blurViewB_.Reset();
  blurTargetB_.Reset();
  blurWidth_ = 0;
  blurHeight_ = 0;
}

void Renderer::setMapOverviewBlurOpen(bool open) {
  mapOverviewBlurOpen_ = open;
  if (!open && blurSnapshot_) {
    releaseBlurTargets();
    std::printf("blur: released frames=%llu\n", static_cast<unsigned long long>(blurFrames_));
  }
}

void Renderer::blurSceneIfEnabled() {
  if (!mapOverviewBlurOpen_.value_or(true)) return;
  if (blurState_ < 0) {
    const char* switchText = std::getenv("TF2_BLUR_MINIMAP");
    const bool enabled = switchText && *switchText
      ? std::strtol(switchText, nullptr, 10) != 0 : mapOverviewBlurOpen_.has_value();
    blurState_ = 0;
    if (enabled) {
      blurRadius_ = blurKnobFloat("TF2_BLUR_MINIMAP_RADIUS", 1.0f);
      blurPasses_ = blurKnobUnsigned("TF2_BLUR_MINIMAP_PASSES", 2u);
      blurState_ = 1;
      std::printf("blur: state=on radius=%.2f passes=%u\n",
        static_cast<double>(blurRadius_), blurPasses_);
    }
  }
  if (blurState_ != 1) return;
  if (!context_ || !swapChain_ || !target_ || !depthStencilView_) return;
  if (!ensureBlurResources()) return;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) return;
  // Save the three pieces of pipeline state this pass must not leak. Everything
  // else it touches (shaders, constants, SRVs, samplers, blend, depth) is put
  // back below; the input layout and topology are read back rather than assumed
  // because the HUD pass draws its own geometry immediately after this.
  Microsoft::WRL::ComPtr<ID3D11InputLayout> savedInputLayout;
  context_->IAGetInputLayout(savedInputLayout.GetAddressOf());
  D3D11_PRIMITIVE_TOPOLOGY savedTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  context_->IAGetPrimitiveTopology(&savedTopology);
  D3D11_VIEWPORT savedViewport{};
  UINT savedViewportCount = 1;
  context_->RSGetViewports(&savedViewportCount, &savedViewport);
  context_->CopyResource(blurSnapshot_.Get(), backBuffer.Get());
  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(width_);
  viewport.Height = static_cast<float>(height_);
  viewport.MaxDepth = 1.0f;
  context_->RSSetViewports(1, &viewport);
  context_->RSSetState(worldNoCullRasterizerState_.Get());
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(blurVertexShader_.Get(), nullptr, 0);
  context_->PSSetShader(blurPixelShader_.Get(), nullptr, 0);
  ID3D11Buffer* constants = blurConstants_.Get();
  context_->PSSetConstantBuffers(0, 1, &constants);
  ID3D11SamplerState* sampler = blurSampler_.Get();
  context_->PSSetSamplers(0, 1, &sampler);
  // Opaque and depth-off: the passes read a snapshot and write a target. The
  // scene's depth buffer is left alone because the HUD pass still uses it.
  context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
  context_->OMSetDepthStencilState(nullptr, 0);
  const float stepX = blurRadius_ / static_cast<float>(width_);
  const float stepY = blurRadius_ / static_cast<float>(height_);
  for (unsigned pass = 0; pass < blurPasses_; ++pass) {
    const float horizontal[4] = {stepX, 0.0f, 0.0f, 0.0f};
    context_->UpdateSubresource(blurConstants_.Get(), 0, nullptr, horizontal, 0, 0);
    ID3D11ShaderResourceView* source = (pass == 0u) ? blurSnapshotView_.Get() : blurViewB_.Get();
    context_->PSSetShaderResources(0, 1, &source);
    ID3D11RenderTargetView* target = blurTargetA_.Get();
    context_->OMSetRenderTargets(1, &target, nullptr);
    context_->Draw(3, 0);
    // A becomes the vertical pass input, so release it as the current output first.
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    const float vertical[4] = {0.0f, stepY, 0.0f, 0.0f};
    context_->UpdateSubresource(blurConstants_.Get(), 0, nullptr, vertical, 0, 0);
    source = blurViewA_.Get();
    context_->PSSetShaderResources(0, 1, &source);
    target = blurTargetB_.Get();
    context_->OMSetRenderTargets(1, &target, nullptr);
    context_->Draw(3, 0);
    // Unbind the target before the next pass binds it as a source: one resource
    // may not be a render target and a shader resource in the same draw.
    context_->OMSetRenderTargets(0, nullptr, nullptr);
  }
  // The vertical pass wrote B last; hand that back over the scene in place.
  context_->CopyResource(backBuffer.Get(), blurTextureB_.Get());
  // Restore the frame's own state so enabling the blur can never move a HUD pixel:
  // a leftover SRV, sampler, shader or blend state would change what the HUD pass
  // reads, and the gate's HUD-only region is what would catch it.
  context_->IASetInputLayout(savedInputLayout.Get());
  context_->IASetPrimitiveTopology(savedTopology);
  context_->RSSetViewports(1, &savedViewport);
  ID3D11ShaderResourceView* noTexture = nullptr;
  context_->PSSetShaderResources(0, 1, &noTexture);
  ID3D11SamplerState* noSampler = nullptr;
  context_->PSSetSamplers(0, 1, &noSampler);
  ID3D11Buffer* noConstants = nullptr;
  context_->PSSetConstantBuffers(0, 1, &noConstants);
  context_->VSSetShader(nullptr, nullptr, 0);
  context_->PSSetShader(nullptr, nullptr, 0);
  if (resolvedTarget_) context_->OMSetRenderTargets(1, resolvedTarget_.GetAddressOf(), nullptr);
  else context_->OMSetRenderTargets(1, target_.GetAddressOf(), depthStencilView_.Get());
  context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
  context_->OMSetDepthStencilState(depthStencilState_.Get(), 0);
  context_->RSSetState(rasterizerState_.Get());
  ++blurFrames_;
}

} // namespace tf2::native

