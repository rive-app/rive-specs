#ifndef _RIVE_CLI_SCENE_VIEW_HPP_
#define _RIVE_CLI_SCENE_VIEW_HPP_

#include "rive_cli/player/frame_stats.hpp"
#include "rive_cli/player/log_sink.hpp"

#include "evi/cursor.hpp"
#include "evi/event.hpp"

#include "rive/input/scene_keys.hpp"
#include "rive/layout.hpp"
#include "rive/math/aabb.hpp"
#include "rive/math/mat2d.hpp"
#include "rive/math/vec2d.hpp"
#include "rive/refcnt.hpp"
#include "rive/span.hpp"
#include "rive/nested_animation.hpp" // NestedEventListener

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace evi
{
class Frame;
class GraphicsContext;
class Window;
struct GamepadInfo;
struct GamepadInputEvent;
struct KeyboardEvent;
struct PointerEvent;
} // namespace evi

namespace rive
{
class ArtboardInstance;
class Factory;
class File;
class FocusData;
class LinearAnimationInstance;
class NestedArtboard;
class Renderer;
class ScriptingContext;
class ScriptingVM;
class StateMachineInstance;
class WasmScriptingVM;
class ViewModelInstance;
class ViewModelInstanceEnumRuntime;
class ViewModelInstanceRuntime;
class ViewModelInstanceStringRuntime;
struct ProcessorFormat;
} // namespace rive

namespace rive::ore::cmd
{
struct OreCapture;
}

namespace rive::cli
{
class AudioCapture;
class LanePreview;
class SemanticsTree;

class DeferredDisplay;
class LatencyProbe;
class SceneOverlay;

// Where what a scene's events did is said, and each address one asks to open
// goes.
class SceneEventSink
{
public:
  virtual ~SceneEventSink() = default;
  virtual void eventLine(const std::string& line) = 0;
  virtual void eventUrl(const std::string& url) = 0;
};
// Tells sink what the events a scene reported did.
void reportSceneEvents(
    const std::vector<rive::EventReport>& events,
    rive::NestedArtboard* context,
    SceneEventSink& sink);

// Optional CPU wall-clock timings for the embedded immediate player.
// Drawing excludes host renderer flush, GPU execution, and presentation.
struct SceneFrameTimings
{
  double advanceMs = 0;
  double drawMs = 0;
  bool valid = false;
};

// The index of the artboard a build opens on: the one named keepName, or
// else 0, which the export keeps for the main artboard. An empty keepName
// names nothing, though a file may hold artboards with no name.
size_t artboardToShow(const rive::File& file, const std::string& keepName);

// Lets a host own the scripting VM each build imports into, so a debugger
// sees chunks load and outlives nothing it hooked. Unset, File makes its
// own VM as usual.
struct ScriptingVMHooks
{
  std::function<std::unique_ptr<rive::ScriptingContext>(rive::Factory*)>
      makeContext;
  std::function<void(rive::ScriptingVM&)> created;
  // Before the VM's state closes.
  std::function<void(rive::ScriptingVM&)> destroying;
  // Each wasm module's VM before its module starts, with the module as
  // baked; the VM tells its hooks itself when it goes away.
  std::function<void(rive::WasmScriptingVM&, rive::Span<const uint8_t>)>
      wasmCreated;
};

// rive.yaml's window.hiddenFrameRate when the key is left out.
constexpr float kDefaultHiddenFrameRate = 60.0f;

// Longest the main thread sleeps waiting for the render thread before it
// ticks again, so input stays responsive however low hiddenFrameRate is.
constexpr double kMaxHeldWait = 0.05;

// How often a window nobody can see still draws a frame while its scene
// advances, so the resource changes advancing records are handed to the
// render thread instead of piling up in the session. Below one advance a
// second, every held advance draws.
constexpr double kHiddenDrawInterval = 1.0;

// True when banking elapsed on top of pending reaches a 1/rate interval, so
// a held advance is due this tick. Never at a rate of zero.
bool heldAdvanceDue(double pending, double elapsed, float rate);

// Banks one undrawn tick's elapsed time in pending and returns the step to
// advance by once a 1/rate interval has built up, emptying pending; zero
// until then. A rate of zero never steps: the next drawn frame takes it all.
double takeHeldTick(double& pending, double elapsed, float rate);

// How long an undrawn tick may wait for the render thread: until the next
// held advance is due, capped at kMaxHeldWait, which a rate of zero waits.
double heldWait(double pending, float rate);

// Steps a paced window's scene by whole display refreshes. Its drawable
// comes back a few ms either side of each refresh while the screen shows
// frames exactly a refresh apart, so stepping by the time since the last
// frame moves the scene unevenly. A gap steps the refreshes it spans: one
// for a frame on time, two after a missed one. What that leaves over is
// carried and paid as a whole refresh once it adds up to one, so the scene
// never drifts from real time, and the period is learned from on-time
// gaps, since a "60 Hz" display is rarely exactly 60.
struct RefreshStepper
{
  // The step for a frame elapsed seconds after the last one, on a display
  // that reports period seconds a refresh.
  double step(double elapsed, double period);
  // Drops the carry, for a frame that wasn't stepped by refreshes.
  void reset() { carry = 0.0; }

  // Real time not yet stepped; within a refresh either way, but for a frame
  // or two after a move to a faster display.
  double carry = 0.0;
  // The refresh period as the gaps measure it.
  double learnedPeriod = 0.0;
  // The period the display last reported; a change in it is a new display.
  double reportedPeriod = 0.0;
};

// Everything the viewer does with a built .riv: hot swap it, advance it, draw
// it, and route input into it. The desktop tool feeds it from its own build
// thread, the on-device player feeds it from the live link.
class SceneView : public rive::NestedEventListener, private SceneEventSink
{
public:
  // Records into a deferred session replayed on a render thread.
  // forceInlineReplay replays it on the recording thread instead, which is
  // the only option in the browser and useful for reproducing it elsewhere.
  SceneView(LogSink& log, bool forceInlineReplay = false);
  ~SceneView();

  // Embedded previews may supply a deferred factory whose lifetime exceeds
  // the scene. The caller records drawInto before its own screen frame.
  void onCreate(
      evi::GraphicsContext* gc,
      evi::Window* window,
      rive::Factory* embeddedFactory = nullptr);
  // What makes the scene's resources, for others that play beside it.
  rive::Factory* importFactory() const { return m_importFactory; }
  // Where the scene's lines go, for others on its thread.
  LogSink& log() const { return m_log; }
  void onDestroy();

  // True while a deferred session owns frame acquisition, matching
  // evi::App::appDrivesFrames.
  bool drivesFrames() const;

  // How many times a second the scene advances while the window can't draw
  // (covered, minimised, mid-switch): rive.yaml's window.hiddenFrameRate.
  // Zero pauses the scene while the window can't be seen.
  void setHiddenFrameRate(float rate) { m_hiddenFrameRate = rate; }

  // Swaps in a new build, keeping the showing artboard by name unless
  // preferArtboard names another. A failed import leaves the running scene
  // untouched, its cursor property included, and returns false.
  // cursorProperty is the build's own (rive.yaml's cursor.property) and
  // takes effect only with it, so a rejected build changes nothing; null
  // keeps whatever setCursorProperty last set. cloudEndpoint and ffiGrants
  // are for the app's own file, never one a host sent.
  bool load(
      rive::Span<const uint8_t> rivBytes,
      const std::string& assetsDirectory,
      const std::string& preferArtboard,
      const std::string* cursorProperty = nullptr,
      uint64_t cloudEndpoint = 0,
      uint32_t ffiGrants = 0);

  // Drops the scene and its script VMs. What was set on the view stays.
  void unload() { teardownScene(); }

  void draw(evi::Window* window, evi::Frame* frame, double elapsed);
  // Tells the scripts of a headset session change on a frame nothing draws.
  void sessionChanged() { startViews(); }
  // Whether a headset's wearer pressed the panel since this was last asked:
  // such a press reaches the scene without passing through the app.
  bool takeHeadsetPress() { return std::exchange(m_headsetPressBegan, false); }

  // Draws the scene inside box, in points, through a renderer that already
  // carries the window's dpi scale, for a host that owns the frame and
  // draws immediately. Pointer events then read against box until the
  // next draw, and the window they name is ignored.
  void drawInto(
      rive::Renderer& renderer,
      evi::Frame* frame,
      const rive::AABB& box,
      float scale,
      double elapsed,
      SceneFrameTimings* timings = nullptr);

  // Artboard coordinates to window points for overlays after drawInto.
  rive::Mat2D embeddedTransform() const;

  // Renders the scene into an offscreen target and writes it as a PNG.
  // A width or height of zero captures at the live window's size and dpi
  // scale, or at the artboard's own bounds when there is no live window.
  // Called with the captured RGBA (tightly packed, top-left origin) before
  // it is written, to read it or replace it; false fails the capture.
  using CaptureFilter = std::function<
      bool(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height)>;
  bool screenshot(
      const std::string& path,
      uint32_t width,
      uint32_t height,
      const CaptureFilter& filter = nullptr);
  // Offscreen debug helper only, on its runtime/graphics owner thread.
  bool debugFrame(evi::Window* target, double elapsed);

  // Before onCreate: follow the GPU work of every frame, so one can be
  // captured.
  void followGpuFrames() { m_followGpuFrames = true; }
  // Hands `done` the GPU work of the next frame rendered, on the thread that
  // replays it. False where frames are not followed.
  bool captureNextGpuFrame(
      std::function<void(rive::ore::cmd::OreCapture)> done);

  // Replaces the bytes of the loaded file's blob asset `name`, as an editor
  // keeps a blob live from its source file; scripts see the change through
  // Context.blobVersion. False when the file has no such blob.
  bool replaceBlob(const std::string& name, rive::Span<const uint8_t> bytes);
  // Replaces the loaded file's shader asset `name` (folderPath/name, as a
  // script fetches it) with a bare RSTB container; scripts see the change
  // through Context.shaderVersion. False when the file has no such shader
  // or the bytes do not index.
  bool replaceShader(const std::string& name, rive::Span<const uint8_t> rstb);
  // The same on any file: the editor's format views run from their own
  // copy of the build.
  static bool replaceShaderIn(
      rive::File& file,
      const std::string& name,
      rive::Span<const uint8_t> rstb);

  // Runs draw against an offscreen target cleared to clearColor and leaves
  // the pixels there for readback, on the display's render thread when
  // there is one. The factory is the one draw's resources must come from.
  // `views` shows the picture as a simulated headset would.
  bool render(
      evi::Window* target,
      uint32_t clearColor,
      const std::function<void(rive::Factory*, rive::Renderer*)>& draw,
      bool views = false);

  bool hasArtboard(const std::string& name) const;

  // Draws a fresh instance of the named artboard covering box, bound and
  // advanced once the way the scene's own artboard is, through renderer.
  // False when the file has no artboard of that name.
  bool drawArtboard(
      const std::string& name,
      rive::Renderer* renderer,
      const rive::AABB& box);

  // Headless timing loop: warms up, then times each frame's advance and
  // offscreen render separately and reports wasm memory growth across the
  // run, for comparing script runtimes. `gpuTimes` also reports the GPU
  // time of each pass the scripts draw, by label, where the backend times
  // passes.
  bool bench(uint32_t frames, bool gpuTimes = false);

  // Steps and draws frames back to back into an offscreen target with no
  // readback, at width by height or the artboard's own size for zero.
  // `measured` takes what each frame cost, GPU passes included.
  bool drawFrames(
      uint32_t frames,
      uint32_t width,
      uint32_t height,
      MeasuredFrames* measured = nullptr);
  // Draws the scene as it stands, once, the same way.
  bool drawFrame(uint32_t width, uint32_t height);

  // Total linear memory across the file's wasm script modules, in pages.
  uint32_t wasmPages() const;

  // Null gives the scene the whole window again.
  void setOverlay(SceneOverlay* overlay);

  struct Status
  {
    SceneFrameTimings timings;
    uint64_t scriptHeapBytes = 0;
    // Null when the file has no scripts.
    const char* vm = nullptr;
    // Latched until the next build, so a one time warning stays visible.
    bool scriptWarning = false;
  };
  Status status() const;

  // Drains the scripting VM's console into the sink. Call once per frame.
  void drainConsole();
  // Pushes the paused flag into the scripting context; see the .cpp.
  void syncScriptPlayback();

  // Each finger is its own pointer, by its touch index, and a lifted one
  // also exits; a mouse is pointer 0 and exits through pointerExit.
  void pointerDown(evi::Window* window, const evi::PointerEvent& event);
  void pointerMove(evi::Window* window, const evi::PointerEvent& event);
  void pointerUp(evi::Window* window, const evi::PointerEvent& event);
  void scroll(evi::Window* window, const evi::PointerEvent& event);
  // The pointer left the window. Reaches the state machine's exit
  // listeners and scripts' pointerExit at the last position seen, from
  // any of the pointer events above.
  void pointerExit(evi::Window* window);

  // Native cursor, opt in. The scene writes one of the names in
  // cursor_control.hpp ("arrow", "pointer", "resizeHorizontal",
  // "resizeVertical", "text") into this string or enum property on its
  // bound view model, read after every advance; requestedCursor() is what
  // it last asked for and the callback fires on each change, including
  // the return to the arrow when the scene is replaced or torn down. A
  // path that resolves to nothing, or a name nothing maps to, is reported
  // once and reads as the arrow. Empty turns the feature off.
  void setCursorProperty(const std::string& path);
  const std::string& cursorProperty() const { return m_cursorProperty; }

  // Leads the window title, so the desktop's window lists tell one
  // preview from another. Empty titles the window "rive".
  void setProjectName(const std::string& name);
  void setCursorCallback(std::function<void(evi::CursorShape)> callback)
  {
    m_cursorCallback = std::move(callback);
  }
  evi::CursorShape requestedCursor() const { return m_cursorRequest; }

  // Locks the pointer for a drag or script that asks, and frees it; false
  // when the platform can't. Without one the scene's asks are refused.
  using PointerLockCallback = std::function<bool(bool locked, bool unadjusted)>;
  void setPointerLockCallback(PointerLockCallback callback);
  // The user broke out of the lock, or the window lost the pointer.
  void releasePointerLock();

  // Whether a press at a window point lands on something in the scene: a
  // listener target, a text input, a scripted layout's box (scripts get
  // every pointer event and bounds-check themselves, so the box is what
  // counts here). The same hit components pointerDown consults, so a host
  // that wants the press for itself (a window drag under an integrated
  // title bar) defers to what the scene would answer.
  bool hitTest(evi::Window* window, float x, float y);
  bool expectsKeyboard();

  // Native chrome overlapping the content, in points: the title bar strip
  // along the top and how far the native window controls reach in from
  // the left. The scene reads them through two view model numbers on the
  // artboard's bound instance, when it declares them: `titleBarHeight`
  // and `titleBarControlsWidth`. Re-applied on every bind, so a hot reload
  // keeps them; under the layout fit a point is an artboard unit.
  void setWindowChrome(float titleBarHeight, float controlsWidth);

  // View model property overrides, applied every time a scene is bound and
  // before its first advance, so a hot reload keeps them. Each entry is a
  // property path and an unparsed value; the value is read against whatever
  // type the property turns out to be.
  void setDataOverrides(
      std::vector<std::pair<std::string, std::string>> overrides);

  // One entry per --data override that named a real property but could
  // not be applied. Refilled on every bind; the host decides what to do
  // with them.
  const std::vector<std::string>& dataOverrideErrors() const
  {
    return m_dataOverrideErrors;
  }

  // Fired for the bound instance and each global, after they bind and
  // before the first advance -- the only moment a host can subscribe
  // change tracking, which only sees dirt arriving after it.
  void setViewModelBoundCallback(
      std::function<void(rive::ViewModelInstanceRuntime*)> callback)
  {
    m_boundCallback = std::move(callback);
  }

  // For captures: waits after the load and each advance for lanes to settle,
  // logs a wait longer than report, and gives up once one outlasts patience.
  void setSettleLanes(
      bool settle,
      std::chrono::milliseconds patience = std::chrono::seconds(60),
      std::chrono::milliseconds report = std::chrono::seconds(5))
  {
    m_settleLanes = settle;
    m_settlePatience = patience;
    m_settleReport = report;
  }

  // The warning logged when a capture stopped waiting for lanes, or empty.
  const std::string& settleWarning() const { return m_settleWarning; }
  // A wasm script reported an error since the scene loaded: a trap, an
  // overrun budget, a failed assert. What it was updating may be half done.
  bool scriptErrored() const;
  // The workers parked on awaits when the capture stopped waiting.
  const std::vector<std::string>& settleParked() const
  {
    return m_settleParked;
  }

  // Logs and returns a line for each script worker still parked on an
  // await, as a capture does when it gives up and a headless run as it ends.
  std::vector<std::string> logParkedWorkers();

  // Fired after every advance, with the time it stepped, including the
  // frames gestures advance internally.
  void setAdvancedCallback(std::function<void(float)> callback)
  {
    m_advancedCallback = std::move(callback);
  }

#ifdef WITH_RIVE_SCRIPTING_WASM
  // Records what the scripts' audio processors render in format as the
  // scene advances, with no audio device. Call before load.
  void captureAudio(const rive::ProcessorFormat& format);
  // Null unless captureAudio was called.
  const AudioCapture* audioCapture() const { return m_audioCapture.get(); }
#endif

  // Null until a build loads.
  const rive::File* file() const { return m_file.get(); }
  // Null until the scene's view model is bound; an artboard without one
  // never binds.
  rive::ViewModelInstanceRuntime* viewModelRuntime() const
  {
    return m_viewModelRuntime.get();
  }
  const std::vector<
      std::pair<std::string, rive::rcp<rive::ViewModelInstanceRuntime>>>&
  globalRuntimes() const
  {
    return m_globalRuntimes;
  }
  rive::ArtboardInstance* artboard() const { return m_artboard.get(); }
  rive::StateMachineInstance* stateMachine() const
  {
    return m_stateMachine.get();
  }

  // A pointer gesture in artboard coordinates, for headless runs that have
  // no window to map from. kind is "down", "up", "move", "exit" or
  // "click", the last being a down and an up. Advances a frame after each
  // event, since a state machine only sees a gesture when it next runs.
  bool injectPointer(const std::string& kind, rive::Vec2D position);

  // A press, `steps` interpolated moves, and a release. Velocity is what the
  // step count implies -- one long step is a fling, many short ones a slow
  // drag -- which matters wherever scroll physics reads it.
  bool injectDrag(rive::Vec2D from, rive::Vec2D to, uint32_t steps);

  // A finger, as injectPointer is the mouse: kind is "down", "move", "up"
  // or "tap", the last being a down and an up. A finger arrives and
  // presses in the same frame, since it has no hover to arrive by, and a
  // lift is also its exit. pointerId tells fingers apart, so two can hold
  // two listeners at once.
  bool injectTouch(
      const std::string& kind,
      rive::Vec2D position,
      int pointerId);

  // Several fingers dragging at once: each is a from and a to, and finger i
  // is pointer firstPointerId + i. They land, move and lift in the same
  // frames, as a pinch's do, over `steps` moves as injectDrag's.
  bool injectTouchDrag(
      const std::vector<std::pair<rive::Vec2D, rive::Vec2D>>& fingers,
      uint32_t steps,
      int firstPointerId);

  // Indirect scroll at position: kind "wheel" is a detented mouse wheel,
  // "trackpad" a two finger swipe that begins, moves and ends, after which
  // the runtime flings it. delta is the content's whole travel in artboard
  // units, in a drag's sense, split evenly over `count` events. The mouse
  // moves to position first, as it has to be there to scroll there.
  bool injectScroll(
      const std::string& kind,
      rive::Vec2D position,
      rive::Vec2D delta,
      uint32_t count);

  // Build the accessibility tree while the scene runs. Set before load: the
  // state machine can only enable semantics ahead of its first advance.
  void setSemanticsEnabled(bool enabled) { m_semanticsEnabled = enabled; }

  // Sizes the scene as a headless capture at width x height would, ahead of
  // any interaction. A gesture aimed at a scrolled or reflowed layout has
  // to land on the layout at that size, not at the artboard's own.
  void setViewport(uint32_t width, uint32_t height);

  // A semantic action ("tap", "increase", "decrease") on the node whose
  // accessibility label is `label`, through the same path a platform's
  // screen reader takes. Advances two frames afterwards: a queued action
  // runs on the next one, and what it changes lands on the one after.
  bool injectSemanticAction(const std::string& type, const std::string& label);

  // Live injection, for a window that a command stream drives. The
  // injectors step a frame between events, which headless is an advance of
  // 1/60 s on the spot; in a window that would play a whole drag inside one
  // displayed frame. With this on, they queue each frame's events instead,
  // and every advance the window makes delivers the next frame's worth
  // first, so a gesture plays out over real frames at the display's pace.
  // A paused window holds the queue. Off by default: headless runs are
  // unchanged.
  void setLiveInjection(bool live) { m_liveInjection = live; }
  // Frames of a queued gesture still to play: the command that queued them
  // has not finished until this is zero.
  size_t pendingInjection() const
  {
    return m_injectSteps.size() + (m_injectOpen.empty() ? 0 : 1);
  }
  // Times queued frames were dropped before they played: a reload, a
  // teardown or an artboard switch. A command whose frames were among them
  // did not finish, though the queue is empty.
  uint64_t injectionDrops() const { return m_injectionDrops; }
  // Whether the window's frames advance the scene: not while paused, and
  // not while hidden with a hidden frame rate of zero. Frames queued then
  // wait, so nothing should wait on them.
  bool advancing() const;
  // Hidden with a hidden frame rate of zero: the window neither advances
  // nor draws until it is shown again. Paused, it still draws.
  bool stoppedWhileHidden() const;
  // Frames drawn to the window (recorded or rendered, not skipped), so a
  // caller can wait for one drawn after a change it made.
  uint64_t drawnFrames() const { return m_drawnFrames; }

  // Steps `frames` frames at 60fps: an --advance, wherever it sits among
  // the interactions, for an intro to finish, one action's transition to
  // land before the next, or the settle before a capture.
  void advanceFrames(uint32_t frames);

  // Steps less than one frame: the tail of an --advance given as a time
  // that is not a whole number of frames.
  void advancePartialFrame(float seconds);

  // Folds what the runtime produced into semantics(), the tree it would
  // hand a platform, with bounds in artboard space. Sized like a headless
  // screenshot: the artboard's own size unless a viewport is given, so
  // bounds match a capture from the same run. False when nothing is
  // loaded.
  bool captureSemantics(uint32_t width, uint32_t height);
  const SemanticsTree* semantics() const { return m_semantics.get(); }

  // Delivered through the same gamepadConnected / gamepadInput /
  // gamepadDisconnected the platform calls for a real pad, so it reaches
  // state machine listeners as well as scripts. Advances a frame per event.
  //
  // kind is "connect", "disconnect", "button" or "axis". Index is W3C
  // 0-based, matching GamepadInput.inputIndex -- a Luau gamepadEvent reads
  // the same slot as changeIndex + 1.
  bool injectGamepad(const std::string& kind, uint8_t index, float value);

  // Delivered through the same dispatch a real keystroke takes, so it is
  // subject to focus, and a Tab the scene does not claim moves it: with
  // nothing focused the runtime has nobody to offer the event to, and this
  // says so rather than looking like a listener that did not match.
  // Advances a frame per event, since the machine only sees an event when
  // it next runs.
  //
  // phase is "down", "repeat", "up", or "press" for a down and an up
  // together. key and modifiers are the same numbers KeyboardInput takes.
  bool injectKey(const std::string& phase, uint32_t key, uint32_t modifiers);

  // Typed text, as a platform's text input delivers it after the keys, to
  // whatever holds focus. Advances a frame.
  bool injectText(const std::string& text);

  // Sets a bound view model property mid-run, the way --data does before
  // the first frame: same paths, same value spellings, a trigger fired by
  // any value. Advances a frame afterwards so what it drives has run.
  // Returns why it didn't apply, empty when it did.
  std::string setDataValue(const std::string& path, const std::string& value);

  // Whether the scene took the key.
  bool keyDown(const evi::KeyboardEvent& event);
  bool keyUp(const evi::KeyboardEvent& event);
  void textInput(const char* utf8);
  void gamepadConnected(const evi::GamepadInfo& info);
  void gamepadDisconnected(int32_t deviceId);
  void gamepadInput(const evi::GamepadInputEvent& event);

  size_t artboardCount() const;
  std::string artboardNameAt(size_t index) const;
  size_t artboardIndex() const { return m_artboardIndex; }
  std::string artboardName() const;
  void selectArtboard(size_t index);

  // How the artboard is mapped into the view. Fit::layout, the default,
  // resizes the artboard to the viewport and lets its layout reflow;
  // every other fit keeps the artboard at its authored size and scales
  // the drawing. Takes effect on the next frame.
  void setFit(rive::Fit fit);
  rive::Fit fit() const { return m_fit; }

  // The artboard's authored size, before any viewport resize. Zero when
  // nothing is loaded.
  rive::Vec2D designSize() const { return m_designSize; }

  // Not inline: pausing also has to reach the scripting context, so a script
  // cannot fire audio over a frozen scene.
  void setPaused(bool paused);
  bool paused() const { return m_paused; }

  // Plays the builds loaded from here on in a child process where there can
  // be one, stopped once a frame of its has taken frameLimit.
  void setIsolated(
      bool isolated,
      std::chrono::milliseconds frameLimit = std::chrono::seconds(5))
  {
    m_isolated = isolated;
    m_isolatedFrameLimit = frameLimit;
  }
  // A build whose scripts its check never started fails to load rather than
  // play here when it cannot play in a process of its own.
  void setProcessOnly(bool only) { m_processOnly = only; }
  // Whether the build it shows plays in a child process.
  bool isolated() const { return m_lanePreview != nullptr; }
  // Whether a load setIsolated asks for plays in a child process.
  bool isolates() const;
  bool hasScene() const { return m_artboard != nullptr || isolated(); }
  // What a command the scene cannot take is answered with.
  std::string unreached(const char* otherwise) const;

  void setScriptingVMHooks(ScriptingVMHooks hooks)
  {
    m_vmHooks = std::move(hooks);
  }

  // What AnimaScript reads with Context.arg.
  void setScriptArgs(std::unordered_map<std::string, std::string> args)
  {
    m_scriptArgs = std::move(args);
  }

  // The name a console line gives the script file a call site names,
  // shown as is when unset.
  void setWasmSourceName(std::function<std::string(const std::string&)> name)
  {
    m_wasmSourceName = std::move(name);
  }

  // How to open a url a script reported. Desktop hands it to the OS;
  // device hosts leave it unset and the log line is the whole story.
  void setUrlOpener(std::function<bool(const std::string&)> opener)
  {
    m_urlOpener = std::move(opener);
  }

  // Fired after a load or artboard switch, for hosts that mirror the
  // artboard list in a menu.
  void setSceneChangedCallback(std::function<void()> callback)
  {
    m_sceneChanged = std::move(callback);
  }

private:
  void applyTitle();
  // What follows a scene's view model being bound, or it having none.
  void dataBound();
  bool overridesPastMirror() const;
  void sceneChanged();
  void teardownScene();
  void takeCursorProperty(const std::string* cursorProperty);
  void showLanePreview(
      std::unique_ptr<LanePreview> preview,
      const std::string& preferArtboard,
      const std::string* cursorProperty);
  rive::AABB sceneBounds() const;
#ifdef WITH_RIVE_SCRIPTING_LUAU
  void releaseHookedVM(rive::rcp<rive::ScriptingVM>& vm);
#endif
#ifdef WITH_RIVE_SCRIPTING_WASM
  std::function<void(const char*, size_t)> wasmPrintSink();
  void appendWasmLine(const std::string& text, bool isError);
#endif
  void advanceScene(float elapsed);
  // The injectors' two moves: deliver an event to the scene, and let a
  // frame pass so the machine sees it. Headless, the first runs the event
  // and the second advances 1/60 s; with live injection both queue, and
  // advanceScene plays the queue a frame at a time.
  void injectEvent(std::function<void()> event);
  void injectFrame();
  void playInjectedFrame();
  void takeFirstFrame();
  void settleLanes();
  // Web runtimes decode images after a file loads, so their size reads 0x0
  // through init and the first frame. Mirror that here so a script that
  // sizes things from an image too early fails in the preview as well.
  void hideImageSizes();
  // True when sizes were hidden until now. A draw that reveals runs an
  // update pass first, so layout sized from the image sees the real size.
  bool revealImageSizes();
  void revealBeforeDraw();
  // Tells the artboard of a headset session's changes, once the frame has
  // latched the headset.
  void startViews();
  void drawViews();
  // Plays a real headset's pointer on the panel to the scene.
  void pointViews(evi::Window* window);
  evi::PointerEvent m_headsetPointer;
  bool m_headsetPressed = false;
  bool m_headsetPressBegan = false;
  bool m_headsetOver = false;
  // The mouse button is the simulated headset's select.
  void selectViews(bool pressed);
  // drawArtboard's body, run with image sizes revealed.
  bool drawArtboardInstance(
      const std::string& name,
      rive::Renderer* renderer,
      const rive::AABB& box);
  // Acts on the events a state machine reports (reportSceneEvents). Pushed,
  // as reportedEventCount() is already 0 when an advance returns.
  void notify(
      const std::vector<rive::EventReport>& events,
      rive::NestedArtboard* context) override;
  void eventLine(const std::string& line) override;
  void eventUrl(const std::string& url) override;
  bool deliverKey(const evi::KeyboardEvent& event, bool isPressed);
  // A replayed finger arrives as it presses, the move then the down a
  // platform delivers for a real one, and is gone once it lifts, which a
  // real one's up shares.
  void landFinger(rive::Vec2D position, int pointerId);
  void liftFinger(rive::Vec2D position, int pointerId);
  void submitGamepadConnected(int32_t deviceId);
  void submitGamepads(const std::vector<uint8_t>& batch);
  // The viewport a capture drives explicitly; the window overloads read it
  // off the live surface.
  void applyViewport(uint32_t width, uint32_t height, float scale);
  void applyViewport(evi::Window* window);
  rive::Mat2D viewTransform(uint32_t width, uint32_t height, float scale) const;
  rive::Mat2D viewTransform(evi::Window* window) const;
  rive::Vec2D toArtboard(evi::Window* window, float x, float y);
  /// Maps a window-space delta into artboard space. Same transform as
  /// toArtboard with the translation dropped.
  rive::Vec2D toArtboardDelta(evi::Window* window, float dx, float dy);
  void drawDeferred(evi::Window* window, double elapsed);
  bool renderOffscreen(
      evi::Window* target,
      float scale,
      uint32_t clearColor = 0xFF1D1D1D);
  // Steps and draws frames into target, timing each one's advance and
  // render and, when asked, its GPU passes. False once a render fails.
  bool timeFrames(
      evi::Window* target,
      uint32_t frames,
      bool gpuTimes,
      MeasuredFrames& measured);
  // The target drawFrames draws into, laid out to match.
  evi::Window* frameTarget(uint32_t width, uint32_t height);
  std::unique_ptr<evi::Window> m_frameTarget;
  void applyDataOverrides(rive::ViewModelInstanceRuntime* runtime);
  // Writes path on the bound instance, or on a global under
  // "globals/<name>/", the spelling the data dump writes. Returns why not.
  std::string assignData(
      rive::ViewModelInstanceRuntime* bound,
      const std::string& path,
      const std::string& value);
  // Before a key or text event: settles the first one into an unfocused
  // scene and, unless what is null, says when nothing is focused for it.
  void settleFocus(const char* what);
  void bindGlobalRuntimes();
  void applyWindowChrome();
  // Finds the cursor property on the bound view model, reporting once when
  // it is missing or the wrong type.
  void resolveCursorProperty();
  // Reads the cursor property after an advance and fires the callback on a
  // change.
  void pollCursor();
  void setCursorRequest(evi::CursorShape shape);

  LogSink& m_log;
  bool m_inlineReplay;
  bool m_followGpuFrames = false;
  bool m_paused = false;
  bool m_isolated = false;
  bool m_processOnly = false;
  std::chrono::milliseconds m_isolatedFrameLimit{0};
  // The scene in place of m_file and all under it.
  std::unique_ptr<LanePreview> m_lanePreview;
  rive::SceneKeys m_keys;

  rive::Factory* m_importFactory = nullptr;
  evi::GraphicsContext* m_gc = nullptr;
  evi::Window* m_window = nullptr;

#ifdef RIVE_CANVAS
  // Declared before the file: deferred resources record their destruction
  // into the session, so it must outlive them.
  std::unique_ptr<DeferredDisplay> m_display;
  // Set by RIVE_LATENCY_PROBE; stamps pointer events and the frames that
  // carry them.
  std::shared_ptr<LatencyProbe> m_latencyProbe;
#endif
  rive::rcp<rive::File> m_file;
#ifdef WITH_RIVE_SCRIPTING_LUAU
  // The hooks' VM for m_file, released after it.
  rive::rcp<rive::ScriptingVM> m_vm;
#endif
  ScriptingVMHooks m_vmHooks;
  std::function<std::string(const std::string&)> m_wasmSourceName;
  std::unordered_map<std::string, std::string> m_scriptArgs;
  std::unique_ptr<rive::ArtboardInstance> m_artboard;
  std::unique_ptr<rive::StateMachineInstance> m_stateMachine;
  std::unique_ptr<rive::LinearAnimationInstance> m_animation;
  size_t m_artboardIndex = 0;
  rive::Fit m_fit = rive::Fit::layout;
  rive::Alignment m_alignment = rive::Alignment::center;
  // Captured as the instance is made, since a layout-fit viewport
  // overwrites the artboard's own width and height on the first frame.
  rive::Vec2D m_designSize = {0.0f, 0.0f};
  std::vector<std::pair<std::string, std::string>> m_dataOverrides;
  std::vector<std::string> m_dataOverrideErrors;
  // Held for the life of the scene so change tracking spans the run.
  rive::rcp<rive::ViewModelInstanceRuntime> m_viewModelRuntime;
  std::vector<std::pair<std::string, rive::rcp<rive::ViewModelInstanceRuntime>>>
      m_globalRuntimes;
  std::function<void(rive::ViewModelInstanceRuntime*)> m_boundCallback;
  std::function<void(float)> m_advancedCallback;
  bool m_settleLanes = false;
  std::chrono::milliseconds m_settlePatience{0};
  std::chrono::milliseconds m_settleReport{0};
  std::string m_settleWarning;
  std::vector<std::string> m_settleParked;
  // Advances since the load, which the settle lines name.
  uint32_t m_framesAdvanced = 0;
#ifdef WITH_RIVE_SCRIPTING_WASM
  std::unique_ptr<AudioCapture> m_audioCapture;
#endif
  // Native chrome last handed to setWindowChrome, re-applied on each bind.
  float m_chromeTitleBarHeight = 0.0f;
  float m_chromeControlsWidth = 0.0f;
  bool m_semanticsEnabled = false;
  std::unique_ptr<SemanticsTree> m_semantics;

  // Mirror of each connected gamepad's button and axis values, so a freshly
  // created state machine (e.g. after a hot reload) can be re-synced with a
  // connected record carrying the current state.
  struct GamepadDevice
  {
    std::vector<float> buttons;
    std::vector<float> axes;
  };
  std::map<int32_t, GamepadDevice> m_gamepads;

  std::function<void()> m_sceneChanged;
  std::function<bool(const std::string&)> m_urlOpener;

  // set by drawInto: the viewport is this box, not the window
  struct Embed
  {
    bool active = false;
    rive::AABB box;
    float scale = 1.0f;
  };
  Embed m_embed;
  SceneOverlay* m_overlay = nullptr;
  SceneFrameTimings m_frameTimings;
  float m_hiddenFrameRate = kDefaultHiddenFrameRate;
  // Elapsed time undrawn ticks have not yet handed the scene.
  double m_heldElapsed = 0.0;
  // Paced: steps drawn frames by whole refreshes.
  RefreshStepper m_refreshStepper;
  // Scene time advanced since the last recorded frame, which a hidden
  // window still records every kHiddenDrawInterval.
  double m_undrawnSeconds = 0.0;
  bool m_scriptWarning = false;
  // Error sinks take any thread.
  std::atomic<bool> m_scriptErrored{false};
  uint32_t sceneHeight(evi::Window* window) const;
  void drawOverlay(
      evi::Window* window,
      rive::Renderer& renderer,
      rive::Factory* factory,
      double elapsed);
  uint32_t m_lastWidth = 0;
  uint32_t m_lastHeight = 0;
  float m_lastScale = 1.0f;
  // Last pointer position in artboard space, where an exit is reported.
  rive::Vec2D m_lastPointer = {0.0f, 0.0f};

  std::string m_cursorProperty;
  std::string m_projectName;
  std::function<void(evi::CursorShape)> m_cursorCallback;
  evi::CursorShape m_cursorRequest = evi::CursorShape::arrow;
  // Brings the window's pointer lock in line with what the scene wants.
  void syncPointerLock();
  void answerPointerLock(bool locked);
  // Tells the scene how many pixels its units are drawn at.
  void syncDeviceScale(evi::Window* window);
  PointerLockCallback m_pointerLockCallback;
  bool m_pointerLocked = false;
  // What the cursor property resolved to at bind. Looked up again on each
  // poll rather than held as a pointer: the wrapper owning it can be
  // replaced when a nested view model is swapped.
  enum class CursorKind
  {
    none,
    string,
    enumType,
  };
  CursorKind m_cursorKind = CursorKind::none;
  std::string m_cursorLastValue;
  bool m_cursorHasValue = false;
  // Names already reported as unknown for this scene, so a script writing
  // one every frame says it once.
  std::set<std::string> m_cursorWarned;
  // The last script tiers logged, so reloads repeat them only on a change.
  std::vector<std::string> m_tierLines;
  // Synthesised-gesture clock, advanced by advanceScene. Scroll physics
  // derives fling velocity from event timestamps under
  // File::deterministicMode; without this it reads the wall clock and a
  // replayed gesture carries whatever speed the machine happened to run at.
  float m_replayClock = 0.0f;
  bool m_imageSizesHidden = false;
  // The one settling frame settleFocus grants a scene before its first key
  // or text; reset per load.
  bool m_keySettled = false;
  // Set per artboard selected; takeFirstFrame clears it.
  bool m_firstFramePending = false;
  // See setLiveInjection. Each entry is one frame's events; m_injectOpen
  // collects the frame being queued until injectFrame closes it. Cleared
  // with the scene, since the events reach into its state machine.
  bool m_liveInjection = false;
  // Whether the synthetic pad will be connected once the queued frames
  // have played; injectGamepad checks this, not m_gamepads, while frames
  // are queued.
  bool m_padProjected = false;
  uint64_t m_drawnFrames = 0;
  uint64_t m_injectionDrops = 0;
  // Drops the queued frames with the state machine they reach into.
  void dropInjection();
  int32_t syntheticDeviceId() const;
  std::deque<std::vector<std::function<void()>>> m_injectSteps;
  std::vector<std::function<void()>> m_injectOpen;
};

#ifdef RIVE_CLI_TESTS
// Update passes run settling image-size reveals, so a test can bound them.
size_t settlePassCountForTesting();
void resetSettlePassCountForTesting();
#endif
} // namespace rive::cli
#endif
