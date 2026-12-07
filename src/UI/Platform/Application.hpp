#pragma once

#include <Lambda/Reactive/SmallFn.hpp>

#include <Lambda/Graphics/TextSystem.hpp>
#include <Lambda/UI/MenuItem.hpp>
#include <Lambda/UI/Input.hpp>
#include <Lambda/UI/Shortcut.hpp>
#include <Lambda/UI/Clipboard.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>

namespace lambdaui::platform {

class GpuSurfaceProvider;

using MenuActionDispatcher = Reactive::SmallFn<bool(std::string const&)>;

class Application {
public:
  virtual ~Application() = default;

  virtual void initialize() = 0;
  virtual void setApplicationName(std::string name) = 0;
  virtual std::string applicationName() const = 0;
  virtual void setMenuBar(MenuBar const& menu, MenuActionDispatcher dispatcher) = 0;
  virtual void setTerminateHandler(Reactive::SmallFn<void()> handler) = 0;
  virtual void requestTerminate() = 0;
  virtual std::unordered_set<Shortcut, ShortcutHash> menuClaimedShortcuts() const = 0;
  virtual void revalidateMenuItems(Reactive::SmallFn<bool(std::string const&)> isEnabled) = 0;
  virtual std::string userDataDir() const = 0;
  virtual std::string cacheDir() const = 0;
  virtual std::unique_ptr<TextSystem> createTextSystem() = 0;
  virtual std::unique_ptr<Clipboard> createClipboard() { return nullptr; }
  virtual GpuSurfaceProvider* gpuSurfaceProvider() { return nullptr; }
  virtual void onExecBegin() {}
  virtual void runLoopIteration(std::function<void()> const& step) { step(); }
  virtual void waitWhenNoWindows(int timeoutMs) {
    std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 10));
  }
};

std::unique_ptr<Application> createApplication();

} // namespace lambdaui::platform
