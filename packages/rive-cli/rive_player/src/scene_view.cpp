#include "rive_cli/player/loading_trace.hpp"
#include "rive_cli/player/scene_view.hpp"

#include "rive_cli/player/cursor_control.hpp"
#include "rive_cli/player/data_value.hpp"
#include "rive_cli/player/deferred_display.hpp"
#include "rive_cli/player/lane_preview.hpp"
#include "rive_cli/player/latency_probe.hpp"
#include "rive_cli/player/scene_overlay.hpp"
#include "rive_cli/player/semantics_tree.hpp"
#include "rive_cli/player/sidecar_asset_loader.hpp"
#include "rive_cli/player/audio_capture.hpp"
#include "rive_cli/player/settle_lanes.hpp"
#include "rive_cli/player/sidecar_asset_loader.hpp"

#include "evi/app.hpp"
#include "evi/screenshot.hpp"
#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/core/binary_reader.hpp"
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_scripting_vm.hpp"
#include <filesystem>
#endif
#include "rive/custom_property_string.hpp"
#include "rive/file.hpp"
#include "rive/file_asset_loader.hpp"
#include "rive/assets/blob_asset.hpp"
#include "rive/assets/shader_asset.hpp"
#include "rive/assets/file_asset.hpp"
#include "rive/assets/script_asset.hpp"
#include <fstream>
#include "rive/focus_data.hpp"
#include "rive/input/focus_manager.hpp"
#include "rive/input/focusable.hpp"
#include "rive/input/gamepad_batch.hpp"
#include "rive/open_url_event.hpp"
#include "rive/audio_event.hpp"
#include "rive/assets/audio_asset.hpp"
#include "rive/assets/image_asset.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/artboard_component_list.hpp"
#include "rive/renderer/ore/ore_context.hpp"
#include "rive/renderer/render_context.hpp"
#include "rive/renderer/rive_renderer.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_boolean_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_color_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_enum_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_number_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_string_runtime.hpp"
#include "rive/viewmodel/runtime/viewmodel_instance_trigger_runtime.hpp"

#ifdef WITH_RIVE_SCRIPTING_LUAU
#include "rive/lua/rive_lua_libs.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>

using namespace rive;

// drawInternal skips the watermark; a top-level draw shows it while it plays.
static void drawTopLevel(ArtboardInstance* artboard, Renderer* renderer)
{
  Watermark* watermark = artboard->watermark();
  if (watermark != nullptr && watermark->isPlaying())
  {
    watermark->draw(renderer, artboard->bounds());
    return;
  }
  artboard->drawInternal(renderer);
}

namespace
{
void appendU32(std::vector<uint8_t>& buffer, uint32_t value)
{
  buffer.push_back(value & 0xff);
  buffer.push_back((value >> 8) & 0xff);
  buffer.push_back((value >> 16) & 0xff);
  buffer.push_back((value >> 24) & 0xff);
}

void appendF32(std::vector<uint8_t>& buffer, float value)
{
  uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  appendU32(buffer, bits);
}

} // namespace

namespace
{
// After image sizes are revealed, layout that measured them at 0x0 has to
// run again before anything draws, without advancing anything. The runtime
// walks every hosted instance in bounded passes; see
// Artboard::settleAfterImageReveal.
void settleAfterReveal(Artboard* artboard)
{
  if (artboard != nullptr)
  {
    artboard->settleAfterImageReveal();
  }
}
} // namespace

#ifdef RIVE_CLI_TESTS
namespace rive::cli
{
size_t settlePassCountForTesting()
{
  return Artboard::settlePassesForTesting();
}
void resetSettlePassCountForTesting()
{
  Artboard::resetSettlePassesForTesting();
}
} // namespace rive::cli
#endif

namespace rive::cli
{

size_t artboardToShow(const File& file, const std::string& keepName)
{
  for (size_t i = 0; i < file.artboardCount(); i++)
  {
    if (!keepName.empty() && file.artboardNameAt(i) == keepName)
    {
      return i;
    }
  }
  return 0;
}
namespace
{
#ifdef WITH_RIVE_SCRIPTING_WASM
std::string tierName(const WasmScriptingVM& vm)
{
  return WasmScriptingVM::tierName(vm.executionTier(), vm.interpReason());
}

bool hasFrameWarning(std::string_view report)
{
  while (!report.empty())
  {
    size_t end = std::min(report.find('\n'), report.size());
    if (report.substr(0, end) != WasmScriptingVM::kFrameGcNotice)
    {
      return true;
    }
    report.remove_prefix(std::min(end + 1, report.size()));
  }
  return false;
}
#endif
} // namespace

SceneView::SceneView(LogSink& log, bool forceInlineReplay)
    : m_log(log)
    , m_inlineReplay(forceInlineReplay)
{}

SceneView::~SceneView() { onDestroy(); }

void SceneView::onCreate(
    evi::GraphicsContext* gc,
    evi::Window* window,
    Factory* embeddedFactory)
{
  m_gc = gc;
  m_importFactory = embeddedFactory ? embeddedFactory : gc->renderContext();
  m_window = window;
#ifdef RIVE_CANVAS
  if (window != nullptr)
  {
    // A GL context belongs to the thread that made it, and evi's platform
    // loop already holds it, so a replay thread would only earn
    // EGL_BAD_ACCESS. Decided by the live backend, not by which ore
    // backends were compiled in.
    bool inlineReplay = m_inlineReplay || gc->backend() == evi::Backend::GL;
    m_display = std::make_unique<DeferredDisplay>(gc, window, inlineReplay);
    if (m_followGpuFrames)
    {
      m_display->followGpuFrames();
    }
    m_display->onReplayFailure([this](const std::string& failure) {
      m_log.appendConsole("", 0, "GPU: " + failure, true);
    });
    m_log.appendSystem(
        inlineReplay ? "deferred replay: inline" : "deferred replay: threaded");
    // Only Metal reports when a frame reached the screen; elsewhere the
    // probe's frames would never be retired.
    if (!inlineReplay && gc->backend() == evi::Backend::Metal)
    {
      m_latencyProbe = LatencyProbe::fromEnvironment();
      m_display->setLatencyProbe(m_latencyProbe);
    }
    else if (getenv("RIVE_LATENCY_PROBE") != nullptr)
    {
      fprintf(stderr, "latency probe: only on Metal with threaded replay\n");
    }
  }
#endif
}

void SceneView::onDestroy()
{
#ifdef RIVE_CANVAS
  if (m_latencyProbe != nullptr)
  {
    int x = 0;
    int y = 0;
    if (m_window != nullptr && m_window->position(x, y))
    {
      fprintf(stderr, "latency probe: window at %d,%d\n", x, y);
    }
    m_latencyProbe->finish();
  }
#endif
  teardownScene();
  m_frameTarget.reset();
  if (m_overlay != nullptr)
  {
    m_overlay->releaseResources();
  }
#ifdef RIVE_CANVAS
  m_display.reset();
#endif
}

bool heldAdvanceDue(double pending, double elapsed, float rate)
{
  return rate > 0.0f && pending + elapsed >= 1.0 / rate;
}

double takeHeldTick(double& pending, double elapsed, float rate)
{
  bool due = heldAdvanceDue(pending, elapsed, rate);
  pending += elapsed;
  if (!due)
  {
    return 0.0;
  }
  double step = pending;
  pending = 0.0;
  return step;
}

double heldWait(double pending, float rate)
{
  double due = rate > 0.0f ? 1.0 / rate - pending : kMaxHeldWait;
  return std::clamp(due, 0.0, kMaxHeldWait);
}

double RefreshStepper::step(double elapsed, double period)
{
  // A new display, or a first frame: start from what it reports. The carry
  // is real time either way, so it stays, and pays out over the next frames.
  if (std::abs(reportedPeriod - period) > 0.01 * period)
  {
    reportedPeriod = period;
    learnedPeriod = period;
  }
  double refreshes = std::round(elapsed / learnedPeriod);
  if (refreshes == 1.0)
  {
    // Within a percent of what the display reports: real displays are that
    // close, and a run of frames that each take a little too long must not
    // pass for a slower display.
    learnedPeriod = std::clamp(
        learnedPeriod + 0.02 * (elapsed - learnedPeriod),
        0.99 * period,
        1.01 * period);
  }
  carry += elapsed - refreshes * learnedPeriod;
  if (carry > learnedPeriod)
  {
    refreshes += 1.0;
    carry -= learnedPeriod;
  }
  else if (carry < -learnedPeriod && refreshes > 0.0)
  {
    refreshes -= 1.0;
    carry += learnedPeriod;
  }
  return refreshes * learnedPeriod;
}

bool SceneView::drivesFrames() const
{
#ifdef RIVE_CANVAS
  return m_display != nullptr;
#else
  return false;
#endif
}

void SceneView::teardownScene()
{
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    // Queued frames still reference this file's resources.
    m_display->drain();
  }
#endif
  // An embedded scene's GPU resources are recordings, and its thread may not
  // be one that can touch the device.
  if (m_file != nullptr && m_gc != nullptr &&
      m_importFactory == m_gc->renderContext() &&
      m_gc->oreContextPtr() != nullptr)
  {
    // Script-owned GPU resources die with the VM; quiesce first.
    m_gc->waitForOreGPU();
  }
  // Queued gesture frames reach into the state machine going away.
  dropInjection();
  // Before the state machine: these hold refs into its bound instances.
  m_cursorKind = CursorKind::none;
  m_cursorHasValue = false;
  m_cursorWarned.clear();
  setCursorRequest(evi::CursorShape::arrow);
  m_viewModelRuntime = nullptr;
  m_globalRuntimes.clear();
  m_dataOverrideErrors.clear();
  m_stateMachine.reset();
  m_animation.reset();
  m_artboard.reset();
  m_file.reset();
  m_lanePreview.reset();
  syncPointerLock();
  m_frameTimings = {};
  m_scriptWarning = false;
  // Runs after the import, whose module start the build checks already.
  m_scriptErrored.store(false);
#ifdef WITH_RIVE_SCRIPTING_LUAU
  releaseHookedVM(m_vm);
#endif
}

#ifdef WITH_RIVE_SCRIPTING_WASM
// Wasm prints arrive as fragments; whole lines go to the log like Luau's,
// named by the call site the std's console reports.
std::function<void(const char*, size_t)> SceneView::wasmPrintSink()
{
  return
      [this, pending = std::string()](const char* text, size_t length) mutable {
        pending.append(text, length);
        size_t newline;
        while ((newline = pending.find('\n')) != std::string::npos)
        {
          appendWasmLine(pending.substr(0, newline), false);
          pending.erase(0, newline + 1);
        }
      };
}

void SceneView::appendWasmLine(const std::string& text, bool isError)
{
  std::string file;
  uint32_t line = 0;
  if (WasmScriptingVM::consoleCaller(file, line) && m_wasmSourceName)
  {
    file = m_wasmSourceName(file);
  }
  m_log.appendConsole(file, line, text, isError);
}
#endif

#ifdef WITH_RIVE_SCRIPTING_LUAU
void SceneView::releaseHookedVM(rcp<ScriptingVM>& vm)
{
  if (vm != nullptr && m_vmHooks.destroying)
  {
    m_vmHooks.destroying(*vm);
  }
  vm = nullptr;
}
#endif

bool SceneView::load(
    Span<const uint8_t> rivBytes,
    const std::string& assetsDirectory,
    const std::string& preferArtboard,
    const std::string* cursorProperty,
    uint64_t cloudEndpoint,
    uint32_t ffiGrants)
{
  LoadingTrace total("riv.total");
  if (rivBytes.empty() || m_gc == nullptr)
  {
    return false;
  }

  // Import before tearing down so a failed import is non-destructive. Under
  // a DeferredDisplay the session is the factory, so file resources and
  // scripted GPU work record instead of touching the device.
  Factory* importFactory = m_importFactory;
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    importFactory = m_display->importFactory();
  }
#endif
  if (m_isolated && !overridesPastMirror())
  {
    bool unavailable = false;
    LanePreview::Source
        source{rivBytes, assetsDirectory, m_scriptArgs, m_wasmSourceName, this};
    source.frameLimit = m_isolatedFrameLimit;
    source.processOnly = m_processOnly;
    auto preview = LanePreview::load(importFactory, source, m_log, unavailable);
    if (preview != nullptr)
    {
      showLanePreview(std::move(preview), preferArtboard, cursorProperty);
      return true;
    }
    if (!unavailable)
    {
      m_log.appendSystem("riv import failed, keeping last good build");
      return false;
    }
  }
  if (m_processOnly)
  {
    m_log.appendSystem(
        "the preview has no process of its own to play in, keeping last good build");
    return false;
  }
  ImportResult importResult;
  // Referenced assets land beside the .riv; without the loader the
  // preview renders them empty while the published file works. The file
  // shares ownership, so the loader lives as an rcp.
  rcp<FileAssetLoader> assetLoader;
  if (!assetsDirectory.empty())
  {
    assetLoader = makeSidecarAssetLoader(assetsDirectory);
  }
  ScriptingVM* importVM = nullptr;
#ifdef WITH_RIVE_SCRIPTING_LUAU
  rcp<ScriptingVM> vm;
  if (m_vmHooks.makeContext)
  {
    vm = make_rcp<ScriptingVM>(m_vmHooks.makeContext(importFactory));
    if (m_vmHooks.created)
    {
      m_vmHooks.created(*vm);
    }
    importVM = vm.get();
  }
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
  // Module start runs inside the import, so the sinks and any debugger
  // must be on the VM before then.
  WasmScriptingVM::setBootHook(
      [this](WasmScriptingVM& vm, Span<const uint8_t> module) {
        vm.onPrint(wasmPrintSink());
        // Our log sinks take any thread.
        vm.printFromAnyThread();
        vm.setArgs(m_scriptArgs);
        vm.onError([this](const std::string& line) {
          m_scriptErrored.store(true);
          appendWasmLine(line, true);
        });
        if (m_vmHooks.wasmCreated)
        {
          m_vmHooks.wasmCreated(vm, module);
        }
      });
#endif
  LoadingTrace importTrace("riv.import");
  FileImportOptions importOptions;
  importOptions.ffiGrants = ffiGrants;
  importOptions.cloudEndpoint = cloudEndpoint;
  auto file = File::import(
      rivBytes,
      importFactory,
      &importResult,
      assetLoader,
      importVM,
      false,
      importOptions);
#ifdef WITH_RIVE_SCRIPTING_WASM
  WasmScriptingVM::setBootHook({});
#endif
  importTrace.finish();
  LoadingTrace activation("riv.activation");
  if (importResult != ImportResult::success || file == nullptr)
  {
    m_log.appendSystem("riv import failed, keeping last good build");
    // The failed file's objects reference the VM; they go first.
    file = nullptr;
#ifdef WITH_RIVE_SCRIPTING_LUAU
    releaseHookedVM(vm);
#endif
    return false;
  }

  std::string keepName = preferArtboard.empty() ? artboardName()
                                                : preferArtboard;

  LoadingTrace retirement("riv.retire");
  teardownScene();
  retirement.finish();
  // With the file it belongs to, after the import can no longer fail and
  // before the bind that resolves it.
  takeCursorProperty(cursorProperty);
  m_file = std::move(file);
#ifdef WITH_RIVE_SCRIPTING_LUAU
  m_vm = std::move(vm);
#endif
  // Before the artboard is shown, which is when scripts' init runs.
  hideImageSizes();

#ifdef WITH_RIVE_SCRIPTING_WASM
  std::string tierLine;
  for (auto& vm : m_file->wasmVMs())
  {
    tierLine = "script tier: " + tierName(*vm);
    if (vm->executionTier() == WasmScriptingVM::ExecutionTier::interp)
    {
      break;
    }
  }
  std::vector<std::string> tierLines;
  if (!tierLine.empty())
  {
    tierLines.push_back(tierLine);
  }
  for (auto& vm : m_file->wasmVMs())
  {
    vm->laneTierLines(tierLines);
  }
  if (!tierLines.empty() && tierLines != m_tierLines)
  {
    m_tierLines = tierLines;
    for (const std::string& line : tierLines)
    {
      m_log.appendSystem(line);
    }
  }
#endif

#ifdef WITH_RIVE_SCRIPTING
#ifdef WITH_RIVE_SCRIPTING_LUAU
  // Attach the live device. This is the host slot lua_gpu downcasts to
  // gpu::RenderContext; the session stays the construction factory, so
  // scripted GPU work still records.
  if (auto* vm = m_file->scriptingVM())
  {
    if (auto* ctx = vm->context())
    {
      ctx->setRenderContext(m_gc->renderContext());
    }
  }
#endif
  // Both backends start paused until told otherwise.
  syncScriptPlayback();
#endif

  selectArtboard(artboardToShow(*m_file, keepName));
  if (m_artboard != nullptr)
  {
    m_log.appendSystem(
        "showing " + m_artboard->name() + " [" +
        std::to_string(m_artboardIndex + 1) + "/" +
        std::to_string(m_file->artboardCount()) + "]");
  }
  else
  {
    m_log.appendSystem("no artboards in build");
  }
  m_framesAdvanced = 0;
  settleLanes();
  return true;
}

void SceneView::takeCursorProperty(const std::string* cursorProperty)
{
  if (cursorProperty != nullptr && *cursorProperty != m_cursorProperty)
  {
    m_cursorProperty = *cursorProperty;
    m_cursorWarned.clear();
  }
}

void SceneView::showLanePreview(
    std::unique_ptr<LanePreview> preview,
    const std::string& preferArtboard,
    const std::string* cursorProperty)
{
  std::string keepName = preferArtboard.empty() ? artboardName()
                                                : preferArtboard;
  teardownScene();
  takeCursorProperty(cursorProperty);
  m_lanePreview = std::move(preview);
  size_t index = 0;
  for (size_t i = 0; !keepName.empty() && i < artboardCount(); i++)
  {
    if (artboardNameAt(i) == keepName)
    {
      index = i;
      break;
    }
  }
  selectArtboard(index);
  m_lanePreview->playing(!m_paused);
  m_log.appendSystem(
      "showing " + artboardName() + " [" + std::to_string(index + 1) + "/" +
      std::to_string(artboardCount()) + "] in a process of its own");
  m_framesAdvanced = 0;
}

size_t SceneView::artboardCount() const
{
  if (m_lanePreview != nullptr)
  {
    return m_lanePreview->artboardCount();
  }
  return m_file == nullptr ? 0 : m_file->artboardCount();
}

std::string SceneView::artboardNameAt(size_t index) const
{
  if (index >= artboardCount())
  {
    return std::string();
  }
  return m_lanePreview != nullptr ? m_lanePreview->artboardName(index)
                                  : m_file->artboardNameAt(index);
}

std::string SceneView::artboardName() const
{
  if (m_lanePreview != nullptr)
  {
    return artboardNameAt(m_artboardIndex);
  }
  return m_artboard == nullptr ? std::string() : m_artboard->name();
}

std::string SceneView::unreached(const char* otherwise) const
{
  return isolated()
             ? "the scene plays in a process of its own, which this "
               "does not reach; previewProcess: false in rive.yaml plays "
               "it in the window's"
             : otherwise;
}

AABB SceneView::sceneBounds() const
{
  return m_lanePreview != nullptr ? m_lanePreview->bounds()
                                  : m_artboard->bounds();
}

bool SceneView::scriptErrored() const
{
  return m_scriptErrored.load() ||
         (m_lanePreview != nullptr && m_lanePreview->scriptErrored());
}

void SceneView::selectArtboard(size_t index)
{
  if (index >= artboardCount())
  {
    return;
  }
  // Cleared here, not only in applyDataOverrides: an artboard that binds
  // no view model never reaches it, and would report the last one's errors.
  m_cursorKind = CursorKind::none;
  m_cursorHasValue = false;
  m_cursorWarned.clear();
  setCursorRequest(evi::CursorShape::arrow);
  m_viewModelRuntime = nullptr;
  m_globalRuntimes.clear();
  m_dataOverrideErrors.clear();
  // Queued gesture frames reach into the state machine being replaced; the
  // rest of a drag must not land on the next artboard.
  dropInjection();
  m_artboardIndex = index;
  // Time banked while frames couldn't draw belongs to the scene it was
  // banked for; a new one starts from its own first frame.
  m_heldElapsed = 0.0;
  m_refreshStepper.reset();
  m_undrawnSeconds = 0.0;
#ifdef RIVE_CANVAS
  // Before the instance exists: its scripts ask for the next session's mode
  // as they init.
  if (m_display != nullptr)
  {
    m_display->resetXRForFile();
  }
#endif
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->select(index);
    m_lanePreview->canLockPointer(m_pointerLockCallback != nullptr);
    syncPointerLock();
    m_designSize = m_lanePreview->designSize();
    // The next applyViewport sizes it.
    m_lastWidth = 0;
    if (auto data = m_lanePreview->data())
    {
      m_viewModelRuntime = make_rcp<ViewModelInstanceRuntime>(data);
    }
    dataBound();
    sceneChanged();
    return;
  }
  m_stateMachine.reset();
  syncPointerLock();
  m_animation.reset();
  m_artboard = m_file->artboardAt(index);
  if (m_artboard == nullptr)
  {
    m_designSize = Vec2D(0.0f, 0.0f);
    return;
  }
  // Before the first applyViewport, which overwrites both under a layout
  // fit and is what every other fit has to scale back to.
  m_designSize = Vec2D(m_artboard->width(), m_artboard->height());
  // Its first advance comes before the next applyViewport.
  m_artboard->displayScale(m_lastScale);
  m_stateMachine = m_artboard->defaultStateMachine();
  m_keySettled = false;
  if (m_stateMachine == nullptr && m_artboard->animationCount() > 0)
  {
    m_animation = m_artboard->animationAt(0);
    // A keyed event on the fallback animation reports to the animation,
    // not to a state machine.
    if (m_animation != nullptr)
    {
      m_animation->addNestedEventListener(this);
    }
  }
  if (m_stateMachine != nullptr)
  {
    // Events are pushed here, not polled after the advance -- see notify().
    // The registration dies with the instance, which is rebuilt on reload.
    m_stateMachine->addNestedEventListener(this);
    m_stateMachine->canLockPointer(m_pointerLockCallback != nullptr);

    // Bind the artboard's default view model instance so data-bound
    // content and script inputs hydrate.
    auto viewModelInstance = m_file->createDefaultViewModelInstance(
        m_artboard.get());
    if (viewModelInstance != nullptr)
    {
      m_stateMachine->bindViewModelInstance(viewModelInstance);
      // Kept for the run: a wrapper built later would see a scene
      // where nothing ever changed.
      m_viewModelRuntime = make_rcp<ViewModelInstanceRuntime>(
          viewModelInstance);
    }
    else
    {
      // No main instance, but the file's globals still have slots to
      // fill and bind() is the only thing that fills them. Without
      // this a global-driven artboard binds nothing at all.
      m_stateMachine->bind();
    }
    bindGlobalRuntimes();
  }
  dataBound();
  // Before the first advance: enabling later leaves the tree empty.
  m_semantics.reset();
  if (m_semanticsEnabled && m_stateMachine != nullptr)
  {
    m_stateMachine->enableSemantics();
    m_semantics = std::make_unique<SemanticsTree>();
  }
  m_lastWidth = 0; // force fill-window resize on next frame
  m_artboard->advance(0.0f);

  m_keys = SceneKeys();
  if (m_stateMachine != nullptr)
  {
    if (FocusData* focusData = scriptedLayoutFocus(*m_artboard))
    {
      m_stateMachine->setFocus(focusData);
    }
  }
  m_firstFramePending = true;

  sceneChanged();
}

void SceneView::dataBound()
{
  applyWindowChrome();
  if (m_boundCallback)
  {
    if (m_viewModelRuntime != nullptr)
    {
      m_boundCallback(m_viewModelRuntime.get());
    }
    for (const auto& global : m_globalRuntimes)
    {
      m_boundCallback(global.second.get());
    }
  }
  // An artboard that binds nothing still has to say so, or a --data that
  // applied nowhere exits clean.
  applyDataOverrides(m_viewModelRuntime.get());
  resolveCursorProperty();
}

void SceneView::sceneChanged()
{
  // Controllers connected before this scene existed.
  for (const auto& entry : m_gamepads)
  {
    submitGamepadConnected(entry.first);
  }
  applyTitle();
  if (m_sceneChanged)
  {
    m_sceneChanged();
  }
}

void SceneView::setProjectName(const std::string& name)
{
  if (name == m_projectName)
  {
    return;
  }
  m_projectName = name;
  // A name edit can ride on a build whose scene failed, so the old
  // artboard stays up and no reselect will retitle for it.
  applyTitle();
}

void SceneView::applyTitle()
{
  if (m_window == nullptr || !hasScene())
  {
    return;
  }
  std::string title = m_projectName.empty() ? "rive" : m_projectName;
  m_window->setTitle((title + " - " + artboardName()).c_str());
}

void SceneView::draw(evi::Window* window, evi::Frame* frame, double elapsed)
{
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    drawDeferred(window, elapsed);
    return;
  }
#endif

  if (frame == nullptr)
  {
    return;
  }

  auto* rc = m_gc->renderContext();

  // Scripts record Ore canvas passes during their draw callback, so the Ore
  // frame stays open across drawInternal and submits before the 2D flush in
  // Window::endFrame samples the canvas textures.
  bool oreFrameOpen = false;
  if (m_artboard != nullptr)
  {
    applyViewport(window);
    if (!m_paused)
    {
      advanceScene((float)elapsed);
    }
    revealBeforeDraw();
    Artboard::incFrameId();
    if (m_gc->oreContextPtr() != nullptr)
    {
      m_gc->beginOreFrame(frame);
      oreFrameOpen = true;
    }
  }

  rc->beginFrame({
      .renderTargetWidth = frame->width(),
      .renderTargetHeight = frame->height(),
      .loadAction = rive::gpu::LoadAction::clear,
      .clearColor = 0xFF1D1D1D,
  });

  if (m_artboard != nullptr || m_overlay != nullptr)
  {
    RiveRenderer renderer(rc);
    if (m_artboard != nullptr)
    {
      renderer.save();
      renderer.transform(viewTransform(window));
      drawTopLevel(m_artboard.get(), &renderer);
      renderer.restore();
    }
    drawOverlay(window, renderer, m_importFactory, elapsed);
  }
  if (oreFrameOpen)
  {
    m_gc->endOreFrame();
  }
  m_drawnFrames++;
  // No rc->flush(): Window::endFrame owns it.
}

#ifdef RIVE_CANVAS
// Deferred path: advance and record into the session on this thread; the
// display's render thread replays and presents. Scripts' Ore canvas passes
// record into the session's deferred Ore context via the file's import
// factory.
void SceneView::drawDeferred(evi::Window* window, double elapsed)
{
  // The probe's synthetic pointer lands here, where real events would have
  // just been drained, each stamped with when it fell due, so time spent
  // waiting for a slot counts against it the way it does for a real one.
  if (m_latencyProbe != nullptr && window != nullptr)
  {
    float scale = window->dpiScale();
    for (const LatencyProbe::SyntheticMove& move :
         m_latencyProbe->takeSynthetic())
    {
      evi::PointerEvent event{
          .x = move.x * (float)window->width() / scale,
          .y = move.y * (float)window->height() / scale,
          .timestamp = move.timestamp};
      pointerMove(window, event);
    }
  }
  // A window nobody can see is drawn only every kHiddenDrawInterval: macOS
  // hands a hidden one drawables as fast as it asks, so nothing would pace
  // the loop. That one frame still matters, because advancing records
  // resource changes (animated paints, rebuilt paths) into the session, and
  // only a submitted frame hands them on rather than letting them pile up.
  // It waits for a held advance that is due anyway, which the frame then
  // makes, so the scene still advances at hiddenFrameRate.
  bool visible = window == nullptr || window->isVisible();
  bool hiddenDrawDue = !visible && m_undrawnSeconds >= kHiddenDrawInterval &&
                       heldAdvanceDue(
                           m_heldElapsed,
                           elapsed,
                           m_hiddenFrameRate);
  if ((!visible && !hiddenDrawDue) || !m_display->waitForSlot(0.0))
  {
    // Hidden, or the render thread is behind (a covered window's
    // nextDrawable can wait a second), so the scene advances but records
    // nothing: blocking here would stall advance, and with it any script
    // that schedules audio from it. Undrawn ticks advance at
    // hiddenFrameRate.
    bool advancing = hasScene() && !m_paused;
    if (!visible && m_hiddenFrameRate <= 0.0f)
    {
      // A rate of zero pauses a scene nobody can see: its clock stops
      // rather than banking the time, so it resumes where it left off.
      m_heldElapsed = 0.0;
      advancing = false;
    }
    // Paced and visible, waiting about a refresh here is every frame's
    // normal case, and an advance now would run the scene just as the
    // drawable lands, pushing the recording past its vsync. It advances
    // only once the drawable is a full refresh overdue, in steps under two
    // refreshes, so scripts that clamp their step (to 1/30 s, say) keep
    // the time.
    double period = window != nullptr ? window->refreshInterval() : 0.0;
    float heldRate = visible && period > 0.0 && m_display->paced()
                         ? (float)(1.0 / (1.9 * period))
                         : m_hiddenFrameRate;
    // An undrawn advance's GPU passes all run in the next frame, so more
    // would bury a GPU that is already behind.
    if (visible && (m_display->hasRecordedPasses() ||
                    (m_lanePreview != nullptr && m_lanePreview->holdsPasses())))
    {
      heldRate = 0.0f;
    }
    if (advancing)
    {
      m_undrawnSeconds += elapsed;
      double step = takeHeldTick(m_heldElapsed, elapsed, heldRate);
      if (step > 0.0)
      {
        applyViewport(window);
        advanceScene((float)step);
        if (m_latencyProbe != nullptr)
        {
          m_latencyProbe->sceneAdvanced(step);
        }
      }
    }
    // Sleep until the next held advance is due, so a hidden window neither
    // spins nor stalls; a visible one also wakes when a slot frees, which
    // keeps it at the display's pace. The loop counts the wait into the
    // next tick's elapsed.
    double wait = advancing ? heldWait(m_heldElapsed, heldRate) : kMaxHeldWait;
    if (visible)
    {
      m_display->waitForSlot(wait);
    }
    else
    {
      std::this_thread::sleep_for(std::chrono::duration<double>(wait));
    }
    return;
  }
  // Time held back by undrawn ticks still belongs to the scene.
  elapsed += m_heldElapsed;
  m_heldElapsed = 0.0;
  m_undrawnSeconds = 0.0;
  // Paced, the scene steps by whole refreshes (see RefreshStepper).
  double period = window != nullptr ? window->refreshInterval() : 0.0;
  if (visible && period > 0.0 && m_display->paced())
  {
    elapsed = m_refreshStepper.step(elapsed, period);
  }
  else
  {
    m_refreshStepper.reset();
  }
  m_display->beginRecord();
  startViews();
  pointViews(window);
  // This frame is recorded and goes to the display, unlike the held ticks
  // above, which advance without drawing.
  m_drawnFrames++;
  Renderer* renderer = m_display->screenRenderer();
  if (m_lanePreview != nullptr)
  {
    applyViewport(window);
    if (!m_paused)
    {
      advanceScene((float)elapsed);
    }
    renderer->save();
    renderer->transform(viewTransform(window));
    m_lanePreview->draw(*renderer);
    renderer->restore();
  }
  else if (m_artboard != nullptr)
  {
    using clock = std::chrono::steady_clock;
    applyViewport(window);
    const auto advanceStart = clock::now();
    if (!m_paused)
    {
      advanceScene((float)elapsed);
      if (m_latencyProbe != nullptr)
      {
        m_latencyProbe->sceneAdvanced(elapsed);
      }
    }
    revealBeforeDraw();
    const auto drawStart = clock::now();
    Artboard::incFrameId();
    renderer->save();
    renderer->transform(viewTransform(window));
    drawTopLevel(m_artboard.get(), renderer);
    renderer->restore();
    drawViews();
    m_frameTimings.advanceMs = std::chrono::duration<double, std::milli>(
                                   drawStart - advanceStart)
                                   .count();
    m_frameTimings.drawMs = std::chrono::duration<double, std::milli>(
                                clock::now() - drawStart)
                                .count();
    m_frameTimings.valid = !m_paused;
  }
  drawOverlay(window, *renderer, m_display->importFactory(), elapsed);
  m_display->endRecordAndSubmit();
}
#else
void SceneView::drawDeferred(evi::Window*, double) {}
#endif

// Renders one frame into target, whichever way the scene normally draws: a
// capture through the deferred display so the file's recorded resources
// resolve, an immediate draw otherwise.
bool SceneView::renderOffscreen(
    evi::Window* target,
    float scale,
    uint32_t clearColor)
{
  revealBeforeDraw();
  Artboard::incFrameId();
  Mat2D transform = viewTransform(target->width(), target->height(), scale);
  return render(
      target,
      clearColor,
      [&](Factory*, Renderer* renderer) {
        startViews();
        renderer->save();
        renderer->transform(transform);
        drawTopLevel(m_artboard.get(), renderer);
        renderer->restore();
        drawViews();
      },
      /*views=*/true);
}

void SceneView::startViews()
{
#ifdef RIVE_CANVAS
  // Asked even with no artboard, so one loaded during a session is not told
  // a second time of what its first hydration told it.
  const bool changed = m_display != nullptr && m_display->pollXRSession();
  if (changed && m_artboard != nullptr)
  {
    m_artboard->xrSessionChanged();
  }
#endif
}

// A headset's wearer points at the panel with a hand or a controller, which
// the scene hears as a mouse over the window that is the panel's surface.
void SceneView::pointViews(evi::Window* window)
{
#ifdef RIVE_CANVAS
  float point[2];
  bool pressed = false;
  const bool over = m_display->headsetPanelPointer(point, &pressed);
  evi::PointerEvent event;
  event.button = evi::PointerButton::Left;
  if (over)
  {
    event.x = point[0] / window->dpiScale();
    event.y = point[1] / window->dpiScale();
    m_headsetPointer = event;
    pointerMove(window, event);
  }
  else
  {
    event = m_headsetPointer;
  }
  // A hand that leaves the panel lets go of it.
  const bool down = over && pressed;
  if (down != m_headsetPressed)
  {
    m_headsetPressed = down;
    if (down)
    {
      m_headsetPressBegan = true;
      pointerDown(window, event);
    }
    else
    {
      pointerUp(window, event);
    }
  }
  if (over != m_headsetOver)
  {
    m_headsetOver = over;
    if (!over)
    {
      pointerExit(window);
    }
  }
#endif
}

void SceneView::selectViews(bool pressed)
{
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    m_display->setSimulatedSelect(pressed);
  }
#endif
}

void SceneView::drawViews()
{
#ifdef RIVE_CANVAS
  if (m_display != nullptr && m_display->hasXR())
  {
    m_artboard->xrDraw();
  }
#endif
}

bool SceneView::hasArtboard(const std::string& name) const
{
  for (size_t i = 0; i < artboardCount(); i++)
  {
    if (artboardNameAt(i) == name)
    {
      return true;
    }
  }
  return false;
}

bool SceneView::drawArtboard(
    const std::string& name,
    Renderer* renderer,
    const AABB& box)
{
  if (m_file == nullptr)
  {
    return false;
  }
  // This is a separate instance (the window icon), not the preview: it
  // draws with real image sizes, and the preview's pending reveal is put
  // back afterwards so its first frame still sees 0x0.
  bool sizesWereHidden = revealImageSizes();
  bool drawn = drawArtboardInstance(name, renderer, box);
  if (sizesWereHidden)
  {
    hideImageSizes();
  }
  return drawn;
}

bool SceneView::drawArtboardInstance(
    const std::string& name,
    Renderer* renderer,
    const AABB& box)
{
  std::unique_ptr<ArtboardInstance> artboard = m_file->artboardNamed(name);
  if (artboard == nullptr)
  {
    return false;
  }
  artboard->displayScale(m_lastScale);
  std::unique_ptr<StateMachineInstance>
      stateMachine = artboard->defaultStateMachine();
  if (stateMachine != nullptr)
  {
    auto viewModelInstance = m_file->createDefaultViewModelInstance(
        artboard.get());
    if (viewModelInstance != nullptr)
    {
      stateMachine->bindViewModelInstance(viewModelInstance);
    }
    else
    {
      stateMachine->bind();
    }
    stateMachine->advanceAndApply(0.0f);
  }
  else
  {
    artboard->advance(0.0f);
  }
  renderer->save();
  renderer->transform(
      computeAlignment(Fit::cover, Alignment::center, box, artboard->bounds()));
  artboard->draw(renderer);
  renderer->restore();
  return true;
}

bool SceneView::render(
    evi::Window* target,
    uint32_t clearColor,
    const std::function<void(Factory*, Renderer*)>& draw,
    bool views)
{
  if (m_gc == nullptr)
  {
    return false;
  }
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    Factory* factory = m_display->importFactory();
    return m_display->capture(
        target,
        clearColor,
        [&](Renderer* renderer) { draw(factory, renderer); },
        views);
  }
#endif

  auto* rc = m_gc->renderContext();
  evi::Frame* frame = target->beginFrame();
  if (frame == nullptr)
  {
    return false;
  }
  bool oreFrameOpen = m_gc->oreContextPtr() != nullptr;
  if (oreFrameOpen)
  {
    m_gc->beginOreFrame(frame);
  }
  rc->beginFrame({
      .renderTargetWidth = frame->width(),
      .renderTargetHeight = frame->height(),
      .loadAction = rive::gpu::LoadAction::clear,
      .clearColor = clearColor,
  });
  RiveRenderer renderer(rc);
  draw(rc, &renderer);
  if (oreFrameOpen)
  {
    m_gc->endOreFrame();
  }
  target->endFrame(frame);
  return true;
}

bool SceneView::captureNextGpuFrame(
    std::function<void(ore::cmd::OreCapture)> done)
{
#ifdef RIVE_CANVAS
  if (m_display != nullptr)
  {
    return m_display->captureNextGpuFrame(std::move(done));
  }
#endif
  return false;
}

bool SceneView::screenshot(
    const std::string& path,
    uint32_t width,
    uint32_t height,
    const CaptureFilter& filter)
{
  if (m_gc == nullptr || m_artboard == nullptr)
  {
    m_log.appendSystem("screenshot: " + unreached("nothing loaded"));
    return false;
  }

  // Match the live window by default so the file is what is on screen.
  // Headless there is none, so the artboard's own bounds are the size.
  bool live = m_window != nullptr && !m_window->isOffscreen();
  float scale = 1.0f;
  if (width == 0 || height == 0)
  {
    if (live)
    {
      width = m_window->width();
      height = sceneHeight(m_window);
      scale = m_window->dpiScale();
    }
    else
    {
      width = (uint32_t)m_artboard->width();
      height = (uint32_t)m_artboard->height();
    }
  }
  if (width == 0 || height == 0)
  {
    m_log.appendSystem("screenshot: empty viewport");
    return false;
  }

  bool reflowed = width != m_lastWidth || height != m_lastHeight ||
                  scale != m_lastScale;
  applyViewport(width, height, scale);

  evi::OffscreenWindowDesc desc;
  desc.width = width;
  desc.height = height;
  auto target = m_gc->createOffscreenWindow(desc);
  if (target == nullptr)
  {
    m_log.appendSystem(
        "screenshot: could not create a " + std::to_string(width) + "x" +
        std::to_string(height) + " target");
    return false;
  }

  bool ok = renderOffscreen(target.get(), scale);
  if (ok && filter != nullptr)
  {
    std::vector<uint8_t> rgba(target->requiredReadbackBytes());
    uint32_t capturedWidth = target->width();
    uint32_t capturedHeight = target->height();
    ok = !rgba.empty() && target->readPixels(rgba.data(), rgba.size()) &&
         filter(rgba, capturedWidth, capturedHeight);
    // The filter may replace the pixels; write only a buffer that
    // matches the size it reports.
    if (ok && (capturedWidth == 0 || capturedHeight == 0 ||
               rgba.size() != (size_t)capturedWidth * capturedHeight * 4))
    {
      m_log.appendSystem("screenshot: filtered capture has the wrong "
                         "size");
      ok = false;
    }
    ok = ok && evi::writePNG(
                   path.c_str(),
                   rgba.data(),
                   capturedWidth,
                   capturedHeight);
  }
  else if (ok)
  {
    ok = evi::captureWindowPNG(target.get(), path.c_str());
  }
  if (reflowed && live)
  {
    // The live window reclaims its own viewport on the next frame.
    // Headless there is nothing to reclaim, and a semantics dump in the
    // same run keeps the viewport the capture used.
    m_lastWidth = 0;
  }
  m_log.appendSystem(ok ? "wrote " + path : "screenshot failed: " + path);
  return ok;
}

bool SceneView::replaceBlob(
    const std::string& name,
    rive::Span<const uint8_t> bytes)
{
  if (m_file == nullptr)
  {
    return false;
  }
  bool replaced = false;
  for (const auto& asset : m_file->assets())
  {
    if (asset->is<rive::BlobAsset>() && asset->name() == name)
    {
      asset->as<rive::BlobAsset>()->replace(bytes);
      replaced = true;
    }
  }
  return replaced;
}

bool SceneView::replaceShader(
    const std::string& name,
    rive::Span<const uint8_t> rstb)
{
  return m_file != nullptr && replaceShaderIn(*m_file, name, rstb);
}

bool SceneView::replaceShaderIn(
    rive::File& file,
    const std::string& name,
    rive::Span<const uint8_t> rstb)
{
  bool replaced = false;
  for (const auto& asset : file.assets())
  {
    if (!asset->is<rive::ShaderAsset>())
    {
      continue;
    }
    auto* shader = asset->as<rive::ShaderAsset>();
    const std::string key = shader->folderPath().empty()
                                ? shader->name()
                                : shader->folderPath() + "/" + shader->name();
    if (key == name && shader->replace(rstb))
    {
      replaced = true;
    }
  }
  return replaced;
}

bool SceneView::debugFrame(evi::Window* target, double elapsed)
{
  if (!m_artboard)
    return false;
  applyViewport(target->width(), target->height(), 1.0f);
  if (!m_paused)
    advanceScene(static_cast<float>(elapsed));
  // Let the editor supply the same preview background in every mode.
  return renderOffscreen(target, 1.0f, 0);
}

bool SceneView::timeFrames(
    evi::Window* target,
    uint32_t frames,
    bool gpuTimes,
    MeasuredFrames& measured)
{
  measured.advanceMs.assign(frames, 0.0);
  measured.renderMs.assign(frames, 0.0);
  // A headless frame replays on this thread, which is where the context
  // resolves the timings.
  std::vector<std::map<std::string, double>>& gpuMs = measured.gpuMs;
  gpuMs.assign(gpuTimes ? frames : 0, {});
#ifdef RIVE_CANVAS
  auto* ore = gpuTimes ? static_cast<ore::Context*>(m_gc->oreContextPtr())
                       : nullptr;
  if (ore != nullptr)
  {
    ore->setGpuPassTimingSink(
        [&gpuMs](
            uint64_t frame,
            const std::vector<ore::Context::GpuPassTiming>& passes) {
          // Tagged from 1; 0 is a frame from before the timed ones.
          if (frame == 0 || frame > gpuMs.size())
          {
            return;
          }
          for (const auto& pass : passes)
          {
            gpuMs[frame - 1][pass.label] += pass.milliseconds;
          }
        });
    ore->setGpuProfiling(true);
  }
#endif
  const float step = 1.0f / 60.0f;
  bool ok = true;
  using clock = std::chrono::steady_clock;
  for (uint32_t i = 0; i < frames && ok; i++)
  {
#ifdef RIVE_CANVAS
    if (ore != nullptr)
    {
      ore->setGpuProfileTag(i + 1);
    }
#endif
    auto t0 = clock::now();
    advanceScene(step);
    auto t1 = clock::now();
    ok = renderOffscreen(target, 1.0f);
    auto t2 = clock::now();
    measured.advanceMs[i] = std::chrono::duration<double, std::milli>(t1 - t0)
                                .count();
    measured.renderMs[i] = std::chrono::duration<double, std::milli>(t2 - t1)
                               .count();
  }
#ifdef RIVE_CANVAS
  if (ore != nullptr)
  {
    ore->flushGpuPassTimings();
    ore->setGpuProfiling(false);
    ore->setGpuProfileTag(0);
    ore->setGpuPassTimingSink(nullptr);
  }
#endif
  return ok;
}

evi::Window* SceneView::frameTarget(uint32_t width, uint32_t height)
{
  if (m_gc == nullptr || m_artboard == nullptr)
  {
    return nullptr;
  }
  if (width == 0 || height == 0)
  {
    width = (uint32_t)m_artboard->width();
    height = (uint32_t)m_artboard->height();
  }
  if (width == 0 || height == 0)
  {
    return nullptr;
  }
  applyViewport(width, height, 1.0f);
  if (m_frameTarget == nullptr || m_frameTarget->width() != width ||
      m_frameTarget->height() != height)
  {
    evi::OffscreenWindowDesc desc;
    desc.width = width;
    desc.height = height;
    desc.readback = false;
    m_frameTarget = m_gc->createOffscreenWindow(desc);
  }
  return m_frameTarget.get();
}

bool SceneView::drawFrames(
    uint32_t frames,
    uint32_t width,
    uint32_t height,
    MeasuredFrames* measured)
{
  evi::Window* target = frameTarget(width, height);
  if (target == nullptr)
  {
    return false;
  }
  if (measured != nullptr)
  {
    return timeFrames(target, frames, /*gpuTimes=*/true, *measured);
  }
  for (uint32_t i = 0; i < frames; i++)
  {
    advanceScene(1.0f / 60.0f);
    if (!renderOffscreen(target, 1.0f))
    {
      return false;
    }
  }
  return true;
}

bool SceneView::drawFrame(uint32_t width, uint32_t height)
{
  evi::Window* target = frameTarget(width, height);
  return target != nullptr && renderOffscreen(target, 1.0f);
}

bool SceneView::bench(uint32_t frames, bool gpuTimes)
{
  if (m_gc == nullptr || m_artboard == nullptr || frames == 0)
  {
    m_log.appendSystem("bench: " + unreached("nothing loaded"));
    return false;
  }
  uint32_t width = (uint32_t)m_artboard->width();
  uint32_t height = (uint32_t)m_artboard->height();
  applyViewport(width, height, 1.0f);

  evi::OffscreenWindowDesc desc;
  desc.width = width;
  desc.height = height;
  auto target = m_gc->createOffscreenWindow(desc);
  if (target == nullptr)
  {
    m_log.appendSystem("bench: could not create a target");
    return false;
  }

  const float step = 1.0f / 60.0f;
  // Long enough for async decodes to land and steady state to settle.
  constexpr uint32_t kWarmupFrames = 300;
  // For whoever attaches a profiler: the build is over from here on.
  m_log.appendSystem(
      "bench: drawing " + std::to_string(kWarmupFrames) +
      " warm-up frames, then timing " + std::to_string(frames));
  for (uint32_t i = 0; i < kWarmupFrames; i++)
  {
    advanceScene(step);
    if (!renderOffscreen(target.get(), 1.0f))
    {
      m_log.appendSystem("bench: offscreen render failed in warmup");
      return false;
    }
  }
#ifdef WITH_RIVE_SCRIPTING_WASM
  // Script timings mean little without the tier that ran them.
  if (m_file != nullptr && !m_file->wasmVMs().empty())
  {
    std::string tiers;
    for (auto& vm : m_file->wasmVMs())
    {
      tiers += (tiers.empty() ? "" : "; ") + tierName(*vm);
    }
    m_log.appendSystem("bench script tier: " + tiers);
  }
#endif
  uint32_t pagesBefore = wasmPages();
  MeasuredFrames measured;
  if (!timeFrames(target.get(), frames, gpuTimes, measured))
  {
    m_log.appendSystem("bench: offscreen render failed mid-run");
    return false;
  }
  uint32_t pagesAfter = wasmPages();

  char line[512];
  for (const std::vector<double>* series :
       {&measured.advanceMs, &measured.renderMs})
  {
    Spread spread = spreadOf(*series);
    snprintf(
        line,
        sizeof(line),
        "bench %s: mean %.3fms p50 %.3fms p95 %.3fms max %.3fms",
        series == &measured.advanceMs ? "advance" : "render",
        spread.mean,
        spread.p50,
        spread.p95,
        spread.max);
    m_log.appendSystem(line);
  }
  snprintf(
      line,
      sizeof(line),
      "bench memory: %u -> %u wasm pages (%+d) over %u frames",
      pagesBefore,
      pagesAfter,
      (int)pagesAfter - (int)pagesBefore,
      frames);
  m_log.appendSystem(line);
  if (!gpuTimes)
  {
    return true;
  }
  auto passes = gpuPassSpreads(measured.gpuMs);
  if (passes.empty())
  {
    m_log.appendSystem(
        "bench gpu: no pass was timed; the scripts drew none, or this "
        "backend does not time passes");
  }
  // The low percentile is the pass with the GPU at full clock, which is what
  // compares between runs.
  for (const auto& pass : passes)
  {
    snprintf(
        line,
        sizeof(line),
        "bench gpu %s: p10 %.3fms p50 %.3fms over %zu frames",
        pass.first.c_str(),
        pass.second.p10,
        pass.second.p50,
        pass.second.count);
    m_log.appendSystem(line);
  }
  return true;
}

uint32_t SceneView::wasmPages() const
{
  uint32_t pages = 0;
#ifdef WITH_RIVE_SCRIPTING_WASM
  if (m_file != nullptr)
  {
    for (auto& vm : m_file->wasmVMs())
    {
      pages += vm->memoryPages();
    }
  }
#endif
  return pages;
}

void SceneView::setDataOverrides(
    std::vector<std::pair<std::string, std::string>> overrides)
{
  m_dataOverrides = std::move(overrides);
}

// bind() completes a slot for every global, so these exist by now whether
// or not a host set one.
void SceneView::bindGlobalRuntimes()
{
  m_globalRuntimes.clear();
  if (m_file == nullptr || m_stateMachine == nullptr)
  {
    return;
  }
  for (const std::string& name : m_file->globalViewModelNames())
  {
    auto instance = m_stateMachine->globalViewModelInstance(name);
    if (instance != nullptr)
    {
      m_globalRuntimes.emplace_back(
          name,
          make_rcp<ViewModelInstanceRuntime>(instance));
    }
  }
}

constexpr std::string_view kGlobals = "globals/";

static bool namesGlobal(const std::string& path)
{
  return path.compare(0, kGlobals.size(), kGlobals) == 0;
}

// A global's instance and a list's rows stay in the scene's process, where
// a lane's mirror does not reach.
static bool pastMirror(const std::string& path)
{
  return namesGlobal(path) || path.find('[') != std::string::npos;
}

bool SceneView::isolates() const
{
  return LanePreview::available() && !overridesPastMirror();
}

bool SceneView::overridesPastMirror() const
{
  for (const auto& [path, value] : m_dataOverrides)
  {
    if (pastMirror(path))
    {
      return true;
    }
  }
  return false;
}

void SceneView::applyDataOverrides(ViewModelInstanceRuntime* runtime)
{
  m_dataOverrideErrors.clear();
  for (const auto& [path, value] : m_dataOverrides)
  {
    std::string error = assignData(runtime, path, value);
    if (!error.empty())
    {
      m_dataOverrideErrors.push_back(path + ": " + error);
      continue;
    }
    m_log.appendSystem("data: " + path + " = " + value);
  }
}

std::string SceneView::assignData(
    ViewModelInstanceRuntime* bound,
    const std::string& path,
    const std::string& value)
{
  if (namesGlobal(path))
  {
    size_t slash = path.find('/', kGlobals.size());
    std::string name = path.substr(
        kGlobals.size(),
        slash == std::string::npos ? std::string::npos
                                   : slash - kGlobals.size());
    for (const auto& [global, runtime] : m_globalRuntimes)
    {
      if (global == name)
      {
        return slash == std::string::npos
                   ? "name a property of the global " + name
                   : assignDataValue(
                         runtime.get(),
                         path.substr(slash + 1),
                         value);
      }
    }
  }
  if (isolated() && pastMirror(path))
  {
    return unreached("");
  }
  if (bound == nullptr)
  {
    return "no view model is bound to this artboard";
  }
  return assignDataValue(bound, path, value);
}

void SceneView::setWindowChrome(float titleBarHeight, float controlsWidth)
{
  if (titleBarHeight == m_chromeTitleBarHeight &&
      controlsWidth == m_chromeControlsWidth)
  {
    return;
  }
  m_chromeTitleBarHeight = titleBarHeight;
  m_chromeControlsWidth = controlsWidth;
  applyWindowChrome();
}

void SceneView::applyWindowChrome()
{
  if (m_viewModelRuntime == nullptr)
  {
    return;
  }
  // Declaring the properties is how a scene opts in; a scene without them
  // is left alone, and nothing is logged for the common case.
  if (auto* number = m_viewModelRuntime->propertyNumber("titleBarHeight"))
  {
    number->value(m_chromeTitleBarHeight);
  }
  if (auto* number = m_viewModelRuntime->propertyNumber(
          "titleBarControlsWidth"))
  {
    number->value(m_chromeControlsWidth);
  }
}

bool SceneView::injectPointer(const std::string& kind, Vec2D position)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem(
        "pointer: " + unreached("no state machine to receive it"));
    return false;
  }
  // A gesture is only seen when the machine next runs, so step between the
  // events rather than delivering them all into one frame.
  auto move = [this, position]() {
    m_stateMachine->pointerMove(position, m_replayClock);
  };
  auto down = [this, position]() { m_stateMachine->pointerDown(position); };
  auto up = [this, position]() { m_stateMachine->pointerUp(position); };
  if (kind == "move")
  {
    injectEvent(move);
  }
  else if (kind == "down")
  {
    injectEvent(down);
  }
  else if (kind == "up")
  {
    injectEvent(up);
  }
  else if (kind == "exit")
  {
    // What a window reports when the pointer leaves it, so a scene's
    // exit listeners and pointerExit hooks can be driven headlessly.
    injectEvent([this, position]() { m_stateMachine->pointerExit(position); });
  }
  else if (kind == "click")
  {
    // Move first: a listener that opens on enter needs the pointer to
    // arrive before it is pressed.
    injectEvent(move);
    injectFrame();
    injectEvent(down);
    injectFrame();
    injectEvent(up);
  }
  else
  {
    m_log.appendSystem("pointer: unknown gesture \"" + kind + "\"");
    return false;
  }
  injectFrame();
  return true;
}

namespace
{
// A headless run has no reason to pretend to be two pads.
constexpr int32_t kSyntheticDeviceId = 1;
// A window has real pads too, which hosts number from 1 up, so its
// synthetic pad takes an id far above them rather than borrowing one.
constexpr int32_t kLiveSyntheticDeviceId = 0x7FFF0001;
} // namespace

int32_t SceneView::syntheticDeviceId() const
{
  return m_liveInjection ? kLiveSyntheticDeviceId : kSyntheticDeviceId;
}

std::string SceneView::setDataValue(
    const std::string& path,
    const std::string& value)
{
  std::string error = assignData(m_viewModelRuntime.get(), path, value);
  if (!error.empty())
  {
    return error;
  }
  m_log.appendSystem("data: " + path + " = " + value + " (mid-run)");
  // One frame, the rule the injectors follow: binds and the machine only
  // see the change when the scene next runs. The value itself is written
  // now, so a live window's next frame shows it.
  injectFrame();
  return "";
}

bool SceneView::injectKey(
    const std::string& phase,
    uint32_t key,
    uint32_t modifiers)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem("key: " + unreached("no state machine to receive it"));
    return false;
  }
  const bool isDown = phase == "down";
  const bool isRepeat = phase == "repeat";
  const bool isUp = phase == "up";
  const bool isPress = phase == "press";
  if (!isDown && !isRepeat && !isUp && !isPress)
  {
    m_log.appendSystem("key: unknown phase \"" + phase + "\"");
    return false;
  }

  // An unclaimed Tab moves focus, so it needs none to start from.
  settleFocus(static_cast<Key>(key) == Key::tab ? nullptr : "key");

  // The window's own dispatch, so Tab moves focus here as it does there.
  evi::KeyboardEvent event;
  event.key = static_cast<evi::KeyCode>(key);
  event.modifiers = static_cast<evi::ModifierKeys>(modifiers);
  // One frame per event, the same rule the pointer and gamepad injectors
  // follow: the machine only sees an event when it next runs.
  if (isDown || isPress)
  {
    injectEvent([this, event]() { deliverKey(event, true); });
    injectFrame();
  }
  if (isRepeat)
  {
    event.isRepeat = true;
    injectEvent([this, event]() { deliverKey(event, true); });
    injectFrame();
  }
  if (isUp || isPress)
  {
    injectEvent([this, event]() { deliverKey(event, false); });
    injectFrame();
  }
  return true;
}

bool SceneView::injectText(const std::string& text)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem("text: " + unreached("no state machine to receive it"));
    return false;
  }
  settleFocus("text");
  injectEvent([this, text]() { m_stateMachine->textInput(text); });
  injectFrame();
  return true;
}

void SceneView::settleFocus(const char* what)
{
  // Focus that lands on a frame after load would miss an event injected
  // straight away, so the first one into an unfocused scene settles one
  // frame. Once only: a scene that stays unfocused gets no more.
  if (!m_keySettled)
  {
    m_keySettled = true;
    if (!m_stateMachine->focusState().hasFocus)
    {
      injectFrame();
    }
  }
  // Said out loud, because the symptom is otherwise identical to a listener
  // whose filter did not match, and the fix is entirely different.
  if (what != nullptr && !m_stateMachine->focusState().hasFocus)
  {
    m_log.appendSystem(
        std::string(what) +
        ": nothing is focused, so no listener will see this. The file "
        "needs a FocusData on the listener's target and something to "
        "focus it");
  }
}

bool SceneView::injectGamepad(
    const std::string& kind,
    uint8_t index,
    float value)
{
  if (m_stateMachine == nullptr && m_lanePreview == nullptr)
  {
    m_log.appendSystem("gamepad: no state machine to receive it");
    return false;
  }
  // Everything is validated before anything is dispatched. Rejecting after
  // the implicit connect below would leave a pad plugged in on behalf of an
  // event that was refused -- enough on its own to fire a `connected`
  // listener for an input that never happened.
  const bool isButton = kind == "button";
  const bool isAxis = kind == "axis";
  const bool isConnect = kind == "connect";
  const bool isDisconnect = kind == "disconnect";
  if (!isButton && !isAxis && !isConnect && !isDisconnect)
  {
    m_log.appendSystem("gamepad: unknown kind \"" + kind + "\"");
    return false;
  }
  if ((isButton || isAxis) &&
      index >= (isButton ? evi::kGamepadStandardButtonCount
                         : evi::kGamepadStandardAxisCount))
  {
    m_log.appendSystem(
        "gamepad: " + kind + " index " + std::to_string(index) +
        " is out of range");
    return false;
  }
  const int32_t padId = syntheticDeviceId();
  // While frames are queued, a connect or disconnect among them has not
  // happened yet, so the state they leave behind is the one to check.
  const bool connected = m_liveInjection && pendingInjection() > 0
                             ? m_padProjected
                             : m_gamepads.find(padId) != m_gamepads.end();
  if (isDisconnect && !connected)
  {
    m_log.appendSystem("gamepad: disconnect with nothing connected");
    return false;
  }

  // Connect implicitly: the runtime rejects an update for a device it has
  // never seen, and making the caller remember --gamepad=connect would turn
  // a missing flag into the silent no-event this feature exists to remove.
  if (!connected && !isDisconnect)
  {
    evi::GamepadInfo info;
    info.deviceId = padId;
    info.buttonCount = evi::kGamepadStandardButtonCount;
    info.axisCount = evi::kGamepadStandardAxisCount;
    injectEvent([this, info]() { gamepadConnected(info); });
  }

  if (isDisconnect)
  {
    injectEvent([this, padId]() { gamepadDisconnected(padId); });
  }
  else if (isButton || isAxis)
  {
    evi::GamepadInputEvent event;
    event.deviceId = padId;
    event.kind = isButton ? evi::GamepadInputKind::button
                          : evi::GamepadInputKind::axis;
    event.index = index;
    event.value = value;
    injectEvent([this, event]() { gamepadInput(event); });
  }
  m_padProjected = !isDisconnect;
  // Step per event, as injectPointer does: a state machine only sees an
  // input when it next runs.
  injectFrame();
  return true;
}

bool SceneView::injectDrag(Vec2D from, Vec2D to, uint32_t steps)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem(
        "pointer: " + unreached("no state machine to receive it"));
    return false;
  }
  if (steps == 0)
  {
    steps = 1;
  }
  injectEvent(
      [this, from]() { m_stateMachine->pointerMove(from, m_replayClock); });
  injectFrame();
  injectEvent([this, from]() { m_stateMachine->pointerDown(from); });
  injectFrame();
  for (uint32_t i = 1; i <= steps; i++)
  {
    float t = (float)i / (float)steps;
    Vec2D at(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t);
    injectEvent(
        [this, at]() { m_stateMachine->pointerMove(at, m_replayClock); });
    injectFrame();
  }
  injectEvent([this, to]() { m_stateMachine->pointerUp(to); });
  injectFrame();
  return true;
}

bool SceneView::injectTouch(
    const std::string& kind,
    Vec2D position,
    int pointerId)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem("touch: " + unreached("no state machine to receive it"));
    return false;
  }
  const bool isDown = kind == "down";
  const bool isMove = kind == "move";
  const bool isUp = kind == "up";
  const bool isTap = kind == "tap";
  if (!isDown && !isMove && !isUp && !isTap)
  {
    // `click` and `exit` are the mouse's; a finger taps, and its lift is
    // its exit.
    m_log.appendSystem(
        "touch: unknown gesture \"" + kind +
        "\"; use down, move, up, tap or drag");
    return false;
  }
  if (isDown || isTap)
  {
    injectEvent(
        [this, position, pointerId]() { landFinger(position, pointerId); });
    injectFrame();
  }
  if (isMove)
  {
    injectEvent([this, position, pointerId]() {
      m_stateMachine->pointerMove(position, m_replayClock, pointerId);
    });
    injectFrame();
  }
  if (isUp || isTap)
  {
    injectEvent(
        [this, position, pointerId]() { liftFinger(position, pointerId); });
    injectFrame();
  }
  return true;
}

bool SceneView::injectTouchDrag(
    const std::vector<std::pair<Vec2D, Vec2D>>& fingers,
    uint32_t steps,
    int firstPointerId)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem("touch: " + unreached("no state machine to receive it"));
    return false;
  }
  if (steps == 0)
  {
    steps = 1;
  }
  // A frame between two fingers' moves would have each hold still while
  // the other moved, which is not a pinch, so a frame carries every
  // finger's event before it advances.
  for (size_t i = 0; i < fingers.size(); i++)
  {
    Vec2D at = fingers[i].first;
    int id = firstPointerId + (int)i;
    injectEvent([this, at, id]() { landFinger(at, id); });
  }
  injectFrame();
  for (uint32_t s = 1; s <= steps; s++)
  {
    float t = (float)s / (float)steps;
    for (size_t i = 0; i < fingers.size(); i++)
    {
      Vec2D at = Vec2D::lerp(fingers[i].first, fingers[i].second, t);
      int id = firstPointerId + (int)i;
      injectEvent([this, at, id]() {
        m_stateMachine->pointerMove(at, m_replayClock, id);
      });
    }
    injectFrame();
  }
  for (size_t i = 0; i < fingers.size(); i++)
  {
    Vec2D at = fingers[i].second;
    int id = firstPointerId + (int)i;
    injectEvent([this, at, id]() { liftFinger(at, id); });
  }
  injectFrame();
  return true;
}

bool SceneView::injectScroll(
    const std::string& kind,
    Vec2D position,
    Vec2D delta,
    uint32_t count)
{
  if (m_stateMachine == nullptr)
  {
    m_log.appendSystem(
        kind + ": " + unreached("no state machine to receive it"));
    return false;
  }
  const bool precise = kind == "trackpad";
  if (!precise && kind != "wheel")
  {
    m_log.appendSystem("scroll: unknown gesture \"" + kind + "\"");
    return false;
  }
  if (count == 0)
  {
    count = 1;
  }
  injectEvent([this, position]() {
    m_stateMachine->pointerMove(position, m_replayClock);
  });
  injectFrame();

  ScrollEvent event;
  event.precise = precise;
  if (precise)
  {
    // Fingers on the pad, no travel yet: what stops a fling still coasting
    // from an earlier swipe.
    event.phase = ScrollPhase::begin;
    injectEvent([this, position, event]() {
      m_stateMachine->pointerScroll(position, event, m_replayClock);
    });
  }
  // Shared with the queued events, which a live window delivers later.
  auto taken = std::make_shared<bool>(false);
  event.phase = ScrollPhase::update;
  event.delta = delta * (1.0f / (float)count);
  for (uint32_t i = 0; i < count; i++)
  {
    injectEvent([this, position, event, taken]() {
      *taken = m_stateMachine->pointerScroll(position, event, m_replayClock) !=
                   HitResult::none ||
               *taken;
    });
    injectFrame();
  }
  if (precise)
  {
    // The fingers lift. Nothing generates momentum here, so the runtime
    // flings from the velocity the replay clock gave the swipe, the same
    // throw on any machine.
    event.phase = ScrollPhase::end;
    event.delta = Vec2D();
    injectEvent([this, position, event]() {
      m_stateMachine->pointerScroll(position, event, m_replayClock);
    });
    injectFrame();
  }
  // Said out loud, as a key with nothing focused is: otherwise the capture
  // just shows a list that did not move. Queued too, so a live window says
  // it once the scroll has actually run.
  auto report = [this, kind, position, taken]() {
    if (*taken)
    {
      return;
    }
    char where[64];
    snprintf(where, sizeof(where), "%g,%g", position.x, position.y);
    m_log.appendSystem(
        kind + ": nothing at " + where +
        " scrolled. No scroll view under it can move "
        "that way, or its wheelInteractive is off");
  };
  if (m_liveInjection)
  {
    // Rides on the last frame queued, after the scroll events in it.
    m_injectSteps.back().push_back(report);
  }
  else
  {
    report();
  }
  return true;
}

void SceneView::setViewport(uint32_t width, uint32_t height)
{
  if (m_artboard == nullptr)
  {
    return;
  }
  // No size: the one a capture would default to (see render).
  if (width == 0 || height == 0)
  {
    if (m_window != nullptr && !m_window->isOffscreen())
    {
      applyViewport(m_window);
      return;
    }
    width = (uint32_t)m_artboard->width();
    height = (uint32_t)m_artboard->height();
  }
  if (width == 0 || height == 0)
  {
    return;
  }
  applyViewport(width, height, 1.0f);
}

bool SceneView::injectSemanticAction(
    const std::string& type,
    const std::string& label)
{
  if (m_stateMachine == nullptr || m_semantics == nullptr)
  {
    m_log.appendSystem(
        "semantic action: " + unreached("no state machine to receive it"));
    return false;
  }
  SemanticActionType action;
  if (!cli::parseSemanticActionType(type, action))
  {
    m_log.appendSystem(
        "semantic action: unknown type \"" + type +
        "\"; use tap, increase or decrease");
    return false;
  }
  std::string error;
  if (m_liveInjection)
  {
    // Checked now, so the command can answer, but fired when its frame
    // plays: queued with the events before it, not ahead of them.
    uint32_t node = 0;
    if (!cli::findSemanticTarget(
            *m_stateMachine,
            *m_semantics,
            label,
            node,
            error))
    {
      m_log.appendSystem("semantic action: " + error);
      return false;
    }
    injectEvent([this, action, label]() {
      std::string late;
      if (m_semantics != nullptr && !cli::queueSemanticAction(
                                        *m_stateMachine,
                                        *m_semantics,
                                        action,
                                        label,
                                        late))
      {
        m_log.appendSystem("semantic action: " + late);
      }
    });
  }
  else if (!cli::queueSemanticAction(
               *m_stateMachine,
               *m_semantics,
               action,
               label,
               error))
  {
    m_log.appendSystem("semantic action: " + error);
    return false;
  }
  // One frame dispatches the action to the listener; a second lets
  // whatever that listener changed (a trigger a host reacts to) land, the
  // way a click's down and up each get a frame.
  injectFrame();
  injectFrame();
  return true;
}

void SceneView::advanceFrames(uint32_t frames)
{
  for (uint32_t i = 0; i < frames; i++)
  {
    advanceScene(1.0f / 60.0f);
  }
}

void SceneView::advancePartialFrame(float seconds)
{
  if (seconds > 0.0f)
  {
    advanceScene(seconds);
  }
}

bool SceneView::captureSemantics(uint32_t width, uint32_t height)
{
  if (m_artboard == nullptr || m_stateMachine == nullptr ||
      m_semantics == nullptr)
  {
    m_log.appendSystem(
        "semantics: " + unreached("nothing loaded, or no state machine"));
    return false;
  }
  if (width == 0 || height == 0)
  {
    width = (uint32_t)m_artboard->width();
    height = (uint32_t)m_artboard->height();
  }
  if (width != m_lastWidth || height != m_lastHeight)
  {
    applyViewport(width, height, 1.0f);
  }
  // A semantics-only capture never draws, so reveal here too: bounds that
  // depend on an image's size must not read 0x0.
  revealBeforeDraw();
  cli::drainSemantics(*m_stateMachine, *m_semantics);
  return true;
}

// A runtime's first frame advances by zero, which enters each layer's first
// state, after the host sizes the artboard. Taken at the first viewport or
// advance, so entry sees the layout size and --advance=N lands N frames in.
void SceneView::takeFirstFrame()
{
  if (!m_firstFramePending)
  {
    return;
  }
  m_firstFramePending = false;
  if (m_stateMachine != nullptr)
  {
    m_stateMachine->advanceAndApply(0.0f);
  }
  else if (m_animation != nullptr)
  {
    m_animation->advanceAndApply(0.0f);
  }
  settleLanes();
}

bool SceneView::stoppedWhileHidden() const
{
  bool hidden = m_window != nullptr && !m_window->isOffscreen() &&
                !m_window->isVisible();
  return hidden && m_hiddenFrameRate <= 0.0f;
}

bool SceneView::advancing() const { return !m_paused && !stoppedWhileHidden(); }

void SceneView::dropInjection()
{
  if (!m_injectSteps.empty() || !m_injectOpen.empty())
  {
    m_injectionDrops++;
  }
  m_injectSteps.clear();
  m_injectOpen.clear();
  // A connect or disconnect that was queued never happened, so the pad is
  // as it is now, not as the queue would have left it.
  m_padProjected = m_gamepads.find(syntheticDeviceId()) != m_gamepads.end();
}

void SceneView::injectEvent(std::function<void()> event)
{
  if (m_liveInjection)
  {
    m_injectOpen.push_back(std::move(event));
    return;
  }
  event();
}

void SceneView::injectFrame()
{
  if (m_liveInjection)
  {
    // An empty frame is still a frame: a wait, such as the one after a
    // data write or between a semantic action and what it changes.
    m_injectSteps.push_back(std::move(m_injectOpen));
    m_injectOpen.clear();
    return;
  }
  advanceScene(1.0f / 60.0f);
}

// One queued frame's events, delivered ahead of the advance that lets the
// machine see them: the order a headless injector's event-then-step has.
void SceneView::playInjectedFrame()
{
  if (m_injectSteps.empty())
  {
    if (m_injectOpen.empty())
    {
      return;
    }
    // Events no injectFrame closed still go, rather than waiting forever.
    m_injectSteps.push_back(std::move(m_injectOpen));
    m_injectOpen.clear();
  }
  std::vector<std::function<void()>> frame = std::move(m_injectSteps.front());
  m_injectSteps.pop_front();
  if (m_stateMachine == nullptr && m_lanePreview == nullptr)
  {
    return;
  }
  for (auto& event : frame)
  {
    event();
  }
}

void SceneView::advanceScene(float elapsed)
{
  if (m_lanePreview != nullptr)
  {
    if (elapsed > 0.0f)
    {
      playInjectedFrame();
    }
    m_replayClock += elapsed;
    m_framesAdvanced++;
    m_lanePreview->advance(elapsed);
    syncPointerLock();
    if (m_advancedCallback)
    {
      m_advancedCallback(elapsed);
    }
    pollCursor();
    return;
  }
  // A build with no artboards still loads, with nothing to show. An advance
  // asked of it, from --advance or a --commands step, has nothing to move.
  if (m_artboard == nullptr)
  {
    return;
  }
  // Only an advance that moves time plays a queued frame. A paced window
  // steps by whole refreshes, so a frame that comes early advances by zero,
  // and scripts may skip such a frame: a write it carried would be
  // overwritten by the next before anything read it.
  if (elapsed > 0.0f)
  {
    playInjectedFrame();
  }
  takeFirstFrame();
  m_replayClock += elapsed;
  m_framesAdvanced++;
#ifdef WITH_RIVE_SCRIPTING_WASM
  if (m_file != nullptr)
  {
    // Frame-arena rewind and handle reap for opted-in modules, and the
    // one-time leak warnings for the rest.
    if (const char* warning = m_file->frameBoundary())
    {
      m_log.appendSystem(warning);
      m_scriptWarning = m_scriptWarning || hasFrameWarning(warning);
    }
  }
#endif
  if (m_stateMachine != nullptr)
  {
    m_stateMachine->advanceAndApply(elapsed);
    syncPointerLock();
  }
  else if (m_animation != nullptr)
  {
    m_animation->advanceAndApply(elapsed);
  }
  else
  {
    m_artboard->advance(elapsed);
  }
  // The first frame has advanced on 0x0 images; from here on everything
  // sees the real size, with layout settled against it. Before the sampler
  // below, so a frame it records is never the stale 0x0 layout. Every draw
  // reveals too, so a capture with no advance at all still shows its
  // images.
  if (revealImageSizes())
  {
    settleAfterReveal(m_artboard.get());
  }
  // After the scene has moved, so a sampler sees the frame that just ran.
  // Here rather than in the caller's loop because gestures advance frames
  // of their own.
  if (m_advancedCallback)
  {
    m_advancedCallback(elapsed);
  }
  pollCursor();
  settleLanes();
#ifdef WITH_RIVE_SCRIPTING_WASM
  // After the lanes settle, so what a worker made for this frame is heard.
  if (m_audioCapture != nullptr && m_file != nullptr)
  {
    m_audioCapture->pull(*m_file, elapsed);
    // Workers the processors woke would otherwise race the next frame.
    settleLanes();
  }
#endif
}

void SceneView::settleLanes()
{
#ifdef WITH_RIVE_SCRIPTING_WASM
  if (!m_settleLanes || m_file == nullptr)
  {
    return;
  }
  auto report = std::min(m_settleReport, m_settlePatience);
  if (cli::settleLanes(*m_file, report))
  {
    return;
  }
  auto seconds = [](std::chrono::milliseconds time) {
    char text[32];
    snprintf(text, sizeof(text), "%g s", time.count() / 1000.0);
    return std::string(text);
  };
  std::string frame = "frame " + std::to_string(m_framesAdvanced);
  if (report < m_settlePatience)
  {
    m_log.appendSystem(
        frame + " is still waiting for script " + cli::busyLanes(*m_file) +
        " after " + seconds(report));
    if (cli::settleLanes(*m_file, m_settlePatience - report))
    {
      return;
    }
  }
  m_settleLanes = false;
  m_settleWarning = "script " + cli::busyLanes(*m_file) +
                    " did not settle within " + seconds(m_settlePatience) +
                    " at " + frame +
                    ", so the frames from here on no longer wait for them "
                    "and the capture may differ between runs";
  m_log.appendSystem(m_settleWarning);
  m_settleParked = logParkedWorkers();
#endif
}

std::vector<std::string> SceneView::logParkedWorkers()
{
  std::vector<std::string> lines;
#ifdef WITH_RIVE_SCRIPTING_WASM
  if (m_file != nullptr)
  {
    lines = cli::parkedWorkers(*m_file);
  }
  for (const std::string& line : lines)
  {
    m_log.appendSystem(line);
  }
#endif
  return lines;
}

#ifdef WITH_RIVE_SCRIPTING_WASM
void SceneView::captureAudio(const ProcessorFormat& format)
{
  m_audioCapture = std::make_unique<AudioCapture>(format);
}
#endif

void SceneView::hideImageSizes()
{
  for (const auto& asset : m_file->assets())
  {
    if (!asset->is<ImageAsset>())
    {
      continue;
    }
    auto* image = asset->as<ImageAsset>();
    if (RenderImage* renderImage = image->renderImage())
    {
      renderImage->hideSize();
      image->renderImage(ref_rcp(renderImage));
      m_imageSizesHidden = true;
    }
  }
}

bool SceneView::revealImageSizes()
{
  if (!m_imageSizesHidden || m_file == nullptr)
  {
    return false;
  }
  m_imageSizesHidden = false;
  for (const auto& asset : m_file->assets())
  {
    if (!asset->is<ImageAsset>())
    {
      continue;
    }
    auto* image = asset->as<ImageAsset>();
    if (RenderImage* renderImage = image->renderImage())
    {
      renderImage->revealSize();
      // Tells the images and scripts drawing it, as a web decode does.
      image->renderImage(ref_rcp(renderImage));
    }
  }
  return true;
}

// Before the view transform and the draw, after any advance: the advance
// that just ran saw 0x0 images, and everything from here sees real sizes
// with layout settled against them.
void SceneView::revealBeforeDraw()
{
  if (revealImageSizes())
  {
    settleAfterReveal(m_artboard.get());
  }
}

void SceneView::setCursorProperty(const std::string& path)
{
  if (path == m_cursorProperty)
  {
    return;
  }
  m_cursorProperty = path;
  m_cursorWarned.clear();
  if (m_artboard != nullptr)
  {
    resolveCursorProperty();
    pollCursor();
  }
}

void SceneView::setCursorRequest(evi::CursorShape shape)
{
  if (shape == m_cursorRequest)
  {
    return;
  }
  m_cursorRequest = shape;
  if (m_cursorCallback)
  {
    m_cursorCallback(shape);
  }
}

void SceneView::setPointerLockCallback(PointerLockCallback callback)
{
  m_pointerLockCallback = std::move(callback);
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->canLockPointer(m_pointerLockCallback != nullptr);
  }
  else if (m_stateMachine != nullptr)
  {
    m_stateMachine->canLockPointer(m_pointerLockCallback != nullptr);
  }
}

void SceneView::syncPointerLock()
{
  const bool wanted = m_lanePreview != nullptr
                          ? m_lanePreview->pointerLockWanted()
                          : m_stateMachine != nullptr &&
                                m_stateMachine->pointerLockState().wanted;
  if (wanted == m_pointerLocked || !m_pointerLockCallback)
  {
    return;
  }
  const bool unadjusted = m_lanePreview != nullptr
                              ? m_lanePreview->pointerLockUnadjusted()
                              : m_stateMachine != nullptr &&
                                    m_stateMachine->pointerLockState()
                                        .unadjusted;
  m_pointerLocked = m_pointerLockCallback(wanted, unadjusted) && wanted;
  if (wanted)
  {
    answerPointerLock(m_pointerLocked);
  }
}

void SceneView::answerPointerLock(bool locked)
{
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->pointerLockChanged(locked);
  }
  else
  {
    m_stateMachine->pointerLockChanged(locked);
  }
}

void SceneView::syncDeviceScale(evi::Window* window)
{
  if (window == nullptr && !m_embed.active)
  {
    return;
  }
  Mat2D view = viewTransform(window);
  Vec2D scale(view.xx(), view.yy());
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->deviceScale(scale);
  }
  else
  {
    m_stateMachine->deviceScale(scale);
  }
}

void SceneView::releasePointerLock()
{
  if (m_pointerLocked)
  {
    answerPointerLock(false);
    syncPointerLock();
  }
}

void SceneView::resolveCursorProperty()
{
  m_cursorKind = CursorKind::none;
  m_cursorHasValue = false;
  if (m_cursorProperty.empty())
  {
    setCursorRequest(evi::CursorShape::arrow);
    return;
  }
  ViewModelInstanceRuntime* runtime = m_viewModelRuntime.get();
  std::string problem;
  if (runtime == nullptr)
  {
    problem = "no view model is bound to this artboard";
  }
  else if (runtime->propertyString(m_cursorProperty) != nullptr)
  {
    m_cursorKind = CursorKind::string;
  }
  else if (runtime->propertyEnum(m_cursorProperty) != nullptr)
  {
    m_cursorKind = CursorKind::enumType;
  }
  else if (runtime->property(m_cursorProperty) != nullptr)
  {
    // Resolves to something, just not a type that holds a name: a
    // number, list, asset, artboard and so on.
    problem = "not a string or enum property";
  }
  else
  {
    problem = "no property at this path";
  }
  if (!problem.empty())
  {
    m_log.appendSystem(
        "cursor: " + m_cursorProperty + ": " + problem + "; the arrow stays");
    setCursorRequest(evi::CursorShape::arrow);
  }
}

void SceneView::pollCursor()
{
  ViewModelInstanceRuntime* runtime = m_viewModelRuntime.get();
  if (m_cursorKind == CursorKind::none || runtime == nullptr)
  {
    return;
  }
  std::string value;
  if (m_cursorKind == CursorKind::string)
  {
    auto* property = runtime->propertyString(m_cursorProperty);
    if (property == nullptr)
    {
      return;
    }
    value = property->value();
  }
  else
  {
    auto* property = runtime->propertyEnum(m_cursorProperty);
    if (property == nullptr)
    {
      return;
    }
    value = property->value();
  }
  if (m_cursorHasValue && value == m_cursorLastValue)
  {
    return;
  }
  m_cursorHasValue = true;
  m_cursorLastValue = value;
  evi::CursorShape shape = evi::CursorShape::arrow;
  if (!parseCursorName(value, shape) && m_cursorWarned.insert(value).second)
  {
    m_log.appendSystem(
        "cursor: " + m_cursorProperty + " = \"" + value +
        "\" is not a cursor; the arrow shows. One of: " + cursorNames());
  }
  setCursorRequest(shape);
}

static void reportAudioEvent(AudioEvent* event, SceneEventSink& sink);

// Opens urls from reported events: OpenUrlEvent carries a static url, a "url"
// string custom property can be data bound for dynamic ones. Also reports what
// each AudioEvent did: a sound that played and one that did not are the same
// silence in a screenshot.
//
// Pushed, not polled. applyEvents hands the first batch to notifyEventListeners
// and clears it, keeping only what later iterations report -- so an event fired
// by a listener, which is how urls and sounds are normally fired, is gone by
// the time the advance returns. Polling reportedEventCount() here opened no
// urls at all. Covers the state machine path only; Audio.play() from a script
// reports no event.
void reportSceneEvents(
    const std::vector<EventReport>& events,
    NestedArtboard* context,
    SceneEventSink& sink)
{
  for (const auto& report : events)
  {
    Event* event = report.event();
    if (event == nullptr)
    {
      continue;
    }
    // A plain event does nothing in the player, so the log line is the
    // only sign it fired: without one, a keyed event looks the same as one
    // nothing fires.
    if (!event->is<OpenUrlEvent>() && !event->is<AudioEvent>())
    {
      sink.eventLine(
          "event " + event->name() +
          (context != nullptr ? " (in " + context->name() + ")" : ""));
    }
    std::string url;
    if (event->is<OpenUrlEvent>())
    {
      url = event->as<OpenUrlEvent>()->url();
    }
    else
    {
      for (auto child : event->children())
      {
        if (child->is<CustomPropertyString>() && child->name() == "url")
        {
          url = child->as<CustomPropertyString>()->propertyValue();
          break;
        }
      }
    }
    if (!url.empty())
    {
      sink.eventUrl(url);
    }

    if (event->is<AudioEvent>())
    {
      reportAudioEvent(event->as<AudioEvent>(), sink);
    }
  }
}

// Mirrors the checks in AudioEvent::play(), which returns void and gives no
// indication of which one stopped it.
//
// This runs *before* play() does: notifyEventListeners walks the state machine
// listeners, then bubbles to nested listeners -- us -- and only then loops the
// events calling play(). So the failures below are exact, because nothing
// mutates between the two loops, but the last line cannot claim a sound was
// created. Past these checks play() can still find no engine, and
// AudioEngine::play() has null returns of its own. It reports a trigger.
static void reportAudioEvent(AudioEvent* event, SceneEventSink& sink)
{
  // Qualified: under TESTING, AudioEvent declares its own asset() returning
  // AudioAsset*, which hides this one and builds everywhere but the tests.
  rcp<FileAsset> asset = event->FileAssetReferencer::asset();
  if (asset == nullptr)
  {
    sink.eventLine(
        "sound " + event->name() + ": assetId " +
        std::to_string(event->assetId()) + " matches no AudioAsset");
    return;
  }
  auto* audioAsset = static_cast<AudioAsset*>(asset.get());
  if (audioAsset->audioSource() == nullptr)
  {
    // decode() reports success even when it keeps nothing.
    sink.eventLine("sound " + asset->name() + ": did not decode");
    return;
  }
  // The event's own artboard, not the top-level one. play() resolves volume
  // against artboard(), so for a sound inside a nested artboard m_artboard
  // is the wrong scope entirely: a muted nested artboard would be reported
  // as triggered, and a muted top level would report a nested sound as muted.
  Artboard* artboard = event->artboard();
  float volume = audioAsset->volume() *
                 (artboard != nullptr ? artboard->volume() : 1.0f);
  if (volume <= 0.0f)
  {
    sink.eventLine("sound " + asset->name() + ": muted");
    return;
  }
  sink.eventLine("sound " + asset->name() + ": triggered");
}

void SceneView::notify(
    const std::vector<rive::EventReport>& events,
    rive::NestedArtboard* context)
{
  reportSceneEvents(events, context, *this);
}

void SceneView::eventLine(const std::string& line) { m_log.appendSystem(line); }

void SceneView::eventUrl(const std::string& url)
{
  bool opened = m_urlOpener != nullptr && m_urlOpener(url);
  m_log.appendSystem((opened ? "open " : "url ") + url);
}

namespace
{
// A button evi has no name for, a mouse's back button say, presses as the
// primary one.
rive::PointerButton translateButton(evi::PointerButton button)
{
  switch (button)
  {
    case evi::PointerButton::Middle:
      return rive::PointerButton::middle;
    case evi::PointerButton::Right:
      return rive::PointerButton::secondary;
    case evi::PointerButton::Left:
    case evi::PointerButton::None:
      return rive::PointerButton::primary;
  }
  return rive::PointerButton::primary;
}
} // namespace

void SceneView::pointerDown(evi::Window* window, const evi::PointerEvent& event)
{
  selectViews(true);
  if (m_lanePreview != nullptr)
  {
    m_lastPointer = toArtboard(window, event.x, event.y);
    syncDeviceScale(window);
    m_lanePreview->pointer(
        ArtboardLane::Pointer::down,
        m_lastPointer,
        (int)event.touchIndex,
        translateButton(event.button));
  }
  else if (m_stateMachine != nullptr)
  {
    m_lastPointer = toArtboard(window, event.x, event.y);
    syncDeviceScale(window);
    m_stateMachine->pointerDown(
        m_lastPointer,
        (int)event.touchIndex,
        translateButton(event.button));
    syncPointerLock();
  }
}

void SceneView::pointerMove(evi::Window* window, const evi::PointerEvent& event)
{
  if (m_lanePreview != nullptr)
  {
    syncDeviceScale(window);
    if (m_pointerLocked)
    {
      m_lanePreview->pointer(
          ArtboardLane::Pointer::moveRelative,
          toArtboardDelta(window, event.movementX, event.movementY),
          (int)event.touchIndex);
    }
    else
    {
      m_lastPointer = toArtboard(window, event.x, event.y);
      m_lanePreview->pointer(
          ArtboardLane::Pointer::move,
          m_lastPointer,
          (int)event.touchIndex);
    }
  }
  else if (m_stateMachine != nullptr && m_pointerLocked)
  {
    syncDeviceScale(window);
    m_stateMachine->pointerMoveRelative(
        toArtboardDelta(window, event.movementX, event.movementY),
        0.0f,
        (int)event.touchIndex);
    syncPointerLock();
  }
  else if (m_stateMachine != nullptr)
  {
    m_lastPointer = toArtboard(window, event.x, event.y);
    syncDeviceScale(window);
    m_stateMachine->pointerMove(m_lastPointer, 0.0f, (int)event.touchIndex);
    syncPointerLock();
#ifdef RIVE_CANVAS
    if (m_latencyProbe != nullptr)
    {
      m_latencyProbe->pointerEvent(event.timestamp);
    }
#endif
  }
}

namespace
{
// A detented wheel reports lines; the runtime wants pixels.
constexpr float kScrollPixelsPerLine = 16.0f;

rive::ScrollPhase translateScrollPhase(evi::ScrollPhase phase)
{
  switch (phase)
  {
    case evi::ScrollPhase::begin:
      return rive::ScrollPhase::begin;
    case evi::ScrollPhase::update:
      return rive::ScrollPhase::update;
    case evi::ScrollPhase::end:
      return rive::ScrollPhase::end;
    case evi::ScrollPhase::momentum:
      return rive::ScrollPhase::momentum;
    case evi::ScrollPhase::inertiaCancel:
      return rive::ScrollPhase::inertiaCancel;
  }
  return rive::ScrollPhase::update;
}
} // namespace

void SceneView::scroll(evi::Window* window, const evi::PointerEvent& event)
{
  if (m_stateMachine == nullptr && m_lanePreview == nullptr)
  {
    return;
  }
  m_lastPointer = toArtboard(window, event.x, event.y);

  float scale = event.preciseScroll ? 1.0f : kScrollPixelsPerLine;
  rive::ScrollEvent scroll;
  // evi's delta is already content travel, the sense the runtime wants.
  scroll.delta = toArtboardDelta(
      window,
      event.scrollX * scale,
      event.scrollY * scale);
  scroll.phase = translateScrollPhase(event.scrollPhase);
  scroll.precise = event.preciseScroll;
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->scroll(m_lastPointer, scroll, m_replayClock);
    return;
  }
  m_stateMachine->pointerScroll(m_lastPointer, scroll);
}

void SceneView::pointerExit(evi::Window*)
{
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->pointer(ArtboardLane::Pointer::exit, m_lastPointer, 0);
  }
  else if (m_stateMachine != nullptr)
  {
    m_stateMachine->pointerExit(m_lastPointer);
    syncPointerLock();
  }
}

void SceneView::pointerUp(evi::Window* window, const evi::PointerEvent& event)
{
  selectViews(false);
  if (m_lanePreview != nullptr)
  {
    m_lastPointer = toArtboard(window, event.x, event.y);
    int id = (int)event.touchIndex;
    m_lanePreview->pointer(
        ArtboardLane::Pointer::up,
        m_lastPointer,
        id,
        translateButton(event.button));
    // As liftFinger: a lifted finger also leaves.
    if (event.kind != evi::PointerKind::mouse)
    {
      m_lanePreview->pointer(ArtboardLane::Pointer::exit, m_lastPointer, id);
    }
    return;
  }
  if (m_stateMachine == nullptr)
  {
    return;
  }
  m_lastPointer = toArtboard(window, event.x, event.y);
  if (event.kind == evi::PointerKind::mouse)
  {
    m_stateMachine->pointerUp(m_lastPointer, 0, translateButton(event.button));
  }
  else
  {
    // No platform reports a lifted finger leaving, so without the exit here
    // whatever it last touched would stay hovered by it.
    liftFinger(m_lastPointer, (int)event.touchIndex);
  }
  syncPointerLock();
}

void SceneView::landFinger(Vec2D position, int pointerId)
{
  m_stateMachine->pointerMove(position, m_replayClock, pointerId);
  m_stateMachine->pointerDown(position, pointerId);
}

void SceneView::liftFinger(Vec2D position, int pointerId)
{
  m_stateMachine->pointerUp(position, pointerId);
  m_stateMachine->pointerExit(position, pointerId);
}

bool SceneView::hitTest(evi::Window* window, float x, float y)
{
  if (m_lanePreview != nullptr)
  {
    // The window asks ahead of the press, so the lane hears the place first.
    return m_lanePreview->hits(toArtboard(window, x, y));
  }
  if (m_stateMachine == nullptr)
  {
    return false;
  }
  // Bounded: a scripted layout is handed every pointer event and checks
  // its own box, so the plain hitTest says yes everywhere once one
  // listens, and the header around it could never drag the window.
  return m_stateMachine->hitTestBounded(toArtboard(window, x, y));
}

bool SceneView::expectsKeyboard()
{
  if (m_lanePreview != nullptr)
  {
    return m_lanePreview->answers().expectsKeyboard;
  }
  return m_stateMachine != nullptr &&
         m_stateMachine->focusState().expectsKeyboardInput;
}

bool SceneView::keyDown(const evi::KeyboardEvent& event)
{
  // As in a browser, Escape gives the pointer back.
  if (m_pointerLocked && event.key == evi::KeyCode::Escape)
  {
    releasePointerLock();
    return true;
  }
  return deliverKey(event, true);
}

bool SceneView::keyUp(const evi::KeyboardEvent& event)
{
  return deliverKey(event, false);
}

void SceneView::textInput(const char* utf8)
{
  if (m_lanePreview != nullptr && utf8 != nullptr)
  {
    m_lanePreview->text(std::string(utf8));
  }
  else if (m_stateMachine != nullptr && utf8 != nullptr)
  {
    m_stateMachine->textInput(std::string(utf8));
  }
}

// evi KeyCode and ModifierKeys share GLFW-style numeric values with the rive
// Key and KeyModifiers enums, so translation is a checked cast.
bool SceneView::deliverKey(const evi::KeyboardEvent& event, bool isPressed)
{
  auto key = static_cast<Key>(event.key);
  auto modifiers = static_cast<KeyModifiers>(event.modifiers);
  if (m_lanePreview != nullptr)
  {
    // The lane answers later, so the key counts as its own.
    m_lanePreview->key(key, modifiers, isPressed, event.isRepeat);
    return true;
  }
  return m_stateMachine != nullptr &&
         m_keys.key(*m_stateMachine, key, modifiers, isPressed, event.isRepeat);
}

void SceneView::gamepadConnected(const evi::GamepadInfo& info)
{
  GamepadDevice device;
  device.buttons.assign(info.buttonCount, 0.f);
  device.axes.assign(info.axisCount, 0.f);
  m_gamepads[info.deviceId] = std::move(device);
  submitGamepadConnected(info.deviceId);
}

void SceneView::gamepadDisconnected(int32_t deviceId)
{
  m_gamepads.erase(deviceId);
  std::vector<uint8_t> buffer;
  appendU32(buffer, kGamepadBatchWireVersion);
  buffer.push_back(static_cast<uint8_t>(GamepadRecordType::disconnected));
  appendU32(buffer, static_cast<uint32_t>(deviceId));
  submitGamepads(buffer);
}

void SceneView::gamepadInput(const evi::GamepadInputEvent& event)
{
  auto it = m_gamepads.find(event.deviceId);
  if (it == m_gamepads.end())
  {
    return;
  }
  bool isButton = event.kind == evi::GamepadInputKind::button;
  std::vector<float>& values = isButton ? it->second.buttons : it->second.axes;
  if (event.index < values.size())
  {
    values[event.index] = event.value;
  }
  std::vector<uint8_t> buffer;
  appendU32(buffer, kGamepadBatchWireVersion);
  buffer.push_back(static_cast<uint8_t>(GamepadRecordType::update));
  appendU32(buffer, static_cast<uint32_t>(event.deviceId));
  buffer.push_back(1); // one change
  buffer.push_back(isButton ? 0 : 1);
  buffer.push_back(event.index);
  appendF32(buffer, event.value);
  submitGamepads(buffer);
}

// Sends a connected record carrying the device's current state to the active
// state machine. Used on connect and to re-sync after a reload.
void SceneView::submitGamepadConnected(int32_t deviceId)
{
  auto it = m_gamepads.find(deviceId);
  if (it == m_gamepads.end())
  {
    return;
  }
  const GamepadDevice& device = it->second;
  std::vector<uint8_t> buffer;
  appendU32(buffer, kGamepadBatchWireVersion);
  buffer.push_back(static_cast<uint8_t>(GamepadRecordType::connected));
  appendU32(buffer, static_cast<uint32_t>(deviceId));
  buffer.push_back(0); // standard mapping
  buffer.push_back(static_cast<uint8_t>(device.buttons.size()));
  buffer.push_back(static_cast<uint8_t>(device.axes.size()));
  buffer.push_back(0); // padding
  for (float value : device.buttons)
  {
    appendF32(buffer, value);
  }
  for (float value : device.axes)
  {
    appendF32(buffer, value);
  }
  submitGamepads(buffer);
}

void SceneView::submitGamepads(const std::vector<uint8_t>& batch)
{
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->gamepads(batch);
  }
  else if (m_stateMachine != nullptr)
  {
    m_stateMachine->submitGamepadsFromBuffer(batch.data(), batch.size());
  }
}

// Maps a pointer position (view points, top-left origin) into artboard space
// by inverting the draw transform. Under Fit::layout, with the artboard sized
// to window points, that is an identity; under every other fit it is the
// letterbox offset and scale the drawing used.
Vec2D SceneView::toArtboard(evi::Window* window, float x, float y)
{
  // An embedded scene has no box to map through until it first draws.
  if (!hasScene() || (window == nullptr && !m_embed.active))
  {
    return Vec2D(x, y);
  }
  float scale = m_embed.active ? m_embed.scale : window->dpiScale();
  if (m_embed.active)
  {
    x -= m_embed.box.minX;
    y -= m_embed.box.minY;
  }
  Mat2D inverse;
  if (!viewTransform(window).invert(&inverse))
  {
    return Vec2D(x, y);
  }
  float point[2] = {x * scale, y * scale};
#ifdef RIVE_CANVAS
  // A simulated headset shows the scene on its panel, and a pointer off the
  // panel is nowhere on the scene.
  if (m_display != nullptr && m_display->simulatesXR())
  {
    m_display->setSimulatedPointer(point[0], point[1]);
    if (!m_display->simulatedPanelPoint(point))
    {
      return Vec2D(-1e6f, -1e6f);
    }
  }
#endif
  return inverse * Vec2D(point[0], point[1]);
}

Vec2D SceneView::toArtboardDelta(evi::Window* window, float dx, float dy)
{
  if (!hasScene() || (window == nullptr && !m_embed.active))
  {
    return Vec2D(dx, dy);
  }
  // Embedded, as toArtboard: an editor pane hands over no window.
  float scale = m_embed.active ? m_embed.scale : window->dpiScale();
  Mat2D inverse;
  if (!viewTransform(window).invert(&inverse))
  {
    return Vec2D(dx, dy);
  }
  // A delta is a vector: linear part only, no translation.
  return inverse * Vec2D(dx * scale, dy * scale) - inverse * Vec2D(0, 0);
}

Mat2D SceneView::viewTransform(evi::Window* window) const
{
  if (m_embed.active)
  {
    return viewTransform(
        (uint32_t)std::max(1.0f, m_embed.box.width() * m_embed.scale),
        (uint32_t)std::max(1.0f, m_embed.box.height() * m_embed.scale),
        m_embed.scale);
  }
  return viewTransform(
      window->width(),
      sceneHeight(window),
      window->dpiScale());
}

Mat2D SceneView::embeddedTransform() const
{
  if (!hasScene() || !m_embed.active)
    return Mat2D();
  Mat2D transform = Mat2D::fromTranslate(m_embed.box.minX, m_embed.box.minY) *
                    Mat2D::fromScale(
                        1.0f / m_embed.scale,
                        1.0f / m_embed.scale) *
                    viewTransform(nullptr);
  return m_artboard != nullptr ? transform * m_artboard->selfTransform()
                               : transform;
}

void SceneView::drawInto(
    Renderer& renderer,
    evi::Frame* frame,
    const AABB& box,
    float scale,
    double elapsed,
    SceneFrameTimings* timings)
{
  if (timings)
    *timings = {};
  m_embed.active = true;
  m_embed.box = box;
  m_embed.scale = scale;
  if (!hasScene())
  {
    return;
  }
  uint32_t width = (uint32_t)std::max(1.0f, box.width() * scale);
  uint32_t height = (uint32_t)std::max(1.0f, box.height() * scale);
  applyViewport(width, height, scale);
  using clock = std::chrono::steady_clock;
  const auto advanceStart = timings ? clock::now() : clock::time_point{};
  if (!m_paused)
  {
    advanceScene((float)elapsed);
  }
  revealBeforeDraw();
  const auto drawStart = timings ? clock::now() : clock::time_point{};
  Artboard::incFrameId();
  // scripted canvas passes record while the artboard draws, as in draw()
  bool oreFrameOpen = false;
  if (frame != nullptr && m_gc->oreContextPtr() != nullptr)
  {
    m_gc->beginOreFrame(frame);
    oreFrameOpen = true;
  }
  renderer.save();
  RawPath clip;
  clip.addRect(box);
  auto clipPath = m_importFactory->makeRenderPath(clip, FillRule::nonZero);
  renderer.clipPath(clipPath.get());
  renderer.translate(box.minX, box.minY);
  // the transform lands in pixels; the host's renderer already scales
  renderer.transform(
      Mat2D::fromScale(1.0f / scale, 1.0f / scale) *
      viewTransform(width, height, scale));
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->draw(renderer);
  }
  else
  {
    drawTopLevel(m_artboard.get(), &renderer);
  }
  renderer.restore();
  if (oreFrameOpen)
  {
    m_gc->endOreFrame();
  }
  if (timings)
  {
    timings->advanceMs = std::chrono::duration<double, std::milli>(
                             drawStart - advanceStart)
                             .count();
    timings->drawMs = std::chrono::duration<double, std::milli>(
                          clock::now() - drawStart)
                          .count();
    timings->valid = !m_paused;
  }
}

Mat2D SceneView::viewTransform(uint32_t width, uint32_t height, float scale)
    const
{
  if (m_fit == Fit::layout)
  {
    // The artboard is already sized to the viewport in points, so the
    // dpi scale is the whole transform.
    return computeAlignment(
        Fit::layout,
        m_alignment,
        AABB(0, 0, (float)width, (float)height),
        sceneBounds(),
        scale);
  }
  // Fit against the viewport in points and scale the result up to pixels.
  // The proportional fits come out the same either way, but Fit::none then
  // means one artboard unit per point on every display -- an artboard shown
  // at its authored size -- rather than shrinking by the dpi scale.
  return Mat2D::fromScale(scale, scale) *
         computeAlignment(
             m_fit,
             m_alignment,
             AABB(0, 0, (float)width / scale, (float)height / scale),
             sceneBounds());
}

// Sizes the artboard for the viewport it is about to draw into, and tells
// scripts the display scale. What it does to the artboard depends on the fit;
// see the body.
void SceneView::applyViewport(evi::Window* window)
{
  applyViewport(window->width(), sceneHeight(window), window->dpiScale());
}

uint32_t SceneView::sceneHeight(evi::Window* window) const
{
  if (m_overlay == nullptr)
  {
    return window->height();
  }
  float strip = std::round(m_overlay->height() * window->dpiScale());
  return (uint32_t)std::max(1.0f, (float)window->height() - strip);
}

void SceneView::setOverlay(SceneOverlay* overlay) { m_overlay = overlay; }

void SceneView::drawOverlay(
    evi::Window* window,
    Renderer& renderer,
    Factory* factory,
    double elapsed)
{
  if (m_overlay == nullptr)
  {
    return;
  }
  float scale = window->dpiScale();
  float width = (float)window->width() / scale;
  float height = (float)window->height() / scale;
  m_overlay->draw(
      renderer,
      factory,
      AABB(0, height - m_overlay->height(), width, height),
      scale,
      elapsed);
}

SceneView::Status SceneView::status() const
{
  Status status;
  status.timings = m_frameTimings;
  status.scriptWarning = m_scriptWarning;
  if (m_file == nullptr)
  {
    return status;
  }
#ifdef WITH_RIVE_SCRIPTING_WASM
  auto rank = WasmScriptingVM::ExecutionTier::aotO3;
  for (auto& vm : m_file->wasmVMs())
  {
    status.scriptHeapBytes += (uint64_t)vm->memoryPages() * 65536;
    rank = std::min(rank, vm->executionTier());
    status.vm = rank == WasmScriptingVM::ExecutionTier::interp  ? "INTERP"
                : rank == WasmScriptingVM::ExecutionTier::aotO0 ? "AOT -O0"
                                                                : "AOT";
  }
  if (status.vm != nullptr)
  {
    return status;
  }
#endif
#ifdef WITH_RIVE_SCRIPTING_LUAU
  for (const auto& asset : m_file->assets())
  {
    if (asset->is<ScriptAsset>() && m_vm != nullptr)
    {
      lua_State* state = m_vm->state();
      status.scriptHeapBytes = (uint64_t)lua_gc(state, LUA_GCCOUNT, 0) * 1024 +
                               (uint64_t)lua_gc(state, LUA_GCCOUNTB, 0);
      status.vm = "LUAU";
      break;
    }
  }
#endif
  return status;
}

void SceneView::applyViewport(uint32_t width, uint32_t height, float scale)
{
  if (width == m_lastWidth && height == m_lastHeight && scale == m_lastScale)
  {
    return;
  }
  m_lastWidth = width;
  m_lastHeight = height;
  m_lastScale = scale;
  // A layout fit fills the viewport, in points, and reflows. Every other fit
  // draws the authored size, undoing whatever a layout fit last wrote.
  Vec2D size = m_fit == Fit::layout
                   ? Vec2D((float)width / scale, (float)height / scale)
                   : m_designSize;
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->displayScale(scale);
    m_lanePreview->resize(size.x, size.y);
  }
  else
  {
    m_artboard->displayScale(scale);
    m_artboard->width(size.x);
    m_artboard->height(size.y);
    m_artboard->advance(0.0f);
    takeFirstFrame();
  }
  char viewport[64];
  snprintf(
      viewport,
      sizeof(viewport),
      "viewport %ux%u @%.0fx",
      width,
      height,
      scale);
  m_log.appendSystem(viewport);
}

void SceneView::setFit(Fit fit)
{
  if (fit == m_fit)
  {
    return;
  }
  m_fit = fit;
  // Forces the next applyViewport past its unchanged-size early out, which
  // is what resizes the artboard back to (or away from) its own bounds.
  m_lastWidth = 0;
}

void SceneView::setPaused(bool paused)
{
  m_paused = paused;
  if (paused)
  {
    releasePointerLock();
  }
  syncScriptPlayback();
  if (m_lanePreview != nullptr)
  {
    m_lanePreview->playing(!paused);
  }
}

// ScriptingContext::isPlaying gates script audio so that scrubbing or pausing
// does not fire every sound it passes over. It is behind WITH_RIVE_TOOLS, so
// shipping runtimes never see it and always play; a tools build has to opt in,
// and at its default of false Audio.play() returns nil. rive_native does this
// for the editor through riveLuaStartPlayback / riveLuaStopPlayback.
//
// Tracked rather than set once, because only advanceScene is gated on m_paused
// -- input still reaches scripts while paused. Unlike the editor's stop it does
// not dispose orphan scripted properties: pausing is not leaving playback.
void SceneView::syncScriptPlayback()
{
#if defined(WITH_RIVE_SCRIPTING) && defined(WITH_RIVE_TOOLS)
  if (m_file == nullptr)
  {
    return;
  }
#ifdef WITH_RIVE_SCRIPTING_LUAU
  if (auto* vm = m_file->scriptingVM())
  {
    if (auto* ctx = vm->context())
    {
      ctx->isPlaying(!m_paused);
    }
  }
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
  if (auto* vm = m_file->wasmScriptingVM())
  {
    vm->isPlaying(!m_paused);
  }
#endif
#endif
}

void SceneView::drainConsole()
{
#ifdef WITH_RIVE_SCRIPTING_LUAU
  if (m_file == nullptr || m_file->scriptingVM() == nullptr)
  {
    return;
  }
  auto* ctx = static_cast<CPPRuntimeScriptingContext*>(
      m_file->scriptingVM()->context());
  auto memory = ctx->consoleMemory();
  if (memory.size() == 0)
  {
    return;
  }
  // Per line: u8 lineType, string source, varuint line, then {varuint size,
  // bytes} spans until a 0 size terminator. See
  // CPPRuntimeScriptingContext::printBeginLine/print/printEndLine.
  BinaryReader reader(memory);
  while (!reader.reachedEnd() && !reader.hasError())
  {
    bool isError = reader.readByte() == 1;
    std::string source = reader.readString();
    uint32_t line = (uint32_t)reader.readVarUint64();
    std::string message;
    while (!reader.hasError())
    {
      uint64_t size = reader.readVarUint64();
      if (size == 0)
      {
        break;
      }
      auto bytes = reader.readBytes(size);
      message.append((const char*)bytes.data(), bytes.size());
    }
    if (!source.empty() && (source[0] == '@' || source[0] == '='))
    {
      source = source.substr(1);
    }
    if (isError)
    {
      m_scriptErrored.store(true);
    }
    m_log.appendConsole(source, line, message, isError);
  }
  ctx->clearConsole();
#endif
}

} // namespace rive::cli
