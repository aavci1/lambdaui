#include <Lambda/UI/Detail/LayoutDebugDump.hpp>

#include <Lambda/Debug/DebugFlags.hpp>
#include <Lambda/SceneGraph/SceneGraph.hpp>
#include <Lambda/SceneGraph/TextNode.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace lambdaui {

namespace {

thread_local std::size_t gMeasureCount = 0;
thread_local scenegraph::SceneGraph const* gAttachedSceneGraph = nullptr;

void printIndent(int depth) {
  for (int i = 0; i < depth; ++i) {
    std::fputs("  ", stderr);
  }
}

void dumpSceneNode(scenegraph::SceneNode const& node, int depth) {
  std::string extra;
  if (node.kind() == scenegraph::SceneNodeKind::Text) {
    auto const& textNode = static_cast<scenegraph::TextNode const&>(node);
    if (textNode.layout()) {
      extra = " textLayout";
      if (textNode.layout()->measuredSize.width > 0.f || textNode.layout()->measuredSize.height > 0.f) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), " layout=(%.1f, %.1f)",
                      static_cast<double>(textNode.layout()->measuredSize.width),
                      static_cast<double>(textNode.layout()->measuredSize.height));
        extra += buffer;
      }
    }
  }
  printIndent(depth);
  std::fprintf(stderr,
               "[lambda:layout] node kind=%.*s pos=(%.1f, %.1f) bounds=(%.1f, %.1f, %.1f, %.1f)%s%s\n",
               static_cast<int>(scenegraph::sceneNodeKindName(node.kind()).size()),
               scenegraph::sceneNodeKindName(node.kind()).data(),
               static_cast<double>(node.position().x), static_cast<double>(node.position().y),
               static_cast<double>(node.bounds().x), static_cast<double>(node.bounds().y),
               static_cast<double>(node.bounds().width), static_cast<double>(node.bounds().height),
               node.interaction() ? " interactive" : "",
               extra.c_str());
  for (std::unique_ptr<scenegraph::SceneNode> const& child : node.children()) {
    dumpSceneNode(*child, depth + 1);
  }
}

} // namespace

bool layoutDebugEnabled() {
  return debug::layoutEnabled();
}

void layoutDebugBeginPass() {
  if (!layoutDebugEnabled()) {
    return;
  }
  gMeasureCount = 0;
  std::fprintf(stderr, "[lambda:layout] --- rebuild ---\n");
}

void layoutDebugEndPass() {
  if (!layoutDebugEnabled()) {
    return;
  }
  std::fprintf(stderr, "[lambda:layout] --- end ---\n");
}

namespace detail {

void layoutDebugRecordMeasureSlow(LayoutConstraints const&, Size) {
  ++gMeasureCount;
}

} // namespace detail

void layoutDebugDumpRetained(scenegraph::SceneGraph const& graph) {
  if (!layoutDebugEnabled()) {
    return;
  }

  std::fprintf(stderr, "[lambda:layout] scene graph:\n");
  dumpSceneNode(graph.root(), 0);
  std::fprintf(stderr, "[lambda:layout] measure calls=%zu\n", gMeasureCount);
}

void layoutDebugAttachSceneGraph(scenegraph::SceneGraph const* graph) {
  gAttachedSceneGraph = graph;
}

void layoutDebugDumpAttached(char const* reason) {
  if (!layoutDebugEnabled() || !gAttachedSceneGraph) {
    return;
  }
  layoutDebugBeginPass();
  if (reason && *reason) {
    std::fprintf(stderr, "[lambda:layout] reason=%s\n", reason);
  }
  layoutDebugDumpRetained(*gAttachedSceneGraph);
  layoutDebugEndPass();
}

} // namespace lambdaui
