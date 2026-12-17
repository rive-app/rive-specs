#ifndef _EVI_MACOS_KEYS_HPP_
#define _EVI_MACOS_KEYS_HPP_

#include "evi/event.hpp"
#include "../held_keys.hpp"

#include <cstdint>

namespace evi
{

// NSEvent modifierFlags bits, spelled out so this builds without AppKit;
// main_macos.mm checks them against the SDK. The shared flags stay set while
// either side is held, so the device-dependent bits (IOLLEvent.h) are what
// tell a left release from a right press.
namespace mac_flags
{
constexpr uint64_t CapsLock = 1 << 16;
constexpr uint64_t Shift = 1 << 17;
constexpr uint64_t Control = 1 << 18;
constexpr uint64_t Option = 1 << 19;
constexpr uint64_t Command = 1 << 20;
constexpr uint64_t LeftControl = 0x1;
constexpr uint64_t LeftShift = 0x2;
constexpr uint64_t RightShift = 0x4;
constexpr uint64_t LeftCommand = 0x8;
constexpr uint64_t RightCommand = 0x10;
constexpr uint64_t LeftOption = 0x20;
constexpr uint64_t RightOption = 0x40;
constexpr uint64_t RightControl = 0x2000;
} // namespace mac_flags

// A modifier key, which never reaches keyDown:/keyUp:; each press and
// release arrives as a flagsChanged: carrying the flags after the change.
struct MacModifierKey
{
  uint16_t keyCode;
  KeyCode key;
  uint64_t flag;
  uint64_t side;
  uint64_t sides;
};

inline const MacModifierKey (&macModifierKeys())[8]
{
  using namespace mac_flags;
  static constexpr uint64_t kShiftSides = LeftShift | RightShift;
  static constexpr uint64_t kControlSides = LeftControl | RightControl;
  static constexpr uint64_t kOptionSides = LeftOption | RightOption;
  static constexpr uint64_t kCommandSides = LeftCommand | RightCommand;
  static constexpr MacModifierKey kKeys[] = {
      {0x38, KeyCode::LeftShift, Shift, LeftShift, kShiftSides},
      {0x3C, KeyCode::RightShift, Shift, RightShift, kShiftSides},
      {0x3B, KeyCode::LeftControl, Control, LeftControl, kControlSides},
      {0x3E, KeyCode::RightControl, Control, RightControl, kControlSides},
      {0x3A, KeyCode::LeftAlt, Option, LeftOption, kOptionSides},
      {0x3D, KeyCode::RightAlt, Option, RightOption, kOptionSides},
      {0x37, KeyCode::LeftSuper, Command, LeftCommand, kCommandSides},
      {0x36, KeyCode::RightSuper, Command, RightCommand, kCommandSides},
  };
  return kKeys;
}

inline const MacModifierKey* macModifierKey(uint16_t keyCode)
{
  for (const MacModifierKey& modifier : macModifierKeys())
  {
    if (modifier.keyCode == keyCode)
    {
      return &modifier;
    }
  }
  return nullptr;
}

// Whether the modifier is down after a flagsChanged: carrying these flags.
// Without device-dependent bits (a synthesized event) a set flag cannot say
// which key moved, so, as GLFW reads it, the key toggles.
inline bool macModifierIsDown(
    const MacModifierKey& modifier,
    uint64_t flags,
    bool wasDown)
{
  if ((flags & modifier.flag) == 0)
  {
    return false;
  }
  if ((flags & modifier.sides) != 0)
  {
    return (flags & modifier.side) != 0;
  }
  return !wasDown;
}

// Forgets the stale modifiers whose flag is clear: nothing of theirs is down.
inline void macModifiersClear(uint64_t flags, HeldKeys& stale)
{
  for (const MacModifierKey& modifier : macModifierKeys())
  {
    if ((flags & modifier.flag) == 0)
    {
      stale.release(modifier.keyCode);
    }
  }
}

// Marks the held modifiers stale, before focus loss releases them.
inline void macModifiersFocusLost(const HeldKeys& held, HeldKeys& stale)
{
  for (const MacModifierKey& modifier : macModifierKeys())
  {
    if (held.isHeld(modifier.keyCode))
    {
      stale.press(modifier.keyCode, modifier.key);
    }
  }
}

// What one flagsChanged: tells the app: a down, an up, or, for Caps Lock,
// which reports only its lock toggling and never the key's release, both.
struct MacKeyChange
{
  KeyCode key = KeyCode::Unknown;
  bool down = false;
  bool up = false;
};

// Only changes against what the app holds are reported, so a key's downs and
// ups alternate however the flags read. `stale` holds the modifiers released
// on focus loss whose real release has not arrived: without device bits a
// set flag cannot tell that release from a press, so it reads as the release
// until the flag clears.
inline MacKeyChange macFlagsChanged(
    uint16_t keyCode,
    uint64_t flags,
    HeldKeys& held,
    HeldKeys& stale)
{
  if (keyCode == 0x39) // kVK_CapsLock
  {
    return {KeyCode::CapsLock, true, true};
  }
  const MacModifierKey* modifier = macModifierKey(keyCode);
  if (modifier == nullptr)
  {
    return {};
  }
  macModifiersClear(flags, stale);
  if (stale.release(keyCode) && (flags & modifier->sides) == 0)
  {
    return {};
  }
  bool wasDown = held.isHeld(keyCode);
  bool down = macModifierIsDown(*modifier, flags, wasDown);
  if (down == wasDown)
  {
    return {};
  }
  if (down)
  {
    held.press(keyCode, modifier->key);
  }
  else
  {
    held.release(keyCode);
  }
  return {modifier->key, down, !down};
}

} // namespace evi

#endif
