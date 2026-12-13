#include "crosshair_overlay.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tf2::native {

namespace {

struct RectBox {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;
};

constexpr float kPi = 3.14159265358979323846f;

std::vector<RectBox> computeSeekerFillBoxes(int viewportWidth, int viewportHeight,
                                            float& outSize, float& outCx, float& outCy,
                                            float& outOutlinePx) {
  std::vector<RectBox> fills;
  if (viewportWidth <= 0 || viewportHeight <= 0) {
    outSize = 0.0f;
    outCx = 0.0f;
    outCy = 0.0f;
    outOutlinePx = 0.0f;
    return fills;
  }

  // [DA] src/player/view.rs:4572: (rect.height() * CROSSHAIR_SCALE).round().max(16.0)
  outSize = (std::max)(kCrosshairMinSizePx,
    std::round(static_cast<float>(viewportHeight) * kCrosshairScale));
  outCx = std::round(static_cast<float>(viewportWidth) * 0.5f);
  outCy = std::round(static_cast<float>(viewportHeight) * 0.5f);
  // Crisp 1px+ outline scaled with crosshair size (1px at 32..63px, 2px at 64..95px, ...).
  outOutlinePx = (std::max)(1.0f, std::floor(outSize / 32.0f));

  const float dotW = (std::max)(2.0f, std::round(outSize * (2.0f / 32.0f)));
  const float stroke = (std::max)(2.0f, std::round(outSize * (2.0f / 32.0f)));
  const float radius = outSize * kCrosshairArcRadiusRatio;
  const float halfAngleRad = kCrosshairArcHalfAngleDeg * (kPi / 180.0f);

  fills.reserve(static_cast<std::size_t>(1 + 2 * kCrosshairArcSegments));

  // Center dot.
  fills.push_back(RectBox{
    std::round(outCx - dotW * 0.5f),
    std::round(outCy - dotW * 0.5f),
    dotW,
    dotW,
  });

  // Left '(' and right ')' inward-curving parenthesis arcs, mirrored around (outCx, outCy).
  for (int i = 0; i < kCrosshairArcSegments; ++i) {
    const float t0 = -1.0f + 2.0f * static_cast<float>(i)
      / static_cast<float>(kCrosshairArcSegments);
    const float t1 = -1.0f + 2.0f * static_cast<float>(i + 1)
      / static_cast<float>(kCrosshairArcSegments);
    const float theta0 = t0 * halfAngleRad;
    const float theta1 = t1 * halfAngleRad;
    const float thetaMid = 0.5f * (theta0 + theta1);

    const float dx0 = radius * std::cos(theta0);
    const float dx1 = radius * std::cos(theta1);
    const float distX = std::round(radius * std::cos(thetaMid));
    const float y0 = outCy + radius * std::sin(theta0);
    const float y1 = outCy + radius * std::sin(theta1);

    const float segW = (std::max)(stroke, std::round(std::abs(dx1 - dx0) + stroke * 0.75f));
    const float segH = (std::max)(2.0f, std::ceil(std::abs(y1 - y0)) + 1.0f);
    const float segY = std::round(0.5f * (y0 + y1) - segH * 0.5f);

    // Left arc '('
    fills.push_back(RectBox{
      std::round(outCx - distX - segW * 0.5f),
      segY,
      segW,
      segH,
    });
    // Right arc ')'
    fills.push_back(RectBox{
      std::round(outCx + distX - segW * 0.5f),
      segY,
      segW,
      segH,
    });
  }

  return fills;
}

Renderer::HudPrimitive makeFilledRect(float x, float y, float w, float h,
                                      float r, float g, float b, float a) {
  Renderer::HudPrimitive p;
  p.kind = Renderer::HudPrimitiveKind::Rect;
  p.filled = true;
  p.x = x;
  p.y = y;
  p.w = w;
  p.h = h;
  p.colour[0] = r;
  p.colour[1] = g;
  p.colour[2] = b;
  p.colour[3] = a;
  return p;
}

}  // namespace

CrosshairMetrics computeCrosshairMetrics(int viewportWidth, int viewportHeight) {
  CrosshairMetrics metrics;
  float size = 0.0f;
  float cx = 0.0f;
  float cy = 0.0f;
  float ol = 0.0f;
  const std::vector<RectBox> fills = computeSeekerFillBoxes(
    viewportWidth, viewportHeight, size, cx, cy, ol);
  if (fills.empty()) return metrics;

  float minX = static_cast<float>(viewportWidth);
  float minY = static_cast<float>(viewportHeight);
  float maxX = 0.0f;
  float maxY = 0.0f;
  for (const RectBox& box : fills) {
    minX = (std::min)(minX, (std::max)(0.0f, box.x - ol));
    minY = (std::min)(minY, (std::max)(0.0f, box.y - ol));
    maxX = (std::max)(maxX, (std::min)(static_cast<float>(viewportWidth), box.x + box.w + ol));
    maxY = (std::max)(maxY, (std::min)(static_cast<float>(viewportHeight), box.y + box.h + ol));
  }
  metrics.sizePx = static_cast<int>(size);
  metrics.centerX = static_cast<int>(cx);
  metrics.centerY = static_cast<int>(cy);
  metrics.boxX = static_cast<int>(minX);
  metrics.boxY = static_cast<int>(minY);
  metrics.boxW = maxX > minX ? static_cast<int>(maxX - minX) : 0;
  metrics.boxH = maxY > minY ? static_cast<int>(maxY - minY) : 0;
  return metrics;
}

std::vector<Renderer::HudPrimitive> buildCrosshairPrimitives(int viewportWidth, int viewportHeight) {
  std::vector<Renderer::HudPrimitive> out;
  float size = 0.0f;
  float cx = 0.0f;
  float cy = 0.0f;
  float ol = 0.0f;
  const std::vector<RectBox> fills = computeSeekerFillBoxes(
    viewportWidth, viewportHeight, size, cx, cy, ol);
  if (fills.empty()) return out;

  const float radius = size * kCrosshairArcRadiusRatio;
  const float halfAngle = kCrosshairArcHalfAngleDeg * (kPi / 180.0f);
  const float arcEndX = radius * std::cos(halfAngle);
  const float arcEndY = radius * std::sin(halfAngle);
  const float strokeRadius = (std::max)(1.0f, size / 32.0f);
  const float extent = radius + strokeRadius + ol + 1.0f;
  constexpr int samplesPerAxis = 4;
  constexpr float sampleCount = samplesPerAxis * samplesPerAxis;
  const int left = static_cast<int>(std::floor(cx - extent));
  const int right = static_cast<int>(std::ceil(cx + extent));
  const int top = static_cast<int>(std::floor(cy - extent));
  const int bottom = static_cast<int>(std::ceil(cy + extent));
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      int ink = 0;
      int white = 0;
      for (int sy = 0; sy < samplesPerAxis; ++sy) {
        for (int sx = 0; sx < samplesPerAxis; ++sx) {
          const float dx = std::abs(x + (sx + 0.5f) / samplesPerAxis - cx);
          const float dy = std::abs(y + (sy + 0.5f) / samplesPerAxis - cy);
          const float fromCenter = std::sqrt(dx * dx + dy * dy);
          const bool onArc = dy * arcEndX <= dx * arcEndY;
          const float endDx = dx - arcEndX;
          const float endDy = dy - arcEndY;
          const float arcDistance = onArc ? std::abs(fromCenter - radius)
            : std::sqrt(endDx * endDx + endDy * endDy);
          const float distance = (std::min)(fromCenter, arcDistance);
          if (distance <= strokeRadius) ++white;
          if (distance <= strokeRadius + ol) ++ink;
        }
      }
      if (ink == 0) continue;
      const float shade = static_cast<float>(white) / ink;
      out.push_back(makeFilledRect(static_cast<float>(x), static_cast<float>(y),
        1.0f, 1.0f, shade, shade, shade, ink / sampleCount));
    }
  }
  return out;
}

}  // namespace tf2::native
