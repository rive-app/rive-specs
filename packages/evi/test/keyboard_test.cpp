#include "catch_amalgamated.hpp"
#include "evi/app.hpp"
#include "evi/window.hpp"
#include "../src/platform/held_keys.hpp"
#include "../src/platform/macos/macos_keys.hpp"

#include <vector>

using namespace evi;
namespace flags = evi::mac_flags;

namespace
{
class KeyWindow : public Window
{
public:
  uint32_t width() const override { return 0; }
  uint32_t height() const override { return 0; }
  Frame* beginFrame() override { return nullptr; }
  void endFrame(Frame*) override {}
};

class KeyUpApp : public App
{
public:
  void onKeyUp(Window* window, const KeyboardEvent& event) override
  {
    windows.push_back(window);
    ups.push_back(event);
  }

  std::vector<Window*> windows;
  std::vector<KeyboardEvent> ups;
};

// What the app hears from a run of flagsChanged: events: the key and
// whether it went down (a Caps Lock press reads as down, then up).
struct Heard
{
  KeyCode key;
  bool down;
  bool operator==(const Heard& other) const
  {
    return key == other.key && down == other.down;
  }
};

using FlagsEvents = std::initializer_list<std::pair<uint16_t, uint64_t>>;

std::vector<Heard> feed(HeldKeys& held, HeldKeys& stale, FlagsEvents events)
{
  std::vector<Heard> heard;
  for (auto [keyCode, eventFlags] : events)
  {
    MacKeyChange change = macFlagsChanged(keyCode, eventFlags, held, stale);
    if (change.down)
    {
      heard.push_back({change.key, true});
    }
    if (change.up)
    {
      heard.push_back({change.key, false});
    }
  }
  return heard;
}

std::vector<Heard> feed(HeldKeys& held, FlagsEvents events)
{
  HeldKeys stale;
  return feed(held, stale, events);
}

constexpr uint16_t kLeftShift = 0x38;
constexpr uint16_t kRightShift = 0x3C;
constexpr uint16_t kLeftControl = 0x3B;
constexpr uint16_t kCapsLock = 0x39;
constexpr uint16_t kFunction = 0x3F;
} // namespace

TEST_CASE("HeldKeys tracks physical keys", "[keyboard]")
{
  HeldKeys held;
  CHECK(held.press(13, KeyCode::W));
  CHECK_FALSE(held.press(13, KeyCode::W));
  CHECK(held.isHeld(13));
  CHECK(held.release(13) == KeyCode::W);
  CHECK_FALSE(held.isHeld(13));
  // An up for a down this window never delivered is not the app's.
  CHECK(held.release(13) == std::nullopt);
}

TEST_CASE("HeldKeys keeps keys that share a KeyCode apart", "[keyboard]")
{
  // Both Shifts read as LeftShift where the platform cannot tell sides:
  // the last release, the one without Shift in its modifiers, still lands.
  HeldKeys held;
  CHECK(held.press(1, KeyCode::LeftShift));
  CHECK(held.press(2, KeyCode::LeftShift));
  CHECK(held.release(1) == KeyCode::LeftShift);
  CHECK(held.release(2) == KeyCode::LeftShift);

  // Keypad and number row digits.
  CHECK(held.press(10, KeyCode::Num1));
  CHECK(held.press(87, KeyCode::Num1));
  CHECK(held.release(87) == KeyCode::Num1);
  CHECK(held.release(10) == KeyCode::Num1);
}

TEST_CASE("HeldKeys ups report the KeyCode of their down", "[keyboard]")
{
  // Shift+1 translates to no key on press; with Shift let go first, the
  // release alone would translate to Num1.
  HeldKeys held;
  held.press(10, KeyCode::Unknown);
  CHECK(held.release(10) == KeyCode::Unknown);
}

TEST_CASE("HeldKeys releases what is still down", "[keyboard]")
{
  HeldKeys held;
  held.press(13, KeyCode::W);
  held.press(1, KeyCode::LeftShift);
  held.press(2, KeyCode::LeftShift);
  held.press(0, KeyCode::A);
  held.release(0);

  KeyWindow window;
  KeyUpApp app;
  held.releaseAll(&app, &window);
  REQUIRE(app.ups.size() == 3);
  CHECK(app.ups[0].key == KeyCode::W);
  CHECK(app.ups[1].key == KeyCode::LeftShift);
  CHECK(app.ups[2].key == KeyCode::LeftShift);
  CHECK(app.ups[1].modifiers == ModifierKeys::None);
  CHECK(app.windows[0] == &window);
  CHECK_FALSE(held.isHeld(13));

  held.releaseAll(&app, &window);
  CHECK(app.ups.size() == 3);
}

TEST_CASE("macOS modifier keys map left and right", "[keyboard][macos]")
{
  struct Case
  {
    uint16_t keyCode;
    uint64_t down;
    KeyCode key;
  };
  const Case cases[] = {
      {0x38, flags::Shift | flags::LeftShift, KeyCode::LeftShift},
      {0x3C, flags::Shift | flags::RightShift, KeyCode::RightShift},
      {0x3B, flags::Control | flags::LeftControl, KeyCode::LeftControl},
      {0x3E, flags::Control | flags::RightControl, KeyCode::RightControl},
      {0x3A, flags::Option | flags::LeftOption, KeyCode::LeftAlt},
      {0x3D, flags::Option | flags::RightOption, KeyCode::RightAlt},
      {0x37, flags::Command | flags::LeftCommand, KeyCode::LeftSuper},
      {0x36, flags::Command | flags::RightCommand, KeyCode::RightSuper},
  };
  for (const Case& c : cases)
  {
    HeldKeys held;
    CHECK(
        feed(held, {{c.keyCode, c.down}, {c.keyCode, 0}}) ==
        std::vector<Heard>{{c.key, true}, {c.key, false}});
    CHECK_FALSE(held.isHeld(c.keyCode));
  }
}

TEST_CASE("macOS modifier sides overlap", "[keyboard][macos]")
{
  HeldKeys held;
  // The shared Shift flag stays set until both sides are up.
  CHECK(
      feed(
          held,
          {
              {kLeftShift, flags::Shift | flags::LeftShift},
              {kRightShift,
               flags::Shift | flags::LeftShift | flags::RightShift},
              {kLeftShift, flags::Shift | flags::RightShift},
              {kRightShift, 0},
          }) == std::vector<Heard>{
                    {KeyCode::LeftShift, true},
                    {KeyCode::RightShift, true},
                    {KeyCode::LeftShift, false},
                    {KeyCode::RightShift, false}});
}

TEST_CASE("macOS modifier downs and ups alternate", "[keyboard][macos]")
{
  HeldKeys held;
  CHECK(
      feed(
          held,
          {
              {kLeftShift, flags::Shift | flags::LeftShift},
              {kLeftShift, flags::Shift | flags::LeftShift},
          }) == std::vector<Heard>{{KeyCode::LeftShift, true}});
  CHECK(
      feed(held, {{kLeftShift, 0}, {kLeftShift, 0}}) ==
      std::vector<Heard>{{KeyCode::LeftShift, false}});
  // A release for a press made in another window is not the app's.
  CHECK(feed(held, {{kLeftControl, 0}}).empty());
}

TEST_CASE("macOS modifier without device bits toggles", "[keyboard][macos]")
{
  HeldKeys held;
  CHECK(
      feed(
          held,
          {
              {kLeftShift, flags::Shift},
              {kRightShift, flags::Shift},
              {kLeftShift, flags::Shift},
              {kRightShift, 0},
          }) == std::vector<Heard>{
                    {KeyCode::LeftShift, true},
                    {KeyCode::RightShift, true},
                    {KeyCode::LeftShift, false},
                    {KeyCode::RightShift, false}});
}

TEST_CASE("macOS Caps Lock toggles read as whole presses", "[keyboard][macos]")
{
  HeldKeys held;
  std::vector<Heard> press{
      {KeyCode::CapsLock, true},
      {KeyCode::CapsLock, false}};
  CHECK(feed(held, {{kCapsLock, flags::CapsLock}}) == press);
  CHECK(feed(held, {{kCapsLock, 0}}) == press);
  CHECK_FALSE(held.isHeld(kCapsLock));
}

TEST_CASE("macOS keys outside the table are ignored", "[keyboard][macos]")
{
  HeldKeys held;
  CHECK(feed(held, {{kFunction, 1 << 23}, {kFunction, 0}}).empty());
}

TEST_CASE("macOS held modifiers release on focus loss", "[keyboard][macos]")
{
  HeldKeys held;
  feed(
      held,
      {
          {kLeftControl, flags::Control | flags::LeftControl},
          {kLeftShift,
           flags::Control | flags::Shift | flags::LeftControl |
               flags::LeftShift},
      });
  KeyWindow window;
  KeyUpApp app;
  held.releaseAll(&app, &window);
  REQUIRE(app.ups.size() == 2);
  CHECK(app.ups[0].key == KeyCode::LeftControl);
  CHECK(app.ups[1].key == KeyCode::LeftShift);
  // Back in focus with both still down: a right press is heard, but the
  // left release, with Shift still set by the right, is not a press.
  constexpr uint64_t kControl = flags::Control | flags::LeftControl;
  CHECK(
      feed(
          held,
          {
              {kRightShift,
               kControl | flags::Shift | flags::LeftShift | flags::RightShift},
              {kLeftShift, kControl | flags::Shift | flags::RightShift},
          }) == std::vector<Heard>{{KeyCode::RightShift, true}});
}

TEST_CASE(
    "macOS late modifier releases after focus loss are dropped",
    "[keyboard][macos]")
{
  // Both Shifts down, without device bits, when focus goes.
  HeldKeys held;
  HeldKeys stale;
  feed(held, stale, {{kLeftShift, flags::Shift}, {kRightShift, flags::Shift}});
  macModifiersFocusLost(held, stale);
  KeyUpApp app;
  held.releaseAll(&app, nullptr);
  CHECK(app.ups.size() == 2);

  // Back with both still down: letting go of the left, Shift still set by
  // the right, is its late release, not a press.
  macModifiersClear(flags::Shift, stale);
  CHECK(feed(held, stale, {{kLeftShift, flags::Shift}, {kRightShift, 0}})
            .empty());
  CHECK(
      feed(held, stale, {{kLeftShift, flags::Shift}}) ==
      std::vector<Heard>{{KeyCode::LeftShift, true}});
}

TEST_CASE("macOS modifiers let go while away press again", "[keyboard][macos]")
{
  HeldKeys held;
  HeldKeys stale;
  feed(held, stale, {{kLeftShift, flags::Shift}});
  macModifiersFocusLost(held, stale);
  KeyUpApp app;
  held.releaseAll(&app, nullptr);

  // Focus returns with Shift clear.
  macModifiersClear(0, stale);
  CHECK(
      feed(held, stale, {{kLeftShift, flags::Shift}}) ==
      std::vector<Heard>{{KeyCode::LeftShift, true}});
}
