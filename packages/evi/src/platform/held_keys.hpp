#ifndef _EVI_HELD_KEYS_HPP_
#define _EVI_HELD_KEYS_HPP_

#include "evi/app.hpp"
#include "evi/event.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace evi
{

// Keys a window has delivered a down for and no up yet, by the platform's
// physical key, since several (both Shifts, keypad and number row digits) can
// share a KeyCode. Each keeps the KeyCode its down reported, so its up
// reports the same one however the key translates by then. Releases of keys
// still held when the window loses focus go to whatever gains it, so the
// window releases them itself and drops the late ups.
class HeldKeys
{
public:
  bool isHeld(uint32_t physical) const
  {
    return find(physical) != m_keys.end();
  }

  // False when the key is already down: an autorepeat.
  bool press(uint32_t physical, KeyCode key)
  {
    if (isHeld(physical))
    {
      return false;
    }
    m_keys.push_back({physical, key});
    return true;
  }

  // The KeyCode the key's down reported, or nothing when this window never
  // delivered one.
  std::optional<KeyCode> release(uint32_t physical)
  {
    auto held = find(physical);
    if (held == m_keys.end())
    {
      return std::nullopt;
    }
    KeyCode key = held->key;
    m_keys.erase(held);
    return key;
  }

  // Sends an up, with no modifiers, for every held key.
  void releaseAll(App* app, Window* window)
  {
    std::vector<Held> keys;
    keys.swap(m_keys);
    for (const Held& held : keys)
    {
      app->onKeyUp(window, KeyboardEvent{.key = held.key});
    }
  }

private:
  struct Held
  {
    uint32_t physical;
    KeyCode key;
  };

  std::vector<Held>::const_iterator find(uint32_t physical) const
  {
    return std::find_if(
        m_keys.begin(),
        m_keys.end(),
        [physical](const Held& held) { return held.physical == physical; });
  }

  std::vector<Held> m_keys;
};

} // namespace evi

#endif
