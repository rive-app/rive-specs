/*
 * Copyright 2026 Rive
 */

// A Specs package is a shared library the system loads and calls through
// these two functions, with no window and no activity.
#ifdef EVI_PLATFORM_SPECS

#include "rive_cli/xr/headset.hpp"
#include "rive/xr/openxr_session.hpp"

// clang-format off: the Vulkan types have to come before what names them.
#include <vulkan/vulkan.h>
#include "backend/vulkan/graphics_context_vulkan.h"
// clang-format on
#include "evi/app.hpp"
#include "evi/main_thread.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

extern bool loadResourcesSync(evi::App* app);

namespace
{
std::atomic<bool> g_stop{false};
std::atomic<bool> g_finished{false};
// Never destroyed, so a process that exits without stop_xr does not abort.
std::thread* g_thread = nullptr;

void say(const char* what)
{
  printf("rive-xr: %s\n", what);
  fflush(stdout);
}

// Where the package's files are: beside the library.
std::string packageFolder()
{
  Dl_info info;
  std::string path = dladdr((void*)&packageFolder, &info) != 0 ? info.dli_fname
                                                               : "";
  return path.substr(0, path.find_last_of('/') + 1);
}

// The file ships in the package, unless RIVE_XR_FILE names another.
std::string filePath()
{
  if (const char* named = getenv("RIVE_XR_FILE"))
  {
    return named;
  }
  return packageFolder() + "rive_xr.riv";
}

void show()
{
  using rive::OpenXRSession;
  // A package made for measuring the compositor's plain image path.
  if (access((packageFolder() + "unorm").c_str(), F_OK) == 0)
  {
    setenv("RIVE_XR_PLAIN_SWAPCHAINS", "1", 0);
  }
  evi::VulkanContextOptions options;
  if (!rive::cli::connectHeadset(nullptr, &options))
  {
    say("no OpenXR runtime");
    return;
  }
  auto gc = evi::VulkanGraphicsContext::Make(options);
  // The panel's surface, sized as a screen.
  evi::OffscreenWindowDesc desc;
  desc.width = 1280;
  desc.height = 720;
  desc.readback = false;
  auto window = gc != nullptr ? gc->createOffscreenWindow(desc) : nullptr;
  if (window == nullptr)
  {
    say("no Vulkan context for the headset");
    return;
  }

  // A package may ship its scripts compiled, as .aot files beside the .riv.
  setenv("RIVE_WASM_AOT_CACHE", packageFolder().c_str(), 0);
  auto app = evi_make_app();
  const std::string riv = "--riv=" + filePath();
  std::vector<const char*> args = {riv.c_str()};
  // The glasses do not yet show frames drawn on a second thread, so a
  // package has to ask for one.
  if (access((packageFolder() + "threaded").c_str(), F_OK) != 0)
  {
    args.push_back("--inline");
  }
  if (!app->onArgs(rive::Span<const char*>(args.data(), args.size())) ||
      !loadResourcesSync(app.get()))
  {
    say("the app did not start");
    return;
  }
  app->onCreate(gc.get(), window.get());

  auto last = std::chrono::steady_clock::now();
  while (!g_stop.load() && !OpenXRSession::get()->exitRequested())
  {
    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - last).count();
    last = now;
    evi::runMainThreadTasks();
    if (app->appDrivesFrames())
    {
      app->onDraw(window.get(), nullptr, elapsed);
    }
    else if (auto* frame = window->beginFrame())
    {
      app->onDraw(window.get(), frame, elapsed);
      window->endFrame(frame);
    }
  }
  app->onDestroy();
  say("stopped");
}

void run()
{
  show();
  g_finished.store(true);
}

void join()
{
  g_stop.store(true);
  g_thread->join();
  delete g_thread;
  g_thread = nullptr;
  // The runtime crashes the process when the thread that ran the session
  // destroys the instance, so this thread does.
  rive::OpenXRSession::disconnect();
}
} // namespace

extern "C"
{
  __attribute__((visibility("default"))) bool start_xr(void)
  {
    // One that ended on its own, as when the wearer quit, starts again.
    if (g_thread != nullptr && g_finished.load())
    {
      join();
    }
    if (g_thread == nullptr)
    {
      g_stop.store(false);
      g_finished.store(false);
      g_thread = new std::thread(run);
    }
    return true;
  }

  __attribute__((visibility("default"))) void stop_xr(void)
  {
    if (g_thread != nullptr)
    {
      join();
    }
  }
}

#endif
