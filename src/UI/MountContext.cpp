#include <Lambda/UI/MountContext.hpp>

#include <memory>
#include <utility>

namespace lambdaui {

namespace {
thread_local MountContext* sCurrentMountContext = nullptr;
} // namespace

MountContext::MountContext(Reactive::Scope& owner,
                           TextSystem& textSystem, MeasureContext& measureContext,
                           LayoutConstraints constraints, LayoutHints hints,
                           Reactive::SmallFn<void()> requestRedraw,
                           EnvironmentBinding environmentBinding,
                           bool hasAssignedWidth,
                           bool hasAssignedHeight)
    : owner_(&owner)
    , environmentBinding_(std::move(environmentBinding))
    , textSystem_(textSystem)
    , measureContext_(measureContext)
    , constraints_(constraints)
    , hints_(hints)
    , hasAssignedWidth_(hasAssignedWidth)
    , hasAssignedHeight_(hasAssignedHeight)
    , requestRedraw_(std::move(requestRedraw)) {}

MountContext::MountContext(std::shared_ptr<Reactive::Scope> owner,
                           TextSystem& textSystem, MeasureContext& measureContext,
                           LayoutConstraints constraints, LayoutHints hints,
                           Reactive::SmallFn<void()> requestRedraw,
                           EnvironmentBinding environmentBinding,
                           bool hasAssignedWidth,
                           bool hasAssignedHeight)
    : ownedOwner_(std::move(owner))
    , owner_(ownedOwner_.get())
    , environmentBinding_(std::move(environmentBinding))
    , textSystem_(textSystem)
    , measureContext_(measureContext)
    , constraints_(constraints)
    , hints_(hints)
    , hasAssignedWidth_(hasAssignedWidth)
    , hasAssignedHeight_(hasAssignedHeight)
    , requestRedraw_(std::move(requestRedraw)) {}

MountContext MountContext::childWithSharedScope(LayoutConstraints constraints,
                                                LayoutHints hints) const {
  return MountContext{owner(), textSystem_, measureContext_, constraints,
                      hints, requestRedraw_, environmentBinding_,
                      hasAssignedWidth_, hasAssignedHeight_};
}

MountContext MountContext::childWithSharedScope(LayoutConstraints constraints,
                                                LayoutHints hints,
                                                bool hasAssignedWidth,
                                                bool hasAssignedHeight) const {
  return MountContext{owner(), textSystem_, measureContext_, constraints,
                      hints, requestRedraw_, environmentBinding_,
                      hasAssignedWidth, hasAssignedHeight};
}

MountContext MountContext::childWithOwnScope(LayoutConstraints constraints,
                                             LayoutHints hints) const {
  auto childScope = std::make_shared<Reactive::Scope>();
  owner().onCleanup([childScope] {
    childScope->dispose();
  });
  return MountContext{std::move(childScope), textSystem_, measureContext_, constraints,
                      hints, requestRedraw_, environmentBinding_,
                      hasAssignedWidth_, hasAssignedHeight_};
}

MountContext MountContext::childWithEnvironment(EnvironmentBinding environment,
                                                LayoutConstraints constraints,
                                                LayoutHints hints) const {
  return MountContext{owner(), textSystem_, measureContext_, constraints,
                      hints, requestRedraw_, std::move(environment),
                      hasAssignedWidth_, hasAssignedHeight_};
}

void MountContext::requestRedraw() const {
  if (requestRedraw_) {
    requestRedraw_();
  }
}

namespace detail {

MountContext* currentMountContext() noexcept {
  return sCurrentMountContext;
}

CurrentMountContextScope::CurrentMountContextScope(MountContext& ctx) noexcept
    : previous_(sCurrentMountContext) {
  sCurrentMountContext = &ctx;
}

CurrentMountContextScope::~CurrentMountContextScope() {
  sCurrentMountContext = previous_;
}

} // namespace detail
} // namespace lambdaui
