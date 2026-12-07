#pragma once

#include <Lambda/Core/Geometry.hpp>
#include <Lambda/Core/Color.hpp>

#include <optional>

namespace lambdaui {

class Canvas;
class OverlayManager;
struct WindowBackground;
namespace scenegraph {
class SceneGraph;
}

void renderWindowFrame(Canvas& canvas,
                       std::optional<scenegraph::SceneGraph> const& sceneGraph,
                       Size windowSize, OverlayManager const& overlays,
                       WindowBackground const& background);

} // namespace lambdaui
