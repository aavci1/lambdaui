#pragma once

/// \file Lambda/UI/InteractionData.hpp
///
/// Concrete UI interaction payload attached to scene-graph nodes.

#include <Lambda/Reactive/Signal.hpp>
#include <Lambda/SceneGraph/Interaction.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/Detail/ElementModifiers.hpp>

#include <vector>

namespace lambdaui {

struct InteractionData : public scenegraph::Interaction, public InteractionSpec {
  ComponentKey stableTargetKey_{};
  std::vector<Reactive::Signal<bool>> hoverSignals;
  std::vector<Reactive::Signal<bool>> pressSignals;
  std::vector<Reactive::Signal<bool>> focusSignals;
  std::vector<Reactive::Signal<bool>> keyboardFocusSignals;

  [[nodiscard]] ComponentKey const& stableTargetKey() const noexcept override {
    return stableTargetKey_;
  }

  [[nodiscard]] bool focusable() const override {
    return focusable_.evaluate();
  }
};

inline InteractionData const* interactionData(scenegraph::SceneNode const& node) noexcept {
  return static_cast<InteractionData const*>(node.interaction());
}

inline InteractionData* interactionData(scenegraph::SceneNode& node) noexcept {
  return static_cast<InteractionData*>(node.interaction());
}

inline InteractionData const& interactionData(scenegraph::Interaction const& interaction) noexcept {
  return static_cast<InteractionData const&>(interaction);
}

inline InteractionData& interactionData(scenegraph::Interaction& interaction) noexcept {
  return static_cast<InteractionData&>(interaction);
}

} // namespace lambdaui
