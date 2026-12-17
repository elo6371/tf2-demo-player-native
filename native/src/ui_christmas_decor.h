#pragma once

#include <Windows.h>
#include <d2d1_1.h>
#include <d2d1helper.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>

namespace tf2::native {

// Draws a festive ivy-wrapped wire string of twinkling fairy lights strictly
// along the very outermost frame rim (top, right, bottom, left edges) without
// obscuring any inner workspace or player UI content.
inline void drawChristmasFairyLightsFrame(ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* scratch, float width, float height, float scale,
    bool reserveTopLeftCorner) {
  if (!ctx || !scratch || width < 40.0f || height < 40.0f) return;
  const float s = (scale > 0.25f && scale < 4.0f) ? scale : 1.0f;
  const float rim = 5.0f * s;
  const float spacing = 28.0f * s;
  const float cornerSkip = reserveTopLeftCorner ? (54.0f * s) : 0.0f;
  const float topStart = cornerSkip > rim ? cornerSkip : rim;

  // Subtle gold inner hairline separating outer holiday rim from inner content
  const float innerRim = 10.2f * s;
  scratch->SetColor(D2D1::ColorF(0.79f, 0.64f, 0.30f, 0.34f));
  ctx->DrawRectangle(D2D1::RectF(innerRim, innerRim, width - innerRim, height - innerRim),
    scratch, 1.0f * s);

  static constexpr float kBulbColors[5][3] = {
    {1.00f, 0.23f, 0.19f},  // Ruby Red
    {1.00f, 0.84f, 0.08f},  // Warm Gold
    {0.20f, 0.85f, 0.38f},  // Emerald Green
    {0.24f, 0.78f, 0.98f},  // Ice Cyan
    {1.00f, 0.94f, 0.76f},  // Warm Snow White
  };

  const double tSec = static_cast<double>(GetTickCount64()) * 0.001;
  int bulbIdx = 0;

  // Helper: draw one wavy ivy-wrapped electrical cord + evergreen ivy leaves + bulbs along an edge
  auto drawIvyEdge = [&](float x0, float y0, float x1, float y1, float nx, float ny) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 12.0f * s) return;
    const float tx = dx / len;
    const float ty = dy / len;
    const float step = 6.0f * s;
    const float waveAmp = 2.1f * s;
    const float freq = 6.2831853f / spacing;

    auto ptAt = [&](float d, float phaseShift, float ampScale) -> D2D1_POINT_2F {
      const float w = std::sin(d * freq + phaseShift) * waveAmp * ampScale;
      return D2D1::Point2F(x0 + tx * d + nx * w, y0 + ty * d + ny * w);
    };

    // 1a. Primary evergreen ivy vine (thick undulating pine-green stem)
    scratch->SetColor(D2D1::ColorF(0.11f, 0.38f, 0.20f, 0.96f));
    D2D1_POINT_2F prevVine = ptAt(0.0f, 0.0f, 1.0f);
    for (float d = step; d <= len + step * 0.5f; d += step) {
      const float cd = d < len ? d : len;
      const D2D1_POINT_2F cur = ptAt(cd, 0.0f, 1.0f);
      ctx->DrawLine(prevVine, cur, scratch, 2.3f * s);
      prevVine = cur;
    }

    // 1b. Intertwined dark electrical wire cord wrapping around the ivy vine
    scratch->SetColor(D2D1::ColorF(0.06f, 0.11f, 0.08f, 0.95f));
    D2D1_POINT_2F prevWire = ptAt(0.0f, 1.5707963f, 0.85f);
    for (float d = step; d <= len + step * 0.5f; d += step) {
      const float cd = d < len ? d : len;
      const D2D1_POINT_2F cur = ptAt(cd, 1.5707963f, 0.85f);
      ctx->DrawLine(prevWire, cur, scratch, 1.35f * s);
      prevWire = cur;
    }

    // 2. Small evergreen ivy leaf clusters sprouting along the vine between bulbs
    for (float d = spacing * 0.45f; d <= len - 8.0f * s; d += spacing * 0.5f) {
      const D2D1_POINT_2F base = ptAt(d, 0.0f, 1.0f);
      const float side = (static_cast<int>(d / (spacing * 0.5f)) % 2 == 0) ? 1.0f : -1.0f;
      const float lx = base.x + nx * (side * 2.2f * s) + tx * (1.8f * s);
      const float ly = base.y + ny * (side * 2.2f * s) + ty * (1.8f * s);
      scratch->SetColor(D2D1::ColorF(0.15f, 0.48f, 0.25f, 0.92f));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lx, ly), 2.5f * s, 1.6f * s), scratch);
      scratch->SetColor(D2D1::ColorF(0.30f, 0.68f, 0.36f, 0.72f));
      ctx->DrawLine(base, D2D1::Point2F(lx, ly), scratch, 0.8f * s);
    }

    // 3. Connected fairy light bulbs perched along the wire with sockets and glow
    for (float d = 14.0f * s; d <= len - 10.0f * s; d += spacing) {
      const D2D1_POINT_2F anchor = ptAt(d, 1.5707963f, 0.85f);
      const float bx = anchor.x + nx * (1.6f * s);
      const float by = anchor.y + ny * (1.6f * s);

      const auto& c = kBulbColors[bulbIdx % 5];
      const float phase = static_cast<float>(tSec * 2.3 + static_cast<double>(bulbIdx) * 1.17);
      const float twinkle = 0.68f + 0.32f * std::sin(phase);
      ++bulbIdx;

      // Short drop stem from wire to socket
      scratch->SetColor(D2D1::ColorF(0.08f, 0.14f, 0.10f, 0.95f));
      ctx->DrawLine(anchor, D2D1::Point2F(bx, by), scratch, 1.2f * s);

      // Metallic socket cap attaching bulb to wire
      scratch->SetColor(D2D1::ColorF(0.16f, 0.20f, 0.15f, 0.98f));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(anchor.x + nx * (0.5f * s), anchor.y + ny * (0.5f * s)),
        1.7f * s, 1.7f * s), scratch);

      // Outer soft festive halo
      scratch->SetColor(D2D1::ColorF(c[0], c[1], c[2], 0.22f * twinkle));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 5.6f * s, 5.6f * s), scratch);

      // Mid glow
      scratch->SetColor(D2D1::ColorF(c[0], c[1], c[2], 0.50f * twinkle));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 3.7f * s, 3.7f * s), scratch);

      // Crisp bulb core
      scratch->SetColor(D2D1::ColorF(c[0], c[1], c[2], 0.97f));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 2.4f * s, 2.4f * s), scratch);

      // Specular highlight dot
      scratch->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.88f * twinkle));
      ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx - 0.65f * s, by - 0.65f * s),
        0.8f * s, 0.8f * s), scratch);
    }
  };

  // Top edge (left to right, inward normal = +Y)
  drawIvyEdge(topStart, rim, width - rim, rim, 0.0f, 1.0f);
  // Right edge (top to bottom, inward normal = -X)
  drawIvyEdge(width - rim, rim, width - rim, height - rim, -1.0f, 0.0f);
  // Bottom edge (right to left, inward normal = -Y)
  drawIvyEdge(width - rim, height - rim, rim, height - rim, 0.0f, -1.0f);
  // Left edge (bottom to top, inward normal = +X)
  drawIvyEdge(rim, height - rim, rim, topStart, 1.0f, 0.0f);
}

// Draws a crisp cartoon-style TF2 gear emblem wearing a jaunty red Santa hat
// in the top-left outer frame corner (used on both Workspace and Player).
inline void drawChristmasCartoonTf2Logo(ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* scratch, float cx, float cy, float radius) {
  if (!ctx || !scratch || radius < 6.0f) return;
  const float r = radius;
  const float inkW = (radius * 0.14f) > 1.3f ? (radius * 0.14f) : 1.3f;
  const D2D1_COLOR_F ink = D2D1::ColorF(0.14f, 0.08f, 0.05f, 1.0f);
  const D2D1_COLOR_F bgCut = D2D1::ColorF(0.07f, 0.13f, 0.10f, 1.0f);

  // Soft warm holiday glow behind badge
  scratch->SetColor(D2D1::ColorF(1.0f, 0.78f, 0.28f, 0.18f));
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 1.26f, r * 1.26f), scratch);

  // 1. Cartoon TF2 Emblem (warm orange circle + dark cartoon ink + 4-spoke cross cutout)
  scratch->SetColor(ink);
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 1.06f, r * 1.06f), scratch);

  scratch->SetColor(D2D1::ColorF(0.91f, 0.47f, 0.14f, 1.0f));  // Classic TF2 cartoon orange
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.94f, r * 0.94f), scratch);

  // Subtle cartoon top-left highlight crescent
  scratch->SetColor(D2D1::ColorF(1.00f, 0.67f, 0.29f, 0.75f));
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - r * 0.16f, cy - r * 0.16f),
    r * 0.68f, r * 0.68f), scratch);
  scratch->SetColor(D2D1::ColorF(0.91f, 0.47f, 0.14f, 1.0f));
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - r * 0.04f, cy - r * 0.04f),
    r * 0.66f, r * 0.66f), scratch);

  // Iconic tilted TF2 4-quadrant cross spokes (15 deg tilt)
  const float angle = 0.26f;
  const float cs = std::cos(angle);
  const float sn = std::sin(angle);
  const float spokeLen = r * 1.02f;
  const float spokeW = r * 0.28f;
  scratch->SetColor(bgCut);
  ctx->DrawLine(D2D1::Point2F(cx - cs * spokeLen, cy - sn * spokeLen),
    D2D1::Point2F(cx + cs * spokeLen, cy + sn * spokeLen), scratch, spokeW);
  ctx->DrawLine(D2D1::Point2F(cx + sn * spokeLen, cy - cs * spokeLen),
    D2D1::Point2F(cx - sn * spokeLen, cy + cs * spokeLen), scratch, spokeW);

  // Center ring outline & hollow center hole
  scratch->SetColor(ink);
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.44f, r * 0.44f), scratch);
  scratch->SetColor(bgCut);
  ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.34f, r * 0.34f), scratch);

  // Crisp outer cartoon ring stroke
  scratch->SetColor(ink);
  ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.98f, r * 0.98f), scratch, inkW);

  // 2. Jaunty Cartoon Santa Hat perched on top-left of the TF2 emblem
  Microsoft::WRL::ComPtr<ID2D1Factory> factory;
  ctx->GetFactory(&factory);
  if (factory) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> hatGeo;
    if (SUCCEEDED(factory->CreatePathGeometry(&hatGeo)) && hatGeo) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(hatGeo->Open(&sink)) && sink) {
        const D2D1_POINT_2F pLeft  = D2D1::Point2F(cx - r * 0.92f, cy - r * 0.56f);
        const D2D1_POINT_2F pPeak  = D2D1::Point2F(cx - r * 0.15f, cy - r * 1.62f);
        const D2D1_POINT_2F pTip   = D2D1::Point2F(cx + r * 0.98f, cy - r * 1.06f);
        const D2D1_POINT_2F pRight = D2D1::Point2F(cx + r * 0.62f, cy - r * 0.72f);
        sink->BeginFigure(pLeft, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
          D2D1::Point2F(cx - r * 0.78f, cy - r * 1.48f), pPeak));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
          D2D1::Point2F(cx + r * 0.46f, cy - r * 1.68f), pTip));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
          D2D1::Point2F(cx + r * 0.78f, cy - r * 1.18f), pRight));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();

        scratch->SetColor(D2D1::ColorF(0.88f, 0.15f, 0.16f, 1.0f));
        ctx->FillGeometry(hatGeo.Get(), scratch);
        scratch->SetColor(D2D1::ColorF(1.00f, 0.44f, 0.42f, 0.80f));
        ctx->DrawLine(D2D1::Point2F(cx - r * 0.55f, cy - r * 0.95f),
          D2D1::Point2F(cx - r * 0.10f, cy - r * 1.38f), scratch, r * 0.14f);
        scratch->SetColor(ink);
        ctx->DrawGeometry(hatGeo.Get(), scratch, inkW);
      }
    }
  }

  // Fluffy scalloped white fur brim across top of the TF2 gear
  const float brimPts[5][2] = {
    {-0.82f, -0.58f}, {-0.44f, -0.70f}, {-0.04f, -0.76f}, {0.34f, -0.74f}, {0.66f, -0.64f}
  };
  scratch->SetColor(ink);
  for (int i = 0; i < 5; ++i) {
    ctx->FillEllipse(D2D1::Ellipse(
      D2D1::Point2F(cx + brimPts[i][0] * r, cy + brimPts[i][1] * r),
      r * 0.27f, r * 0.23f), scratch);
  }
  scratch->SetColor(D2D1::ColorF(0.99f, 0.99f, 0.96f, 1.0f));
  for (int i = 0; i < 5; ++i) {
    ctx->FillEllipse(D2D1::Ellipse(
      D2D1::Point2F(cx + brimPts[i][0] * r, cy + brimPts[i][1] * r),
      r * 0.21f, r * 0.17f), scratch);
  }

  // Cute fluffy white pom-pom at the drooping hat tip
  const D2D1_POINT_2F pom = D2D1::Point2F(cx + r * 1.02f, cy - r * 1.00f);
  scratch->SetColor(ink);
  ctx->FillEllipse(D2D1::Ellipse(pom, r * 0.28f, r * 0.28f), scratch);
  scratch->SetColor(D2D1::ColorF(0.99f, 0.99f, 0.96f, 1.0f));
  ctx->FillEllipse(D2D1::Ellipse(pom, r * 0.21f, r * 0.21f), scratch);
}

}  // namespace tf2::native
