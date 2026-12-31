#ifndef _EVI_EVENT_HPP_
#define _EVI_EVENT_HPP_

#include <cstddef>
#include <cstdint>
#include <string>

namespace evi
{

class Window;

enum class KeyCode : uint32_t
{
  Unknown = 0,
  Space = 32,
  Apostrophe = 39,
  Comma = 44,
  Minus = 45,
  Period = 46,
  Slash = 47,
  Num0 = 48,
  Num1,
  Num2,
  Num3,
  Num4,
  Num5,
  Num6,
  Num7,
  Num8,
  Num9,
  Semicolon = 59,
  Equal = 61,
  A = 65,
  B,
  C,
  D,
  E,
  F,
  G,
  H,
  I,
  J,
  K,
  L,
  M,
  N,
  O,
  P,
  Q,
  R,
  S,
  T,
  U,
  V,
  W,
  X,
  Y,
  Z,
  LeftBracket = 91,
  Backslash = 92,
  RightBracket = 93,
  GraveAccent = 96,
  Escape = 256,
  Enter = 257,
  Tab = 258,
  Backspace = 259,
  Insert = 260,
  Delete = 261,
  Right = 262,
  Left = 263,
  Down = 264,
  Up = 265,
  PageUp = 266,
  PageDown = 267,
  Home = 268,
  End = 269,
  CapsLock = 280,
  ScrollLock = 281,
  NumLock = 282,
  PrintScreen = 283,
  F1 = 290,
  F2,
  F3,
  F4,
  F5,
  F6,
  F7,
  F8,
  F9,
  F10,
  F11,
  F12,
  LeftShift = 340,
  LeftControl = 341,
  LeftAlt = 342,
  LeftSuper = 343,
  RightShift = 344,
  RightControl = 345,
  RightAlt = 346,
  RightSuper = 347,
};

enum class ModifierKeys : uint32_t
{
  None = 0,
  Shift = 1 << 0,
  Control = 1 << 1,
  Alt = 1 << 2,
  Super = 1 << 3,
};

inline ModifierKeys operator|(ModifierKeys a, ModifierKeys b)
{
  return static_cast<ModifierKeys>(
      static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
inline bool operator&(ModifierKeys a, ModifierKeys b)
{
  return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) != 0;
}

// Where a scroll event sits in its gesture. A detented wheel only ever
// produces update.
enum class ScrollPhase : uint8_t
{
  begin = 0,
  update = 1,
  // The user released and the platform sends no momentum, so the consumer
  // owns the fling.
  end = 2,
  // Platform-generated after release.
  momentum = 3,
  // Contact landed during momentum.
  inertiaCancel = 4,
};

enum class PointerButton : uint8_t
{
  None = 0,
  Left = 1,
  Right = 2,
  Middle = 3,
};

// What produced a pointer event. A mouse keeps hovering after a release and
// leaves through onPointerExit; a finger or a pen is gone once it lifts, and
// no exit follows for it.
enum class PointerKind : uint8_t
{
  mouse = 0,
  touch = 1,
  pen = 2,
};

struct KeyboardEvent
{
  KeyCode key = KeyCode::Unknown;
  ModifierKeys modifiers = ModifierKeys::None;
  bool isRepeat = false;
  // Printable layout text with Control removed, preserving Shift/Option.
  // macOS supplies this on Control key events; it does not emit textInput.
  std::string textIgnoringControl;
};

struct PointerEvent
{
  float x = 0;
  float y = 0;
  float scrollX = 0;
  float scrollY = 0;
  PointerButton button = PointerButton::None;
  ModifierKeys modifiers = ModifierKeys::None;
  // Stable for as long as its finger is down, and reused once it lifts.
  // Always 0 for a mouse.
  uint32_t touchIndex = 0;
  // scrollX/scrollY stay in the platform's own units: lines for a detented
  // wheel, pixels for a precise device. These say which.
  ScrollPhase scrollPhase = ScrollPhase::update;
  bool preciseScroll = false;
  PointerKind kind = PointerKind::mouse;
  // When the platform saw the event, in evi::hostTime() seconds. Zero where
  // the platform does not say.
  double timestamp = 0;
  // How far a move went, which a locked pointer's position does not show.
  // Zero where the platform does not say.
  float movementX = 0;
  float movementY = 0;
  // A finger that did not lift: the system took the touch over. iOS only.
  bool cancelled = false;
};

// Incremental pinch zoom, separate from two-finger scroll/pan. Coordinates
// are window-content points, like PointerEvent. 1 means no change; >1 zooms
// in and (0,1) zooms out. Backends must not apply scroll direction settings.
struct MagnifyEvent
{
  float x = 0;
  float y = 0;
  float scaleFactor = 1;
};

// Gamepad inputs use the W3C Standard Gamepad layout: button indices 0-16
// (south, east, west, north, shoulders, triggers, back, forward, stick clicks,
// dpad, start) and axis indices 0-5 (left x/y, right x/y, left/right trigger).
enum class GamepadInputKind : uint8_t
{
  button = 0,
  axis = 1,
};

constexpr uint8_t kGamepadStandardButtonCount = 17;
constexpr uint8_t kGamepadStandardAxisCount = 6;

struct GamepadInfo
{
  int32_t deviceId = 0;
  uint8_t buttonCount = 0;
  uint8_t axisCount = 0;
};

struct GamepadInputEvent
{
  int32_t deviceId = 0;
  GamepadInputKind kind = GamepadInputKind::button;
  uint8_t index = 0;
  float value = 0;
};

struct FileDropEvent
{
  const char* filename = nullptr;
  const uint8_t* data = nullptr;
  size_t dataSize = 0;
  float x = 0, y = 0; // Drop location in window points.
};

// Text an input method is still composing, such as kana before conversion
// or an accent waiting for its letter.
struct TextComposition
{
  const char* utf8 = "";
  // The input method's own caret or selected clause within utf8, in bytes.
  uint32_t selectionStart = 0;
  uint32_t selectionLength = 0;
};

// Where typed text lands, in points from the window's top left.
struct TextInputRect
{
  float x = 0;
  float y = 0;
  float width = 0;
  float height = 0;
};

struct ResizeEvent
{
  uint32_t width = 0;
  uint32_t height = 0;
  float dpiScale = 1.0f;
};

enum class LifecycleEvent : uint8_t
{
  Suspend,
  Resume,
  DisplayModeChanged,
};

} // namespace evi
#endif
