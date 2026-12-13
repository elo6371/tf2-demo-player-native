#include "entity_interp_view.h"

#include <cstdio>
#include <string>

// F-group (G-8 trace hygiene): the destination for animation trace code.
//
// Why this file exists
// --------------------
// The product file is 18,863 lines against a 12,000-line target, and every
// trace-only commit kept adding another block to it. Those blocks live inside
// the animation loop and reach for the sampled pose, the draw instance and the
// clock, so moving them later means moving the loop with them; the longer they
// stay, the more the structural target costs. The 2026-11-25 tasklist therefore
// makes this file the destination for new animation-trace code: readers and
// writers added from now on belong here, not in main.cpp.
//
// The pose-gate trace changes that motivated the split (serverTick=/sceneTick=
// on the anim lines, posebones by bone name) are still carried by main.cpp this
// round; they move in the G-8 follow-up, when the surrounding loop can move with
// them.
//
// The build already compiles this file (native/cmake/tf2-product.cmake), so the
// graph carried the destination before the first move landed.
//
// First tenant: CA-02b's interp: line. It is a pure formatter over a value type
// (EntityInterpolatedTransform) and builds no static initializer.
//
// Behaviour: no product code path reaches it today. The only call sites are the two
// checkText oracle comparisons in tools/entity_interp_view_probe.cpp (testTraceShape);
// tools/demo_open_probe.cpp consumes the interp view but never calls this formatter,
// so a default run cannot behave differently because of this file.
//
// EntityInterpLimits::trace is declared but deliberately not read yet: this change
// wires no emitter. Whoever wires one must format through this function, or the
// sentence above stops being true.
//
// Binary: this file is in the tf2_demo_native source list, so the rebuilt exe is
// expected to gain an external symbol and to move its hash -- expected, and
// unverified until that rebuild, not a measured fact. The byte claim is measured on
// the pinned frames after that rebuild (D-82 and the two-family repin), never on the
// exe hash. (If the exe hash does NOT move, function-level linking dropped the
// symbol: check the .obj.)

namespace tf2::native {

std::string formatEntityInterpTrace(const EntityInterpolatedTransform& blended) {
  char buffer[192];
  std::snprintf(buffer, sizeof(buffer), "interp: ent=%u frac=%.3f src=%s reason=%s",
                static_cast<unsigned>(blended.entityIndex),
                blended.frac,
                blended.source != nullptr ? blended.source : "hold",
                blended.reason != nullptr ? blended.reason : "no-series");
  return std::string(buffer);
}

}  // namespace tf2::native
