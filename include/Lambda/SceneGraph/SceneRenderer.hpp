#pragma once

/// \file Lambda/SceneGraph/SceneRenderer.hpp
///
/// Recursive stateless renderer for the scene graph.

namespace lambdaui {

class Canvas;

namespace scenegraph {

class SceneGraph;
class SceneNode;

void render(Canvas& canvas, SceneGraph const& graph);
void render(Canvas& canvas, SceneNode const& node);

} // namespace scenegraph
} // namespace lambdaui
