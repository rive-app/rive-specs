#include "rive_cli/player/android_processes.hpp"

#ifdef __ANDROID__
#include "rive/assets/script_module_asset.hpp"
#include "rive/audio/audio_ring.hpp"
#include "rive/file.hpp"
#include "rive/renderer/cmd/process_scene.hpp"
#include "rive/wasm/aot_artifact.hpp"
#include "rive/wasm/module_tier_ladder.hpp"
#include "rive/wasm/wasm_lane.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"
#include "utils/no_op_factory.hpp"

#include "evi/android.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace rive::cli
{
#ifdef RIVE_PROCESS_SCENE
namespace
{
// A scene's process, and its sound for as long: a sandbox reaches no audio
// device, so the scene's engine renders into memory the app plays.
struct SceneProcess
{
  std::shared_ptr<evi::android::Process> process;
#ifdef WITH_RIVE_AUDIO
  AudioRing* ring = nullptr;
  std::unique_ptr<AudioRingPlayer> player;

  ~SceneProcess()
  {
    player = nullptr;
    if (ring != nullptr)
    {
      munmap(ring, sizeof(AudioRing));
    }
  }
#endif
};

#ifdef WITH_RIVE_AUDIO
// What the app sends ahead of a scene's messages: the rate to render sound
// at, with the memory to render it into. 0 and none for no sound.
struct SoundOffer
{
  uint32_t rate = 0;
  // Space for the memory's descriptor.
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
  iovec bytes{&rate, sizeof(rate)};
  msghdr message{};

  SoundOffer()
  {
    message.msg_iov = &bytes;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
  }
};

AudioRing* mapRing(int memory)
{
  void* mapped = mmap(
      nullptr,
      sizeof(AudioRing),
      PROT_READ | PROT_WRITE,
      MAP_SHARED,
      memory,
      0);
  return mapped != MAP_FAILED ? static_cast<AudioRing*>(mapped) : nullptr;
}

void offerSound(int socket, SceneProcess& scene)
{
  SoundOffer offer;
  // In Android since 8, past what the build links against.
  auto create = (int (*)(const char*, size_t))dlsym(
      RTLD_DEFAULT,
      "ASharedMemory_create");
  rcp<AudioEngine> engine = AudioEngine::RuntimeEngine();
  int memory = engine != nullptr && create != nullptr
                   ? create("rive_scene_sound", sizeof(AudioRing))
                   : -1;
  if (memory >= 0 && (scene.ring = mapRing(memory)) != nullptr)
  {
    new (scene.ring) AudioRing();
    scene.player = AudioRingPlayer::Make(scene.ring, engine);
  }
  if (scene.player != nullptr)
  {
    offer.rate = engine->sampleRate();
    cmsghdr* header = CMSG_FIRSTHDR(&offer.message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(header), &memory, sizeof(int));
  }
  else
  {
    offer.message.msg_controllen = 0;
  }
  sendmsg(socket, &offer.message, MSG_NOSIGNAL);
  if (memory >= 0)
  {
    close(memory);
  }
}
#endif
} // namespace

void offerSceneProcesses()
{
  // An older Android starts none, and there a scene plays on a thread.
  WasmScriptingVM::requireProcess(evi::android::startsProcesses());
  cmd::ProcessScene::setChildStarter([]() {
    cmd::ProcessScene::StartedChild child;
    auto scene = std::make_shared<SceneProcess>();
    // What the user looks at, so it takes the app's own priority.
    scene->process = evi::android::startProcess("scene", true);
    if (scene->process != nullptr)
    {
      child.socket = scene->process->takeSocket();
#ifdef WITH_RIVE_AUDIO
      offerSound(child.socket, *scene);
#endif
      child.process = scene;
    }
    return child;
  });
}

void takeSceneSound(int socket)
{
#ifdef WITH_RIVE_AUDIO
  SoundOffer offer;
  ssize_t got = recvmsg(socket, &offer.message, MSG_WAITALL);
  cmsghdr* header = CMSG_FIRSTHDR(&offer.message);
  AudioRing* ring = nullptr;
  if (header != nullptr && header->cmsg_level == SOL_SOCKET &&
      header->cmsg_type == SCM_RIGHTS)
  {
    int memory;
    memcpy(&memory, CMSG_DATA(header), sizeof(int));
    ring = mapRing(memory);
    close(memory);
  }
  if (got == sizeof(offer.rate) && offer.rate != 0 && ring != nullptr)
  {
    AudioEngine::SetOutputRing(ring, offer.rate);
    return;
  }
  // Opening a device waits for an audio service the sandbox has none of.
  setenv("RIVE_NO_AUDIO_DEVICE", "1", 1);
#endif
}
#endif

#ifdef RIVE_AOT_COMPILE_PROCESS
void serveCompileProcess(int socket)
{
  // Loaded here alone, so the app itself never maps the compiler.
  void* library = dlopen("libwamrc.so", RTLD_NOW);
  void* compile = library != nullptr ? dlsym(library, "wamrc_compile")
                                     : nullptr;
  if (compile == nullptr)
  {
    fprintf(stderr, "[wasm] this app ships no libwamrc.so\n");
    return;
  }
  serveAotCompile(socket, (WamrcCompile)compile);
}

bool scriptModules(
    Span<const uint8_t> riv,
    std::vector<std::vector<uint8_t>>& modules)
{
  NoOpFactory factory;
  bool starts = WasmScriptingVM::startsModules();
  WasmScriptingVM::startModules(false);
  rcp<File> file = File::import(riv, &factory);
  WasmScriptingVM::startModules(starts);
  if (file == nullptr)
  {
    return false;
  }
  for (const rcp<FileAsset>& asset : file->assets())
  {
    if (!asset->is<ScriptModuleAsset>())
    {
      continue;
    }
    Span<const uint8_t> main = asset->as<ScriptModuleAsset>()->module();
    modules.emplace_back(main.begin(), main.end());
    for (std::vector<uint8_t>& lane : laneModules(main))
    {
      modules.push_back(std::move(lane));
    }
  }
  return true;
}

size_t uncompiledBytes(const std::vector<std::vector<uint8_t>>& modules)
{
  size_t size = 0;
  TierSpecies species = bootTierSpecies();
  for (const std::vector<uint8_t>& module : modules)
  {
    if (ModuleTierLadder::instance()
            .artifactPath(wasmModuleKey(module), species)
            .empty())
    {
      size += module.size();
    }
  }
  return size;
}

// One at a time: each takes a compiler's memory while it runs. Those a
// cancel stopped come back empty.
static std::vector<TierCompile> compile(
    const std::vector<std::vector<uint8_t>>& modules,
    const std::atomic<bool>* cancel)
{
  std::vector<TierCompile> results;
  for (const std::vector<uint8_t>& module : modules)
  {
    if (cancel != nullptr && cancel->load())
    {
      results.emplace_back();
      continue;
    }
    results.push_back(ModuleTierLadder::instance().compileSync(
        wasmModuleKey(module),
        module,
        bootTierSpecies(),
        std::string(),
        cancel));
  }
  return results;
}

bool compileModules(
    const std::vector<std::vector<uint8_t>>& modules,
    const std::atomic<bool>* cancel)
{
  for (const std::vector<uint8_t>& module : modules)
  {
    ModuleTierLadder::instance().forgetFailure(
        wasmModuleKey(module),
        bootTierSpecies());
  }
  for (const TierCompile& result : compile(modules, cancel))
  {
    if (result.path.empty())
    {
      return false;
    }
  }
  return true;
}

ScriptCompile::ScriptCompile(std::vector<uint8_t> riv)
    : m_thread([this, riv = std::move(riv)] {
      std::vector<std::vector<uint8_t>> modules;
      if (scriptModules(riv, modules))
      {
        compileModules(modules, &m_cancel);
      }
      m_done.store(true);
    })
{}

ScriptCompile::~ScriptCompile()
{
  m_cancel.store(true);
  m_thread.join();
}

#ifdef RIVE_PROCESS_SCENE
// A sandboxed scene reads no cache, so its file's modules compile in the app
// first and cross with the file.
static std::vector<cmd::ProcessScene::CompiledModule> compiledModules(
    Span<const uint8_t> riv,
    const std::atomic<bool>& stopped)
{
  std::vector<cmd::ProcessScene::CompiledModule> compiled;
  std::vector<std::vector<uint8_t>> modules;
  scriptModules(riv, modules);
  std::vector<TierCompile> results = compile(modules, &stopped);
  for (size_t i = 0; i < modules.size() && !stopped.load(); i++)
  {
    std::ifstream artifact(results[i].path, std::ios::binary);
    if (results[i].path.empty() || !artifact)
    {
      continue;
    }
    compiled.push_back(
        {wasmModuleKey(modules[i]),
         bootTierSpecies() == TierSpecies::hw,
         std::vector<uint8_t>(
             (std::istreambuf_iterator<char>(artifact)),
             std::istreambuf_iterator<char>())});
  }
  return compiled;
}
#endif

void compileOnDevice()
{
  // An install's path is its own, so an update that brings another compiler
  // misses what the last one cached.
  Dl_info self;
  std::string build = "libwamrc";
  if (dladdr((const void*)&compileOnDevice, &self) != 0)
  {
    char key[20];
    snprintf(
        key,
        sizeof(key),
        "-%016llx",
        (unsigned long long)wasmModuleKey(Span<const uint8_t>(
            (const uint8_t*)self.dli_fname,
            strlen(self.dli_fname))));
    build += key;
  }
  ModuleTierLadder& ladder = ModuleTierLadder::instance();
  ladder.setCompiler(
      [](const std::vector<std::string>& flags,
         Span<const uint8_t> module,
         const std::atomic<bool>* cancel,
         std::vector<uint8_t>& artifact) {
        if (!evi::android::startsProcesses())
        {
          // An older Android has no process for it, so a thread serves.
          int sockets[2];
          if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0)
          {
            return std::string("the app could not start a compile");
          }
          std::thread([served = sockets[1]] {
            // Our compiler runs one compile at a time in a process.
            static std::mutex compiling;
            std::lock_guard<std::mutex> lock(compiling);
            serveCompileProcess(served);
            close(served);
          }).detach();
          return requestAotCompile(sockets[0], flags, module, cancel, artifact);
        }
        std::unique_ptr<evi::android::Process>
            process = evi::android::startProcess("compile", false);
        if (process == nullptr)
        {
          return std::string("the app could not start a process to compile in");
        }
        return requestAotCompile(
            process->takeSocket(),
            flags,
            module,
            cancel,
            artifact);
      },
      build);
  const char* cache = getenv("TMPDIR");
  ladder.configure(
      std::string(),
      std::string(cache != nullptr ? cache : ".") + "/rive_aot_device",
      true);
#ifdef RIVE_PROCESS_SCENE
  cmd::ProcessScene::setCompiledModules(compiledModules);
#endif
}
#endif
} // namespace rive::cli
#endif
