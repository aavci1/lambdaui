#include <Lambda/UI/Detail/TraversalContext.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>

namespace lambdaui::detail {

TraversalContext::TraversalContext() {
  frames_.push_back(Frame{});
  keyStack_.reserve(16);
  explicitChildLocalIdStack_.reserve(4);
  savedChildIndices_.reserve(16);
  pushedChildIndexKeyStack_.reserve(16);
}

TraversalContext::Frame const& TraversalContext::frame() const {
  return frames_.back();
}

void TraversalContext::pushFrame(LayoutConstraints const& constraints, LayoutHints hints,
                                 bool hasAssignedWidth, bool hasAssignedHeight) {
#ifndef NDEBUG
  assert(std::isfinite(constraints.minWidth) && std::isfinite(constraints.minHeight));
  assert(constraints.minWidth <= constraints.maxWidth);
  assert(constraints.minHeight <= constraints.maxHeight);
#endif
  frames_.push_back(Frame{
      .constraints = constraints,
      .hints = hints,
      .hasAssignedWidth = hasAssignedWidth,
      .hasAssignedHeight = hasAssignedHeight,
  });
}

void TraversalContext::popFrame() {
  if (frames_.size() > 1) {
    frames_.pop_back();
  }
}

void TraversalContext::pushChildIndex(bool pushKeySegment) {
  if (pushKeySegment) {
    LocalId const localId = LocalId::fromIndex(nextChildIndex_);
    keyStack_.push_back(localId);
    keyPrefix_.push_back(localId);
  }
  savedChildIndices_.push_back(nextChildIndex_);
  pushedChildIndexKeyStack_.push_back(pushKeySegment);
  nextChildIndex_ = 0;
}

void TraversalContext::pushChildIndexWithLocalId(LocalId localId) {
  keyStack_.push_back(localId);
  keyPrefix_.push_back(localId);
  savedChildIndices_.push_back(nextChildIndex_);
  pushedChildIndexKeyStack_.push_back(true);
  nextChildIndex_ = 0;
}

void TraversalContext::popChildIndex() {
  assert(!pushedChildIndexKeyStack_.empty());
  if (pushedChildIndexKeyStack_.back()) {
    keyStack_.pop_back();
    keyPrefix_.pop_back();
  }
  pushedChildIndexKeyStack_.pop_back();
  nextChildIndex_ = savedChildIndices_.back();
  savedChildIndices_.pop_back();
}

void TraversalContext::setChildIndex(std::size_t index) {
  nextChildIndex_ = index;
}

void TraversalContext::pushExplicitChildLocalId(std::optional<LocalId> localId) {
  explicitChildLocalIdStack_.push_back(std::move(localId));
}

void TraversalContext::popExplicitChildLocalId() {
#ifndef NDEBUG
  assert(!explicitChildLocalIdStack_.empty());
#endif
  explicitChildLocalIdStack_.pop_back();
}

LocalId TraversalContext::currentChildLocalId() const {
  if (!explicitChildLocalIdStack_.empty() && explicitChildLocalIdStack_.back().has_value()) {
    return *explicitChildLocalIdStack_.back();
  }
  return LocalId::fromIndex(nextChildIndex_);
}

void TraversalContext::advanceChildSlot() {
  ++nextChildIndex_;
}

ComponentKey TraversalContext::currentElementKey() const {
  return ComponentKey{keyPrefix_, currentChildLocalId()};
}

LocalId TraversalContext::currentElementLocalId() const {
  return currentChildLocalId();
}

void TraversalContext::rewindChildKeyIndex() {
  nextChildIndex_ = 0;
}

} // namespace lambdaui::detail
