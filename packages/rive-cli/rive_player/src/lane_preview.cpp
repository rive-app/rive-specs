#include "rive_cli/player/lane_preview.hpp"

#include "rive/audio/audio_engine.hpp"
#include "rive/file.hpp"
#include "rive/renderer/cmd/scene_child.hpp"
#include "rive_cli/player/scene_view.hpp"
#include "rive_cli/player/sidecar_asset_loader.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_scripting_vm.hpp"
#endif
#include <cstdlib>
#include <thread>

namespace rive::cli
{
const char* const kPreviewChildArgument = "--rive-preview-child";

namespace
{
// Between a console line's script, its line number and its text, and between
// the parts of a lane's note.
constexpr char kField = '\x1f';
// Ahead of a line that says what an event did, and of an address one asks
// the window to open.
constexpr char kEventLine = '\x1d';
constexpr char kEventUrl = '\x1c';
// How long a draw waits for the frame it asked for before it draws the last.
constexpr auto kDrawPatience = std::chrono::milliseconds(8);
// How long an input's answer is waited on before the last one stands.
constexpr auto kAnswerPatience = std::chrono::milliseconds(8);
// One wait on a lane's first values: short, so its limit is heeded between.
constexpr auto kDataLook = std::chrono::milliseconds(50);
// The window's audio buffer in frames, in its child's environment.
constexpr const char* kAudioBufferEnv = "RIVE_PREVIEW_AUDIO_BUFFER";

// The assets directory, then each script argument's name and value.
std::string noteOf(const LanePreview::Source& source)
{
  std::string note = source.assetsDirectory;
  for (const auto& [name, value] : source.scriptArgs)
  {
    note += kField + name + kField + value;
  }
  return note;
}

std::vector<std::string> fieldsOf(const std::string& text, size_t most = 0)
{
  std::vector<std::string> fields;
  size_t at = 0;
  for (;;)
  {
    size_t end = most != 0 && fields.size() + 1 == most ? std::string::npos
                                                        : text.find(kField, at);
    fields.push_back(text.substr(at, end - at));
    if (end == std::string::npos)
    {
      return fields;
    }
    at = end + 1;
  }
}

#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
// A line with the script and line the VM names for it, for the host to split.
static std::string calledLine(const std::string& text)
{
  std::string file;
  uint32_t line = 0;
  WasmScriptingVM::consoleCaller(file, line);
  return file + kField + std::to_string(line) + kField + text;
}

// A build's file as the window imports it: its assets from beside it, its
// scripts unsigned, and what they print told to the host.
rcp<File> importPreview(
    Span<const uint8_t> bytes,
    Factory* factory,
    ImportResult* result,
    const LaneImport& lane)
{
  std::vector<std::string> note = fieldsOf(lane.note);
  rcp<FileAssetLoader> loader;
  if (!note[0].empty())
  {
    loader = makeSidecarAssetLoader(note[0]);
  }
  std::unordered_map<std::string, std::string> args;
  for (size_t i = 1; i + 1 < note.size(); i += 2)
  {
    args[note[i]] = note[i + 1];
  }
  // Module start runs inside the import, so the sinks are on the VM first.
  WasmScriptingVM::setBootHook(
      [log = lane.log, args](WasmScriptingVM& vm, Span<const uint8_t>) {
        // Prints arrive as fragments; whole lines go on.
        vm.onPrint(
            [log,
             pending = std::string()](const char* text, size_t length) mutable {
              pending.append(text, length);
              size_t newline;
              while ((newline = pending.find('\n')) != std::string::npos)
              {
                log(false, calledLine(pending.substr(0, newline)));
                pending.erase(0, newline + 1);
              }
            });
        vm.printFromAnyThread();
        vm.setArgs(args);
        vm.onError(
            [log](const std::string& line) { log(true, calledLine(line)); });
      });
  auto file = File::import(bytes, factory, result, loader, nullptr);
  WasmScriptingVM::setBootHook({});
  return file;
}

// Tells the window what the scene's events did.
class ChildEvents : public NestedEventListener, public SceneEventSink
{
public:
  void listen(NestedEventNotifier& played, const LaneLog& log)
  {
    m_log = log;
    played.addNestedEventListener(this);
  }
  void notify(const std::vector<EventReport>& events, NestedArtboard* context)
      override
  {
    reportSceneEvents(events, context, *this);
  }
  void eventLine(const std::string& line) override
  {
    m_log(false, kEventLine + line);
  }
  void eventUrl(const std::string& url) override
  {
    m_log(false, kEventUrl + url);
  }

private:
  LaneLog m_log;
};

void listenToScene(NestedEventNotifier& played, const LaneLog& log)
{
  static ChildEvents events;
  events.listen(played, log);
}
#endif
} // namespace

void previewAudioBuffer(uint32_t frames)
{
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
#ifdef _WIN32
  _putenv_s(kAudioBufferEnv, std::to_string(frames).c_str());
#else
  setenv(kAudioBufferEnv, std::to_string(frames).c_str(), 1);
#endif
#endif
}

bool LanePreview::available()
{
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
  return true;
#else
  return false;
#endif
}

int runPreviewChild()
{
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
  return runPreviewChild(cmd::kSceneChildSocket);
#else
  return 1;
#endif
}

int runPreviewChild(int socket)
{
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
#ifdef WITH_RIVE_AUDIO
  if (const char* frames = getenv(kAudioBufferEnv))
  {
    AudioEngine::SetBufferFrames(
        static_cast<uint32_t>(std::strtoul(frames, nullptr, 10)));
  }
#endif
  ArtboardLaneOptions options;
  options.import = importPreview;
  options.opened = listenToScene;
  return cmd::runSceneChild(socket, options);
#else
  return 1;
#endif
}

std::unique_ptr<LanePreview> LanePreview::load(
    Factory* factory,
    const Source& source,
    LogSink& log,
    bool& unavailable)
{
  unavailable = true;
#if defined(RIVE_PROCESS_SCENE) && !defined(__EMSCRIPTEN__)
  std::unique_ptr<LanePreview> preview(new LanePreview(log));
  preview->m_sourceName = source.sourceName;
  preview->m_events = source.events;
  preview->m_frameLimit = source.frameLimit;
  ArtboardLaneOptions options;
  options.process = true;
  options.processOnly = source.processOnly;
  // Its load is timed here, and its frames once it has one.
  options.stopAfter = source.frameLimit;
  options.note = noteOf(source);
  options.childArguments = {kPreviewChildArgument};
  options.log = [preview = preview.get()](bool error, const std::string& text) {
    preview->logged(error, text);
  };
  preview->m_lane.reset(factory->makeArtboardLane(source.riv, options));
  // A thread would be no easier to stop than the window's own.
  if (preview->m_lane == nullptr || !preview->m_lane->inProcess())
  {
    return nullptr;
  }
  unavailable = false;
  auto began = std::chrono::steady_clock::now();
  while (preview->m_lane->state() == ArtboardLane::State::loading)
  {
    if (std::chrono::steady_clock::now() - began > source.loadLimit)
    {
      log.appendSystem(
          "the preview's process took more than " +
          std::to_string(source.loadLimit.count() / 1000) +
          " s to load the build and was stopped; a script may never return "
          "from its top level code");
      return nullptr;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (preview->m_lane->state() != ArtboardLane::State::ready)
  {
    return nullptr;
  }
  // With no artboard there is nothing to play: the window says so itself.
  unavailable = preview->m_lane->artboards().empty();
  return unavailable ? nullptr : std::move(preview);
#else
  return nullptr;
#endif
}

void LanePreview::logged(bool error, const std::string& text)
{
  if (error)
  {
    m_scriptErrored.store(true);
  }
  else if (
      m_events != nullptr && !text.empty() &&
      (text[0] == kEventLine || text[0] == kEventUrl))
  {
    std::string said = text.substr(1);
    if (text[0] == kEventLine)
    {
      m_events->eventLine(said);
    }
    else
    {
      m_events->eventUrl(said);
    }
    return;
  }
  std::vector<std::string> fields = fieldsOf(text, 3);
  if (fields.size() != 3)
  {
    m_log.appendConsole("", 0, text, error);
    return;
  }
  std::string script = !fields[0].empty() && m_sourceName
                           ? m_sourceName(fields[0])
                           : fields[0];
  m_log.appendConsole(
      script,
      static_cast<uint32_t>(std::strtoul(fields[1].c_str(), nullptr, 10)),
      fields[2],
      error);
}

void LanePreview::select(size_t index)
{
  if (m_open)
  {
    m_lane->close(m_instance);
  }
  m_artboard = index;
  m_instance = m_lane->open(index, true);
  m_open = true;
  // Its mirror starts at each kind's zero: a write of that over an authored
  // value would be no change, and never reach the lane.
  if (m_lane->data(m_instance) != nullptr)
  {
    // The lane's limit ends this for one that never answers.
    auto until = std::chrono::steady_clock::now() + 2 * m_frameLimit;
    while (!m_lane->awaitSettled(kDataLook) &&
           std::chrono::steady_clock::now() < until)
    {
    }
    heedStop();
  }
}

ArtboardLane::Answers LanePreview::answers()
{
  if (m_inputUnanswered)
  {
    m_inputUnanswered = false;
    // Sent now, even ahead of a first frame, which stays due.
    m_lane->awaitSettled(kAnswerPatience);
  }
  return m_lane->answers(m_instance);
}

AABB LanePreview::bounds() const
{
  Vec2D size = m_lane->size(m_instance);
  return AABB(0, 0, size.x, size.y);
}

void LanePreview::resize(float width, float height)
{
  m_lane->resize(m_instance, width, height);
}

void LanePreview::heedStop()
{
  if (m_stopped || m_lane->state() != ArtboardLane::State::stopped)
  {
    return;
  }
  m_stopped = true;
  m_log.appendSystem(
      "a script ran for more than " +
      std::to_string(m_frameLimit.count() / 1000) +
      " s without returning, so the preview's process was stopped; the next "
      "build starts it again");
}

void LanePreview::advance(float seconds)
{
  m_lane->advance(m_instance, seconds);
  heedStop();
}

void LanePreview::draw(Renderer& renderer)
{
  m_lane->draw(m_instance, renderer, kDrawPatience);
  heedStop();
}

void LanePreview::pointer(
    ArtboardLane::Pointer kind,
    Vec2D position,
    int id,
    PointerButton button)
{
  m_lane->pointer(m_instance, kind, position, id, button);
  // A move comes most frames and moves no focus: its answer is not waited on.
  m_inputUnanswered = m_inputUnanswered ||
                      (kind != ArtboardLane::Pointer::move &&
                       kind != ArtboardLane::Pointer::moveRelative);
}

bool LanePreview::hits(Vec2D position)
{
  pointer(ArtboardLane::Pointer::move, position, 0);
  m_inputUnanswered = true;
  return answers().bounded;
}

void LanePreview::scroll(Vec2D position, const ScrollEvent& event, float time)
{
  m_lane->scroll(m_instance, position, event, time);
}

void LanePreview::key(
    Key key,
    KeyModifiers modifiers,
    bool pressed,
    bool repeat)
{
  m_lane->key(m_instance, key, modifiers, pressed, repeat);
  m_inputUnanswered = true;
}

void LanePreview::text(const std::string& text)
{
  m_lane->text(m_instance, text);
  m_inputUnanswered = true;
}

} // namespace rive::cli
