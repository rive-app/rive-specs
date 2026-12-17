#ifndef _EVI_GAMEPAD_LINUX_H_
#define _EVI_GAMEPAD_LINUX_H_

namespace evi
{
class App;
class Window;

// Polls the evdev gamepads under /dev/input and emits connect, disconnect
// and input callbacks on the app in the W3C standard layout. Call once per
// frame.
void pollGamepads(App* app, Window* window);
} // namespace evi

#endif
