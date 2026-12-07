#include <Lambda/UI/MeasureContext.hpp>

#include <cassert>
#include <cmath>
#include <utility>

#include <Lambda/Graphics/TextSystem.hpp>

namespace lambdaui {

namespace {

thread_local MeasureContext* sCurrentMeasureContext = nullptr;

} // namespace

MeasureContext::MeasureContext(TextSystem& ts, EnvironmentBinding environment)
    : textSystem_(ts)
    , environmentBinding_(std::move(environment)) {}

MeasureContext::~MeasureContext() = default;

TextSystem& MeasureContext::textSystem() { return textSystem_; }

LayoutConstraints const& MeasureContext::constraints() const { return traversal_.frame().constraints; }

LayoutHints const& MeasureContext::hints() const { return traversal_.frame().hints; }

bool MeasureContext::hasAssignedWidth() const noexcept {
  return traversal_.frame().hasAssignedWidth;
}

bool MeasureContext::hasAssignedHeight() const noexcept {
  return traversal_.frame().hasAssignedHeight;
}

void MeasureContext::pushConstraints(LayoutConstraints const& c, LayoutHints hints) {
  auto const& frame = traversal_.frame();
  traversal_.pushFrame(c, std::move(hints), frame.hasAssignedWidth, frame.hasAssignedHeight);
}

void MeasureContext::pushConstraints(LayoutConstraints const& c, LayoutHints hints,
                                     bool hasAssignedWidth, bool hasAssignedHeight) {
  traversal_.pushFrame(c, std::move(hints), hasAssignedWidth, hasAssignedHeight);
}

void MeasureContext::popConstraints() {
  traversal_.popFrame();
}

void MeasureContext::pushChildIndex(bool pushKeySegment) {
  traversal_.pushChildIndex(pushKeySegment);
}

void MeasureContext::pushChildIndexWithLocalId(LocalId localId) {
  traversal_.pushChildIndexWithLocalId(localId);
}

void MeasureContext::popChildIndex() {
  traversal_.popChildIndex();
}

void MeasureContext::setChildIndex(std::size_t index) { traversal_.setChildIndex(index); }

void MeasureContext::pushExplicitChildLocalId(std::optional<LocalId> localId) {
  traversal_.pushExplicitChildLocalId(std::move(localId));
}

void MeasureContext::popExplicitChildLocalId() {
  traversal_.popExplicitChildLocalId();
}

void MeasureContext::advanceChildSlot() { traversal_.advanceChildSlot(); }

ComponentKey MeasureContext::currentElementKey() const { return traversal_.currentElementKey(); }

void MeasureContext::rewindChildKeyIndex() { traversal_.rewindChildKeyIndex(); }

namespace detail {

MeasureContext* currentMeasureContext() noexcept {
  return sCurrentMeasureContext;
}

CurrentMeasureContextScope::CurrentMeasureContextScope(MeasureContext& ctx) noexcept
    : previous_(sCurrentMeasureContext) {
  sCurrentMeasureContext = &ctx;
}

CurrentMeasureContextScope::~CurrentMeasureContextScope() {
  sCurrentMeasureContext = previous_;
}

} // namespace detail

} // namespace lambdaui
