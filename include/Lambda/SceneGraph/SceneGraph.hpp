#pragma once

/// \file Lambda/SceneGraph/SceneGraph.hpp
///
/// Pure scene-graph container. Owns a single root node.

#include <memory>

namespace lambdaui::scenegraph {

class SceneNode;

class SceneGraph {
  public:
    SceneGraph();
    ~SceneGraph();
    explicit SceneGraph(std::unique_ptr<SceneNode> root);

    SceneGraph(SceneGraph const &) = delete;
    SceneGraph &operator=(SceneGraph const &) = delete;
    SceneGraph(SceneGraph &&) = delete;
    SceneGraph &operator=(SceneGraph &&) = delete;

    SceneNode &root() noexcept;
    SceneNode const &root() const noexcept;

    void setRoot(std::unique_ptr<SceneNode> root);
    std::unique_ptr<SceneNode> releaseRoot();
    void invalidateRenderCaches();

  private:
    std::unique_ptr<SceneNode> root_;
};

} // namespace lambdaui::scenegraph
