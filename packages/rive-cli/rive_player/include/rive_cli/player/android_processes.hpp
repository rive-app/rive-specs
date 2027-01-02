#pragma once

#ifdef __ANDROID__
#include "rive/renderer/cmd/scene_child.hpp"
#include "rive/span.hpp"
#include "rive/wasm/aot_compile_process.hpp"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

// The sandboxed processes an Android app gives a file's scripts: one for each
// compile, and one for each scene that plays apart from the app. An app that
// builds this declares app.rive.evi.ProcessService in its manifest, and ships
// libwamrc.so to compile with.
namespace rive::cli
{
#ifdef RIVE_PROCESS_SCENE
// Has the runtime start a sandboxed process for a scene that asks for one,
// and plays the scene's sound, which the sandbox has no device for. Such a
// scene then loads in a process or not at all, but for an Android before 10,
// which starts none: there it plays on a thread.
void offerSceneProcesses();
// What that process calls before it runs the scene, for its sound to reach
// the app.
void takeSceneSound(int socket);
#endif

#ifdef RIVE_AOT_COMPILE_PROCESS
// Has the runtime compile scripts on this device, each compile in a process
// that takes the compiler's memory, and its crashes, away with it, or on a
// thread before Android 10. A sandboxed scene is handed its file's compiled
// scripts.
void compileOnDevice();
// That process: what the app's evi_android_process_main runs for the role
// "compile".
void serveCompileProcess(int socket);

// A file's script modules, each one's lane modules after it. None starts.
// False for a file that does not import.
bool scriptModules(
    Span<const uint8_t> riv,
    std::vector<std::vector<uint8_t>>& modules);
// How many of their bytes the cache has no compiled code for.
size_t uncompiledBytes(const std::vector<std::vector<uint8_t>>& modules);
// Compiles the ones the cache lacks, also one that failed before. False when
// one would not compile, or cancel was set, which cancelCompiles on the
// ladder then acts on.
bool compileModules(
    const std::vector<std::vector<uint8_t>>& modules,
    const std::atomic<bool>* cancel = nullptr);

// Compiles a file's scripts on a thread of its own, until done or destroyed.
class ScriptCompile
{
public:
  explicit ScriptCompile(std::vector<uint8_t> riv);
  ~ScriptCompile();

  bool done() const { return m_done.load(); }

private:
  std::atomic<bool> m_cancel{false};
  std::atomic<bool> m_done{false};
  std::thread m_thread;
};
#endif
} // namespace rive::cli
#endif
