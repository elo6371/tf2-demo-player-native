#include "texture2d.h"
#include "world_material.h"

#include <limits>

namespace tf2::native {

bool Texture2D::create(ID3D11Device* device, const std::vector<std::uint8_t>& rgba,
    UINT width, UINT height, std::string* error, std::uint64_t maxBytes, DXGI_FORMAT format) {
  reset();
  const auto fail = [&](const char* message) {
    if (error) *error = message;
    reset();
    return false;
  };
  if (!device || width == 0 || height == 0) return fail("invalid D3D11 texture dimensions");
  if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
    return fail("unsupported RGBA texture format");
  }
  const auto rowBytes = static_cast<std::uint64_t>(width)
    * (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
  const auto expected = rowBytes * height;
  if (rowBytes > std::numeric_limits<UINT>::max() || expected != rgba.size()) {
    return fail("RGBA texture buffer size does not match dimensions");
  }
  if (expected > maxBytes) return fail("RGBA texture exceeds the caller's byte budget");
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA initial{};
  initial.pSysMem = rgba.data();
  initial.SysMemPitch = static_cast<UINT>(rowBytes);
  if (FAILED(device->CreateTexture2D(&description, &initial, texture_.GetAddressOf()))) {
    return fail("D3D11 texture creation failed");
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
  viewDescription.Format = description.Format;
  viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDescription.Texture2D.MipLevels = 1;
  if (FAILED(device->CreateShaderResourceView(texture_.Get(), &viewDescription, view_.GetAddressOf()))) {
    return fail("D3D11 shader resource view creation failed");
  }
  width_ = width;
  height_ = height;
  return true;
}

bool Texture2D::createMipped(ID3D11Device* device, ID3D11DeviceContext* context,
    const std::vector<std::uint8_t>& rgba, UINT width, UINT height,
    std::string* error, std::uint64_t maxBytes, UINT maxExtent) {
  reset();
  failureHresult_ = S_OK;
  const UINT longest = (std::max)(width, height);
  if (maxExtent && longest > maxExtent) {
    const auto fit = [maxExtent, longest](UINT extent) {
      return (std::max)(1u, static_cast<UINT>(static_cast<std::uint64_t>(extent) * maxExtent / longest));
    };
    const UINT scaledWidth = fit(width), scaledHeight = fit(height);
    std::vector<std::uint8_t> scaled;
    if (!resampleRgba(rgba, width, height, scaledWidth, scaledHeight, scaled)) {
      failureHresult_ = E_INVALIDARG;
      if (error) *error = "material texture resize failed";
      return false;
    }
    return createMipped(device, context, scaled, scaledWidth, scaledHeight, error, maxBytes);
  }
  const auto fail = [&](const char* message) {
    if (error) *error = message;
    // Owner 2026-11-26 20:15 (lead): a refusal always leaves a real HRESULT behind.
    // The only caller that reads it asks "is this E_OUTOFMEMORY, i.e. can a smaller
    // tile work", and S_OK would answer both "no error" and "retry is pointless".
    // A refusal with no device call to quote -- bad arguments, a buffer that does not
    // match its dimensions, a byte budget -- is E_FAIL, which is what a blanket
    // failure has always meant here.
    if (failureHresult_ == S_OK) failureHresult_ = E_FAIL;
    reset();
    return false;
  };
  if (!device || !context || width == 0 || height == 0) {
    return fail("invalid D3D11 mipped texture arguments");
  }
  const auto rowBytes = static_cast<std::uint64_t>(width) * 4;
  const auto expected = rowBytes * height;
  if (rowBytes > std::numeric_limits<UINT>::max() || expected != rgba.size()) {
    return fail("RGBA texture buffer size does not match dimensions");
  }
  // The guard keeps the meaning it has in create(): it bounds the DATA the caller
  // supplies. The generated chain is a fixed 4/3 of that (a geometric series), so
  // counting it here would refuse the very atlases whose budget is stated as
  // "exactly this atlas" (T12 passes albedoBytes, and a 4112-square atlas is
  // 67.6 MiB by construction) -- measured: every atlas was refused and the world
  // silently fell back to one material texture, which reads as a washed-out grey
  // frame rather than as a failure.
  if (expected > maxBytes) {
    return fail("RGBA texture exceeds the caller's byte budget");
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 0;  // full chain down to 1x1
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  description.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  const HRESULT created = device->CreateTexture2D(&description, nullptr, texture_.GetAddressOf());
  if (FAILED(created)) {
    // Owner 2026-11-26 19:45: the device's own answer, not a blanket E_FAIL --
    // this is the line that lets the world atlas tell "out of memory" (retry
    // smaller) from "that size is not a texture" (not retryable).
    failureHresult_ = created;
    return fail("D3D11 mipped texture creation failed");
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
  viewDescription.Format = description.Format;
  viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDescription.Texture2D.MipLevels = static_cast<UINT>(-1);
  const HRESULT viewCreated = device->CreateShaderResourceView(
    texture_.Get(), &viewDescription, view_.GetAddressOf());
  if (FAILED(viewCreated)) {
    // The view is a second device allocation: it can be the call that runs out of
    // memory while the texture succeeded, and then the smaller tile is still the
    // right answer. Report it, do not blanket it.
    failureHresult_ = viewCreated;
    return fail("D3D11 mipped shader resource view creation failed");
  }
  context->UpdateSubresource(texture_.Get(), 0, nullptr, rgba.data(),
    static_cast<UINT>(rowBytes), 0);
  context->GenerateMips(view_.Get());
  width_ = width;
  height_ = height;
  return true;
}

bool Texture2D::createCompressedMipped(ID3D11Device* device,
    const std::vector<std::uint8_t>& data,
    const std::vector<VtfCompressedMip>& mips,
    UINT width, UINT height, DXGI_FORMAT format,
    std::string* error, std::uint64_t maxBytes) {
  reset();
  failureHresult_ = S_OK;
  const auto fail = [&](const char* message) {
    if (error) *error = message;
    if (failureHresult_ == S_OK) failureHresult_ = E_FAIL;
    reset();
    return false;
  };
  const bool validFormat = format == DXGI_FORMAT_BC1_UNORM
    || format == DXGI_FORMAT_BC2_UNORM
    || format == DXGI_FORMAT_BC3_UNORM;
  if (!device || !validFormat || width < 4 || height < 4 || (width & 3u) != 0
      || (height & 3u) != 0 || mips.empty() || mips.size() > 16 || data.empty()) {
    return fail("invalid D3D11 compressed texture arguments");
  }
  if (data.size() > maxBytes) {
    return fail("compressed texture exceeds the caller's byte budget");
  }
  std::vector<D3D11_SUBRESOURCE_DATA> subresources(mips.size());
  for (std::size_t i = 0; i < mips.size(); ++i) {
    const auto& mip = mips[i];
    if (mip.rowPitch == 0 || mip.byteSize == 0
        || mip.offset > data.size() || mip.byteSize > data.size() - mip.offset) {
      return fail("compressed texture mip data out of bounds");
    }
    subresources[i].pSysMem = data.data() + mip.offset;
    subresources[i].SysMemPitch = mip.rowPitch;
    subresources[i].SysMemSlicePitch = 0;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = static_cast<UINT>(mips.size());
  description.ArraySize = 1;
  description.Format = format;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const HRESULT created = device->CreateTexture2D(
    &description, subresources.data(), texture_.GetAddressOf());
  if (FAILED(created)) {
    failureHresult_ = created;
    return fail("D3D11 compressed texture creation failed");
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
  viewDescription.Format = format;
  viewDescription.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDescription.Texture2D.MostDetailedMip = 0;
  viewDescription.Texture2D.MipLevels = static_cast<UINT>(mips.size());
  const HRESULT viewCreated = device->CreateShaderResourceView(
    texture_.Get(), &viewDescription, view_.GetAddressOf());
  if (FAILED(viewCreated)) {
    failureHresult_ = viewCreated;
    return fail("D3D11 compressed shader resource view creation failed");
  }
  width_ = width;
  height_ = height;
  return true;
}

void Texture2D::reset() {
  view_.Reset();
  texture_.Reset();
  width_ = 0;
  height_ = 0;
}

} // namespace tf2::native
