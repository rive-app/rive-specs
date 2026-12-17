#ifndef _EVI_INPUT_ANDROID_H_
#define _EVI_INPUT_ANDROID_H_

#include <android/input.h>
#include <android/native_activity.h>
#include <string>
#include <vector>
#include "evi/app.hpp"
#include "evi/event.hpp"

namespace evi::android
{

// One translated input, queued on the activity thread and delivered on the
// render thread, which owns the app.
struct InputRecord
{
  enum class Kind : uint8_t
  {
    pointerDown,
    pointerUp,
    pointerMove,
    gamepadConnected,
    gamepadDisconnected,
    gamepadInput,
    back,
    keyDown,
    keyUp,
    textInput,
    link,
  };
  Kind kind;
  PointerEvent pointer;
  GamepadInfo info;
  GamepadInputEvent gamepad;
  KeyboardEvent keyboard;
  // textInput's characters, or link's URL.
  std::string text;
};

// Translates one input queue event into records. Touches become pointer
// events; gamepad keys and joystick motion become standard layout inputs,
// connecting a device on its first event; back becomes a back record;
// keyboard keys become key records, plus a text record for the character a
// key types.
// Returns whether the event was consumed, so the system keeps other keys.
bool translateInputEvent(
    ANativeActivity* activity,
    const AInputEvent* event,
    std::vector<InputRecord>& out);

// Input events never report an unplug, so the render thread asks the system
// which devices remain about once a second.
void pollGamepadRemovals(
    ANativeActivity* activity,
    std::vector<InputRecord>& out);

void dispatchInput(
    ANativeActivity* activity,
    App* app,
    Window* window,
    const std::vector<InputRecord>& records);

// What the app last passed to evi::android::setHandlesBack.
bool appHandlesBack();

// Whether Android sends back to BackCallback. It then handles a back key
// itself, even while no callback is registered, so the key is not a back.
bool backArrivesByCallback();

// Drops gamepad connection state so a fresh app hears each pad connect again.
void forgetGamepads();

} // namespace evi::android

#endif
