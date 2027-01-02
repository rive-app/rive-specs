#include "rive_cli/player/android_processes.hpp"
#include "rive_cli/player/app_cloud.hpp"
#include "rive_cli/player/app_runtime_extensions.hpp"
#include "rive_cli/player/cursor_control.hpp"
#include "rive_cli/player/live_link.hpp"
#include "rive_cli/player/lane_preview.hpp"
#include "rive_cli/player/scene_view.hpp"
#ifdef RIVE_OPENXR
#include "rive_cli/xr/headset.hpp"
#endif
#include "rive/renderer/cmd/process_scene.hpp"
#include "rive/wasm/aot_artifact.hpp"

#include "evi/app.hpp"
#include "evi/cursor.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_scripting_vm.hpp"
#endif
#ifdef WITH_RIVE_SCRIPTNET
#include "rive/scriptnet/net.hpp"
#endif
#ifdef __ANDROID__
#include "evi/android.hpp"
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(EVI_PLATFORM_ANDROID) && defined(RIVE_AOT_COMPILE_PROCESS) &&      \
    defined(RIVE_PROCESS_SCENE)
#define RIVE_PLAYER_COMPILES_AHEAD
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

using namespace rive;

namespace
{
// Referenced sidecar assets sit beside the .riv they came with.
std::string rivDirectory(const std::string& rivPath)
{
  auto slash = rivPath.find_last_of("/\\");
  if (slash == std::string::npos)
  {
    return ".";
  }
  // A file directly under a root keeps its separator, posix or drive.
  if (slash == 0 || (slash == 2 && rivPath[1] == ':'))
  {
    return rivPath.substr(0, slash + 1);
  }
  return rivPath.substr(0, slash);
}

// The wamrc target this player loads AOT for, empty where there is no wasm
// VM or no runtime executable memory to load one into.
const char* aotTarget()
{
#if defined(EVI_PLATFORM_ANDROID) && defined(WITH_RIVE_SCRIPTING_WASM)
#if defined(__aarch64__)
  return rive::kAotTargetAndroidAarch64;
#elif defined(__arm__)
  return rive::kAotTargetAndroidArm;
#elif defined(__x86_64__)
  return rive::kAotTargetAndroidX64;
#endif
#endif
  return "";
}

#if defined(EVI_PLATFORM_ANDROID) && defined(WITH_RIVE_SCRIPTING_WASM)
// Where pushed AOT artifacts land, emptied at launch so past sessions do not
// pile up; empty when AOT is off.
std::string aotDirectory()
{
  if (*aotTarget() == '\0')
  {
    return "";
  }
  if (const char* dir = getenv("RIVE_WASM_AOT_CACHE"))
  {
    return dir;
  }
  const char* tmp = getenv("TMPDIR");
  std::string dir = std::string(tmp != nullptr ? tmp : "/tmp") + "/rive_aot";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

// Written whole under a temporary name, so a load never reads a partial one.
// Files of modules the build no longer loads go, so edits do not pile up.
void storeArtifacts(const std::string& dir, const rive::cli::LiveBuild& build)
{
  std::error_code ec;
  if (!build.moduleKeys.empty())
  {
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
    {
      std::string name = entry.path().filename().string();
      uint64_t key = strtoull(name.substr(0, 16).c_str(), nullptr, 16);
      if (std::find(build.moduleKeys.begin(), build.moduleKeys.end(), key) ==
          build.moduleKeys.end())
      {
        std::filesystem::remove(entry.path(), ec);
      }
    }
  }
  for (const rive::cli::LiveArtifact& artifact : build.artifacts)
  {
    std::string path = dir + "/" +
                       rive::aotArtifactName(
                           artifact.moduleKey,
                           artifact.hardwareBounds ? ".hw" : "");
    std::string temp = path + ".tmp";
    std::ofstream file(temp, std::ios::binary);
    file.write(
        (const char*)artifact.bytes.data(),
        (std::streamsize)artifact.bytes.size());
    file.close();
    if (file.fail())
    {
      std::filesystem::remove(temp, ec);
      continue;
    }
    std::filesystem::rename(temp, path, ec);
  }
  // Only once one lands: from then on the runtime also dumps every module
  // it finds no artifact for into the directory. Set once, since the link
  // thread reads the environment while resolving its host.
  static bool cacheSet = false;
  if (!cacheSet && !build.artifacts.empty())
  {
    setenv("RIVE_WASM_AOT_CACHE", dir.c_str(), 1);
    cacheSet = true;
  }
}
#else
std::string aotDirectory() { return ""; }
void storeArtifacts(const std::string&, const rive::cli::LiveBuild&) {}
#endif

// The page came from the dev machine, so that is the baker until ?host= says
// otherwise. Everywhere else the loopback default covers desktop and an
// adb-reversed Android.
std::string defaultHost()
{
#ifdef __EMSCRIPTEN__
  // Byte-copied out of JS: the wasm build has DYNAMIC_EXECUTION=0, so the
  // eval-based helpers abort.
  char hostname[256];
  EM_ASM(
      {
        var host = location.hostname;
        var limit = $1 - 1;
        var count = 0;
        for (var i = 0; i < host.length && count < limit; i++)
        {
          var code = host.charCodeAt(i);
          if (code < 128)
          {
            HEAPU8[$0 + count] = code;
            count++;
          }
        }
        HEAPU8[$0 + count] = 0;
      },
      hostname,
      (int)sizeof(hostname));
  if (hostname[0] != '\0')
  {
    return hostname;
  }
#endif
  return "127.0.0.1";
}

const char* platformName()
{
#if defined(EVI_PLATFORM_IOS)
  return "ios";
#elif defined(EVI_PLATFORM_ANDROID)
  return "android";
#elif defined(EVI_PLATFORM_MACOS)
  return "macos";
#elif defined(EVI_PLATFORM_WINDOWS)
  return "windows";
#elif defined(EVI_PLATFORM_LINUX)
  return "linux";
#elif defined(EVI_PLATFORM_WEB)
  return "web";
#else
  return "unknown";
#endif
}
} // namespace

// Ships every scene message home so the terminal running `rive --serve` is
// still the one place you read console output, wherever the scene is drawing.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
// Runtime diagnostics go straight to stderr, which on a phone only its
// device log shows; tee each line home as well.
// The tee outlives each client, since Android recreates the app with its
// surface.
std::mutex s_stderrMutex;
rive::cli::LiveLinkClient* s_stderrClient = nullptr;
bool s_stderrTeed = false;

void teeStderr(rive::cli::LiveLinkClient* client)
{
  {
    std::lock_guard<std::mutex> lock(s_stderrMutex);
    s_stderrClient = client;
    if (s_stderrTeed || client == nullptr)
    {
      return;
    }
    s_stderrTeed = true;
  }
  int fds[2];
  if (pipe(fds) != 0)
  {
    return;
  }
  int original = dup(STDERR_FILENO);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);
  setvbuf(stderr, nullptr, _IOLBF, 0);
  std::thread([reader = fds[0], original]() {
    std::string line;
    char chunk[512];
    ssize_t size;
    while ((size = read(reader, chunk, sizeof(chunk))) > 0)
    {
      if (write(original, chunk, (size_t)size) < 0)
      {
        // The device log is gone; the link still gets the lines.
      }
      for (ssize_t i = 0; i < size; i++)
      {
        // A line without an end still goes home in pieces.
        if (chunk[i] != '\n' && line.size() < 4096)
        {
          line += chunk[i];
          continue;
        }
        std::lock_guard<std::mutex> lock(s_stderrMutex);
        if (s_stderrClient != nullptr)
        {
          s_stderrClient->sendLog(rive::cli::LinkSeverity::system, line);
        }
        line.clear();
        if (chunk[i] != '\n')
        {
          line += chunk[i];
        }
      }
    }
  }).detach();
}
#else
void teeStderr(rive::cli::LiveLinkClient*) {}
#endif

class LinkLogSink : public rive::cli::LogSink
{
public:
  // Waits out a line in flight, as a stalled VM's lane lines arrive from
  // another thread.
  void setClient(rive::cli::LiveLinkClient* client)
  {
    std::lock_guard<std::mutex> lock(m_clientMutex);
    m_client = client;
  }

  void appendSystem(const std::string& message) override
  {
    emit(rive::cli::LinkSeverity::system, message);
  }

  void appendConsole(
      const std::string& script,
      uint32_t line,
      const std::string& message,
      bool isError) override
  {
    emit(
        isError ? rive::cli::LinkSeverity::error
                : rive::cli::LinkSeverity::console,
        script + ":" + std::to_string(line) + " " + message);
  }

private:
  void emit(rive::cli::LinkSeverity severity, const std::string& text)
  {
    printf("%s\n", text.c_str());
    fflush(stdout);
    std::lock_guard<std::mutex> lock(m_clientMutex);
    if (m_client != nullptr)
    {
      m_client->sendLog(severity, text);
    }
  }

  std::mutex m_clientMutex;
  rive::cli::LiveLinkClient* m_client = nullptr;
};

#ifdef EVI_PLATFORM_ANDROID
// A sandboxed process, which Android starts in place of a program.
extern "C" void evi_android_process_main(const char* role, int socket)
{
#ifdef RIVE_PROCESS_SCENE
  if (strcmp(role, "scene") == 0)
  {
    rive::cli::takeSceneSound(socket);
    rive::cli::runPreviewChild(socket);
  }
#endif
#ifdef RIVE_AOT_COMPILE_PROCESS
  if (strcmp(role, "compile") == 0)
  {
    rive::cli::serveCompileProcess(socket);
  }
#endif
}
#endif

// The device half of the rive-cli loop: draws whatever the host baker's
// newest build is, and reconnects on its own when the host or the app comes
// and goes.
class RivePlayer : public evi::App
{
public:
  bool onArgs(Span<const char*> args) override
  {
    bool linkRequested = false;
    for (size_t i = 0; i < args.size(); i++)
    {
      const char* arg = args[i];
      if (strncmp(arg, "--host=", 7) == 0)
      {
        m_host = arg + 7;
        linkRequested = true;
      }
      else if (strncmp(arg, "--port=", 7) == 0)
      {
        m_port = (uint16_t)atoi(arg + 7);
        linkRequested = true;
      }
      else if (strncmp(arg, "--riv=", 6) == 0)
      {
        m_rivPath = arg + 6;
      }
      else if (strncmp(arg, "--artboard=", 11) == 0)
      {
        m_artboard = arg + 11;
      }
      else if (strcmp(arg, "--scene-process") == 0)
      {
        m_sceneProcess = true;
      }
      else if (strcmp(arg, "--device-compile") == 0)
      {
        m_deviceCompile = true;
      }
      else if (strncmp(arg, "--cursor-property=", 18) == 0)
      {
        m_cursorProperty = arg + 18;
      }
      else if (strcmp(arg, "--inline") == 0)
      {
        m_inlineReplay = true;
      }
      else if (strcmp(arg, "--no-link") == 0)
      {
        m_link = false;
      }
      else if (strcmp(arg, "--fullscreen") == 0)
      {
        m_fullscreen = true;
      }
      else if (strcmp(arg, "--help") == 0)
      {
        printf(
            "rive_player flags:\n"
            "  --host=<addr>      baker running `rive --serve` "
            "(default 127.0.0.1)\n"
            "  --port=<n>         link port (default %u)\n"
            "  --riv=<path>       bundled .riv to show before the "
            "first push\n"
            "  --artboard=<name>  artboard to show on launch\n"
            "  --cursor-property=<path>\n"
            "                     view model property the bundled "
            ".riv writes cursor names into (a pushed build "
            "brings its own from rive.yaml)\n"
            "  --inline           deferred, but replayed on the "
            "recording thread (the browser's mode)\n"
            "  --no-link          bundled .riv only, no host "
            "(the default with --riv and no --host or --port)\n"
            "  --fullscreen       open fullscreen with the pointer "
            "hidden (a cursor property still shows one)\n"
            "  --scene-process    play the scene in a process of its own, "
            "where the player is built for that (on Android it reads no "
            "sidecar assets there)\n"
            "  --device-compile   compile scripts on an Android device, "
            "with a player that ships the compiler\n",
            rive::cli::kLiveLinkDefaultPort);
        return false;
      }
    }
    // A bundled .riv launched on its own is a standalone app, not a
    // preview waiting on a host.
    if (!linkRequested && !m_rivPath.empty())
    {
      m_link = false;
    }
    return true;
  }

  bool wantsFullscreen() const override { return m_fullscreen; }

  void onCreate(evi::GraphicsContext* gc, evi::Window* window) override
  {
    App::onCreate(gc, window);
#ifdef RIVE_OPENXR
    rive::cli::beginHeadset(gc);
#endif
    // Before any script VM starts, which the first load does.
    rive::cli::startAppRuntimeExtensions(m_log);
#if defined(EVI_PLATFORM_ANDROID) && defined(RIVE_AOT_COMPILE_PROCESS)
    if (m_deviceCompile)
    {
      rive::cli::compileOnDevice();
    }
#endif
    m_scene = std::make_unique<rive::cli::SceneView>(m_log, m_inlineReplay);
    m_scene->onCreate(gc, window);
#if defined(EVI_PLATFORM_ANDROID) && defined(RIVE_PROCESS_SCENE)
    rive::cli::offerSceneProcesses();
    if (m_sceneProcess)
    {
      m_scene->setIsolated(true);
    }
#endif
    // The scene says what it wants; the controller decides whether that
    // is what the pointer shows (only while it is in this window).
    m_scene->setCursorCallback([this, window](evi::CursorShape shape) {
      requestCursor(window, shape);
    });
    requestCursor(window, m_scene->requestedCursor());
    m_scene->setCursorProperty(m_cursorProperty);

    if (!m_rivPath.empty())
    {
#ifdef WITH_RIVE_SCRIPTING_WASM
      if (!m_link && hasMarker(rive::cli::kDangerouslyFastMarker))
      {
        ScriptingLimits limits = ScriptingLimits::get();
        limits.mainCallBudgetMs = 0;
        ScriptingLimits::set(limits);
      }
#endif
      std::ifstream file(m_rivPath, std::ios::binary | std::ios::ate);
      if (file)
      {
        std::vector<uint8_t> bytes((size_t)file.tellg());
        file.seekg(0);
        file.read((char*)bytes.data(), (std::streamsize)bytes.size());
        uint64_t cloudEndpoint = 0;
#ifdef WITH_RIVE_SCRIPTNET
        if (!m_link)
        {
          bool allowNet = hasMarker(rive::cli::kAllowNetMarker);
#if defined(EVI_PLATFORM_ANDROID) || defined(EVI_PLATFORM_IOS)
          if (!m_sceneProcess && gc && !bytes.empty())
          {
            cloudEndpoint = rive::cli::appCloudEndpoint(m_rivPath);
          }
#endif
          if (allowNet || cloudEndpoint)
          {
#ifdef EVI_PLATFORM_ANDROID
            rive::scriptnet::setJavaVM(evi::android::activity()->vm);
#endif
            rive::scriptnet::setGeneralFetchEnabled(allowNet);
            rive::scriptnet::setProvider(
                rive::scriptnet::makePlatformProvider());
          }
        }
#endif
        loadCompiled(bytes, [this, bytes, cloudEndpoint] {
          m_loaded = m_scene->load(
              bytes,
              rivDirectory(m_rivPath),
              m_artboard,
              nullptr,
              cloudEndpoint,
              m_link ? 0 : rive::cli::appRuntimeExtensionGrants(m_rivPath));
          if (m_loaded)
          {
            m_artboard.clear();
          }
        });
      }
      else
      {
        m_log.appendSystem("could not open " + m_rivPath);
      }
    }

    if (m_link)
    {
      // Artifacts are native code, so only a host over our own
      // loopback, as adb reverse gives, is trusted to send them.
      bool trustsNativeCode = m_host == "127.0.0.1" || m_host == "localhost";
      m_aotDirectory = trustsNativeCode ? aotDirectory() : "";
      m_client = std::make_unique<rive::cli::LiveLinkClient>(
          m_host,
          m_port,
          platformName(),
          trustsNativeCode ? aotTarget() : "");
      m_log.setClient(m_client.get());
      teeStderr(m_client.get());
      m_log.appendSystem("linking to " + m_host + ":" + std::to_string(m_port));
    }
  }

  void onDestroy() override
  {
    m_log.setClient(nullptr);
    teeStderr(nullptr);
    m_client.reset();
#ifdef RIVE_PLAYER_COMPILES_AHEAD
    m_compile.reset();
#endif
    m_scene.reset();
#ifdef RIVE_OPENXR
    rive::cli::endHeadset();
#endif
  }

  bool appDrivesFrames() const override
  {
    return m_scene != nullptr && m_scene->drivesFrames();
  }

  void onDraw(evi::Window* window, evi::Frame* frame, double elapsed) override
  {
#ifdef RIVE_OPENXR
    // The headset's runtime paces the frame.
    rive::cli::HeadsetFrame headsetFrame;
    // Nothing advances or draws while the headset shows no frame, but the
    // scripts still hear that it stopped showing.
    if (headsetFrame.hidden())
    {
      m_scene->sessionChanged();
      return;
    }
#endif
    if (m_client != nullptr)
    {
      if (auto build = m_client->takeBuild())
      {
        if (!m_aotDirectory.empty())
        {
          storeArtifacts(m_aotDirectory, *build);
        }
        loadCompiled(build->riv, [this, build] { showBuild(*build); });
      }
    }
#ifdef RIVE_PLAYER_COMPILES_AHEAD
    if (m_compile != nullptr && m_compile->done())
    {
      m_compile.reset();
      std::exchange(m_load, nullptr)();
    }
    else if (m_compile != nullptr && !m_loaded)
    {
      // An empty frame is never shown, so nothing else paces it.
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
#endif
    m_scene->drainConsole();
    m_scene->draw(window, frame, elapsed);
  }

  void onPointerDown(evi::Window* window, const evi::PointerEvent& event)
      override
  {
    m_cursor.pointerMoved(window);
    m_scene->pointerDown(window, event);
  }
  void onPointerMove(evi::Window* window, const evi::PointerEvent& event)
      override
  {
    m_cursor.pointerMoved(window);
    m_scene->pointerMove(window, event);
  }
  void onPointerUp(evi::Window* window, const evi::PointerEvent& event) override
  {
    m_scene->pointerUp(window, event);
  }
  void onPointerExit(evi::Window* window) override
  {
    m_cursor.pointerExited(window);
    m_scene->pointerExit(window);
  }
  void onScroll(evi::Window* window, const evi::PointerEvent& event) override
  {
    m_scene->scroll(window, event);
  }
  void onWindowFocus(evi::Window* window, bool focused) override
  {
    m_cursor.windowFocus(window, focused);
  }
  void onWindowDestroyed(evi::Window* window) override
  {
    m_cursor.windowDestroyed(window);
  }
  void onKeyDown(evi::Window*, const evi::KeyboardEvent& event) override
  {
    m_scene->keyDown(event);
  }
  void onKeyUp(evi::Window*, const evi::KeyboardEvent& event) override
  {
    m_scene->keyUp(event);
  }
  void onTextInput(evi::Window*, const char* utf8) override
  {
    m_scene->textInput(utf8);
  }
  void onGamepadConnected(evi::Window*, const evi::GamepadInfo& info) override
  {
    m_scene->gamepadConnected(info);
  }
  void onGamepadDisconnected(evi::Window*, int32_t deviceId) override
  {
    m_scene->gamepadDisconnected(deviceId);
  }
  void onGamepadInput(evi::Window*, const evi::GamepadInputEvent& event)
      override
  {
    m_scene->gamepadInput(event);
  }

  // Dropping a .riv on the window is the no-network path.
  void onFileDrop(evi::Window*, const evi::FileDropEvent& event) override
  {
    std::ifstream file(event.filename, std::ios::binary | std::ios::ate);
    if (!file)
    {
      return;
    }
    std::vector<uint8_t> bytes((size_t)file.tellg());
    file.seekg(0);
    file.read((char*)bytes.data(), (std::streamsize)bytes.size());
    m_scene->load(bytes, rivDirectory(event.filename), "");
  }

private:
  // A fullscreen game wants no arrow, so a scene asking for nothing hides
  // the pointer.
  void requestCursor(evi::Window* window, evi::CursorShape shape)
  {
    if (m_fullscreen && shape == evi::CursorShape::arrow)
    {
      shape = evi::CursorShape::hidden;
    }
    m_cursor.request(window, shape);
  }

  bool hasMarker(const char* name) const
  {
    return std::ifstream(rivDirectory(m_rivPath) + "/" + name).good();
  }

  // Loads at once, or when a sandboxed scene's scripts are compiled, as it
  // holds up drawing until it is playing.
  void loadCompiled(const std::vector<uint8_t>& riv, std::function<void()> load)
  {
#ifdef RIVE_PLAYER_COMPILES_AHEAD
    if (m_deviceCompile && m_sceneProcess)
    {
      m_compile.reset();
      m_load = std::move(load);
      m_compile = std::make_unique<rive::cli::ScriptCompile>(riv);
      return;
    }
#endif
    load();
  }

  void showBuild(const rive::cli::LiveBuild& build)
  {
#ifdef WITH_RIVE_SCRIPTING_WASM
    // The limits the host played this build under.
    static const uint32_t metered = ScriptingLimits::get().mainCallBudgetMs;
    ScriptingLimits limits = ScriptingLimits::get();
    limits.mainCallBudgetMs = build.unmetered ? 0 : metered;
    ScriptingLimits::set(limits);
#endif
    // The project's main artboard only decides the first scene;
    // after that a rebuild keeps whatever is showing.
    std::string prefer = m_artboard;
    if (prefer.empty() && !m_loaded)
    {
      prefer = build.artboard;
    }
    // The build's cursor property lands with it, so a rejected
    // build leaves the old scene's alone.
    if (m_scene->load(build.riv, "", prefer, &build.cursorProperty))
    {
      // Served builds carry the watermark: play it once per launch.
      if (auto* artboard = m_scene->artboard();
          artboard != nullptr && artboard->watermark() != nullptr)
      {
        if (m_servedSplashShown)
        {
          artboard->watermark(nullptr);
        }
        m_servedSplashShown = true;
      }
      m_loaded = true;
      m_artboard.clear();
    }
  }

  std::string m_host = defaultHost();
  std::string m_aotDirectory;
  bool m_sceneProcess = false;
  bool m_deviceCompile = false;
  uint16_t m_port = rive::cli::kLiveLinkDefaultPort;
  std::string m_rivPath;
  std::string m_artboard;
  std::string m_cursorProperty;
  bool m_inlineReplay = false;
  bool m_link = true;
  bool m_fullscreen = false;
  bool m_loaded = false;
  bool m_servedSplashShown = false;

  LinkLogSink m_log;
  rive::cli::CursorController m_cursor{evi::setCursor};
  std::unique_ptr<rive::cli::LiveLinkClient> m_client;
  std::unique_ptr<rive::cli::SceneView> m_scene;
#ifdef RIVE_PLAYER_COMPILES_AHEAD
  std::function<void()> m_load;
  std::unique_ptr<rive::cli::ScriptCompile> m_compile;
#endif
};

EVI_APP(RivePlayer);
