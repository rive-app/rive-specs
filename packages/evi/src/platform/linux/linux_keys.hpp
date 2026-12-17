#ifndef _EVI_LINUX_KEYS_HPP_
#define _EVI_LINUX_KEYS_HPP_

#include "evi/event.hpp"

#include <xkbcommon/xkbcommon-keysyms.h>

namespace evi
{
// X11 and xkbcommon share keysym values, so one table serves both.
inline KeyCode translateKeysym(uint32_t ks)
{
  if (ks >= 'a' && ks <= 'z')
    return static_cast<KeyCode>(static_cast<uint32_t>(KeyCode::A) + (ks - 'a'));
  if (ks >= 'A' && ks <= 'Z')
    return static_cast<KeyCode>(static_cast<uint32_t>(KeyCode::A) + (ks - 'A'));
  if (ks >= '0' && ks <= '9')
    return static_cast<KeyCode>(
        static_cast<uint32_t>(KeyCode::Num0) + (ks - '0'));
  if (ks >= XKB_KEY_F1 && ks <= XKB_KEY_F12)
    return static_cast<KeyCode>(
        static_cast<uint32_t>(KeyCode::F1) + (ks - XKB_KEY_F1));
  // The keypad digits carry no separate evi code, so they read as the
  // number row.
  if (ks >= XKB_KEY_KP_0 && ks <= XKB_KEY_KP_9)
    return static_cast<KeyCode>(
        static_cast<uint32_t>(KeyCode::Num0) + (ks - XKB_KEY_KP_0));
  switch (ks)
  {
    case XKB_KEY_space:
      return KeyCode::Space;
    case XKB_KEY_apostrophe:
      return KeyCode::Apostrophe;
    case XKB_KEY_comma:
      return KeyCode::Comma;
    case XKB_KEY_minus:
      return KeyCode::Minus;
    case XKB_KEY_period:
      return KeyCode::Period;
    case XKB_KEY_slash:
      return KeyCode::Slash;
    case XKB_KEY_semicolon:
      return KeyCode::Semicolon;
    case XKB_KEY_equal:
      return KeyCode::Equal;
    case XKB_KEY_bracketleft:
      return KeyCode::LeftBracket;
    case XKB_KEY_backslash:
      return KeyCode::Backslash;
    case XKB_KEY_bracketright:
      return KeyCode::RightBracket;
    case XKB_KEY_grave:
      return KeyCode::GraveAccent;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
      return KeyCode::Enter;
    case XKB_KEY_Tab:
      return KeyCode::Tab;
    case XKB_KEY_BackSpace:
      return KeyCode::Backspace;
    case XKB_KEY_Escape:
      return KeyCode::Escape;
    case XKB_KEY_Insert:
      return KeyCode::Insert;
    case XKB_KEY_Left:
      return KeyCode::Left;
    case XKB_KEY_Right:
      return KeyCode::Right;
    case XKB_KEY_Up:
      return KeyCode::Up;
    case XKB_KEY_Down:
      return KeyCode::Down;
    case XKB_KEY_Page_Up:
      return KeyCode::PageUp;
    case XKB_KEY_Page_Down:
      return KeyCode::PageDown;
    case XKB_KEY_Delete:
      return KeyCode::Delete;
    case XKB_KEY_Home:
      return KeyCode::Home;
    case XKB_KEY_End:
      return KeyCode::End;
    case XKB_KEY_Caps_Lock:
      return KeyCode::CapsLock;
    case XKB_KEY_Scroll_Lock:
      return KeyCode::ScrollLock;
    case XKB_KEY_Num_Lock:
      return KeyCode::NumLock;
    case XKB_KEY_Print:
      return KeyCode::PrintScreen;
    case XKB_KEY_Shift_L:
      return KeyCode::LeftShift;
    case XKB_KEY_Shift_R:
      return KeyCode::RightShift;
    case XKB_KEY_Control_L:
      return KeyCode::LeftControl;
    case XKB_KEY_Control_R:
      return KeyCode::RightControl;
    case XKB_KEY_Alt_L:
    case XKB_KEY_Meta_L:
      return KeyCode::LeftAlt;
    case XKB_KEY_Alt_R:
    case XKB_KEY_Meta_R:
    case XKB_KEY_ISO_Level3_Shift:
      return KeyCode::RightAlt;
    case XKB_KEY_Super_L:
      return KeyCode::LeftSuper;
    case XKB_KEY_Super_R:
      return KeyCode::RightSuper;
    default:
      return KeyCode::Unknown;
  }
}
} // namespace evi

#endif
