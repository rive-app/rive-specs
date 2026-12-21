#ifndef _RIVE_CLI_PLAYER_SCENE_THREAD_HPP_
#define _RIVE_CLI_PLAYER_SCENE_THREAD_HPP_
#ifdef RIVE_CANVAS

#include "rive_cli/player/scene_view.hpp"
#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace rive::cli
{

// A SceneView on a thread of its own, recording into a session of its own.
// Its scripts, its advance and the recording of its draws all run there, so a
// script that is slow, or stopped, holds that thread and not the one showing
// the scene.
class SceneThread
{
public:
  // What lives on the scene's thread beside the scene, a debugger say.
  class Companion
  {
  public:
    virtual ~Companion() = default;
    // On the scene's thread: before the scene loads anything under it, at
    // the start of each of its turns, and once the scene is gone.
    virtual void attach(SceneView&) = 0;
    virtual void turn(SceneView&) = 0;
    virtual void detach() = 0;
    // Ahead of detach() when the scene lives on without it: the scene gives
    // up whatever it made that reaches back here.
    virtual void leave(SceneView&) {}
    // On any thread: whether it holds the scene's thread for now, as a
    // script stopped in a debugger does, and letting go of it at the end.
    virtual bool holding() const = 0;
    virtual void release() = 0;
  };

  // The scene as of the last thing its thread did.
  struct State
  {
    // Artboard coordinates to window points.
    rive::Mat2D transform;
    // Whether focus in the scene takes keys.
    bool wantsKeyboard = false;
    evi::CursorShape cursor = evi::CursorShape::arrow;
  };

  // What the thread draws in place of its scene while one is set, an
  // editor's own kind of scene say. Used on the scene's thread only.
  class Stage
  {
  public:
    virtual ~Stage() = default;
    // Inside `box`, `elapsed` after its last frame. What it returns stays
    // with the picture, which handed() gives once that is handed on.
    virtual std::shared_ptr<const void> draw(
        rive::Renderer& renderer,
        const rive::AABB& box,
        double elapsed) = 0;
    // What the showing thread reads of it after each turn, asked of the
    // first surface's only.
    virtual void tell(State& state) const = 0;
  };

  // `splice` asks for its pictures drawn into the window's own frame, with no
  // canvas between, where the window records its frames.
  SceneThread(
      evi::GraphicsContext*,
      LogSink&,
      Companion* = nullptr,
      const char* name = "rive.preview.scene",
      bool splice = false);
  ~SceneThread();
  // Whether it got that. A picture is then drawn at the size it was drawn
  // for, cut to where it is asked, and not stretched.
  bool spliced() const;

  // Puts another beside the scene, none for null, after everything posted,
  // and waits: the one before is let go of and detached by the return.
  void accompany(Companion* companion);

  // Runs on the scene's thread, after everything posted, and waits for it
  // and for state() to tell of it.
  void run(const std::function<void(SceneView&)>& work);
  // Queued for the scene's thread, in order.
  void post(std::function<void(SceneView&)> work);

  // A surface past 0 is a picture beside the scene's, drawn only with a stage.
  // In order with what was posted: frames from then on draw the stage, or the
  // scene with null. Returns the number of the first frame asked for after.
  uint64_t stage(std::shared_ptr<Stage> stage, uint32_t surface = 0);
  // Waits for what was posted so far to run and state() to tell of it, as
  // long as `limit`. With a companion, a frame's worth at most, and not at
  // all on a thread it holds. False when it gave up.
  bool settle(std::optional<std::chrono::milliseconds> limit = std::nullopt);

  // Asks for a frame inside box, `elapsed` after the last, which adds up on a
  // busy scene. Only an immediate window waits, and only for a frame it shows.
  void render(
      evi::Frame* frame,
      const rive::AABB& box,
      float scale,
      double elapsed,
      bool shown = true,
      uint32_t surface = 0);
  // Hands on what the scene's thread recorded without asking it for a
  // frame, for a scene that is loaded but not shown.
  void present(evi::Frame* frame);
  // A frame the scene's thread drew.
  struct Picture
  {
    // Its number, 0 for none.
    uint64_t frame = 0;
    // What it was drawn inside. draw() stretches it to where it is asked,
    // unless spliced().
    rive::AABB box;
    // What its stage's draw returned, null with no stage.
    std::shared_ptr<const void> told;
  };
  // The last frame handed on.
  Picture handed(uint32_t surface = 0) const;
  // Composites the last frame handed on.
  void draw(
      rive::Renderer&,
      float x,
      float y,
      float width,
      float height,
      uint32_t surface = 0);

  State state() const;

  // Hands the lines the scene logged since the last call to the sink, on
  // the thread that owns the sink.
  void flushLog();

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace rive::cli

#endif // RIVE_CANVAS
#endif
