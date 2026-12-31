#ifndef _RIVE_CLI_PLAYER_LANE_PREVIEW_HPP_
#define _RIVE_CLI_PLAYER_LANE_PREVIEW_HPP_

#include "rive/math/aabb.hpp"
#include "rive/scripted/artboard_lane.hpp"
#include "rive_cli/player/log_sink.hpp"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rive::cli
{

// What a preview's child process is started with, and its whole life,
// returning its exit code.
extern const char* const kPreviewChildArgument;
int runPreviewChild();
// The same over a socket the host handed over, as an Android app's child is.
int runPreviewChild(int socket);
// The audio buffer a preview's child opens its device with, as the window
// opened its own.
void previewAudioBuffer(uint32_t frames);

class SceneEventSink;

// A build's riv played in a child process and drawn here, so a script that
// never returns is stopped with its process instead of holding ours.
class LanePreview
{
public:
  struct Source
  {
    rive::Span<const uint8_t> riv;
    std::string assetsDirectory;
    std::unordered_map<std::string, std::string> scriptArgs;
    // A script's name in the build to the one its author knows.
    std::function<std::string(const std::string&)> sourceName;
    // Takes what its events did, as the window's own scene's.
    SceneEventSink* events = nullptr;
    // How long its load, then each of its frames, may take.
    std::chrono::milliseconds loadLimit = std::chrono::seconds(30);
    std::chrono::milliseconds frameLimit = std::chrono::seconds(5);
    // No thread stands in when its process cannot start.
    bool processOnly = false;
  };

  // Whether this build can play a preview in a child process at all.
  static bool available();
  // Waits for the file to load. Null where factory has no child process to
  // give, which unavailable says, and when the file fails to load.
  static std::unique_ptr<LanePreview> load(
      rive::Factory* factory,
      const Source& source,
      LogSink& log,
      bool& unavailable);

  size_t artboardCount() const { return m_lane->artboards().size(); }
  const std::string& artboardName(size_t index) const
  {
    return m_lane->artboards()[index].name;
  }
  size_t artboardIndex() const { return m_artboard; }
  void select(size_t index);
  // The artboard as authored, and as it is sized now.
  rive::Vec2D designSize() const
  {
    return m_lane->artboards()[m_artboard].size;
  }
  rive::AABB bounds() const;
  void resize(float width, float height);
  void displayScale(float scale) { m_lane->displayScale(scale); }
  void playing(bool on) { m_lane->playing(on); }

  void advance(float seconds);
  bool holdsPasses() const { return m_lane->holdsPasses(); }
  void draw(rive::Renderer& renderer);
  void pointer(
      rive::ArtboardLane::Pointer kind,
      rive::Vec2D position,
      int id,
      rive::PointerButton button = rive::PointerButton::primary);
  void canLockPointer(bool value) { m_lane->canLockPointer(m_instance, value); }
  // Whether the scene wants the pointer locked, as far as the lane has said.
  bool pointerLockWanted() const
  {
    return !m_stopped && m_lane->answers(m_instance).pointerLockWanted;
  }
  bool pointerLockUnadjusted() const
  {
    return m_lane->answers(m_instance).pointerLockUnadjusted;
  }
  void pointerLockChanged(bool locked)
  {
    m_lane->pointerLockChanged(m_instance, locked);
  }
  void deviceScale(rive::Vec2D scale)
  {
    m_lane->deviceScale(m_instance, scale);
  }
  void scroll(rive::Vec2D position, const rive::ScrollEvent& event, float time);
  void key(
      rive::Key key,
      rive::KeyModifiers modifiers,
      bool pressed,
      bool repeat);
  void text(const std::string& text);
  void gamepads(const std::vector<uint8_t>& batch)
  {
    m_lane->gamepads(m_instance, batch);
  }
  // What the lane said of the input given so far, waited on a moment when
  // some that may move focus came since it was last asked.
  rive::ArtboardLane::Answers answers();
  // Whether a press at position would land on something, asked of the lane.
  bool hits(rive::Vec2D position);
  // The shown artboard's view model as the window reads and writes it; null
  // without one.
  rive::rcp<rive::ViewModelInstance> data() { return m_lane->data(m_instance); }

  // Whether a script of its ran past its limit and took the process along.
  bool stopped() const { return m_stopped; }
  bool scriptErrored() const { return m_scriptErrored.load(); }

private:
  LanePreview(LogSink& log) : m_log(log) {}
  void logged(bool error, const std::string& text);
  void heedStop();

  LogSink& m_log;
  std::function<std::string(const std::string&)> m_sourceName;
  SceneEventSink* m_events = nullptr;
  std::unique_ptr<rive::ArtboardLane> m_lane;
  rive::ArtboardLane::Instance m_instance = 0;
  bool m_open = false;
  bool m_inputUnanswered = false;
  size_t m_artboard = 0;
  std::chrono::milliseconds m_frameLimit{0};
  bool m_stopped = false;
  std::atomic<bool> m_scriptErrored{false};
};

} // namespace rive::cli
#endif
