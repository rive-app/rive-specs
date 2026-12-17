#ifndef _EVI_GAMEPAD_MACOS_H_
#define _EVI_GAMEPAD_MACOS_H_

namespace evi
{
class App;
class Window;

// Polls connected game controllers via the GameController framework and emits
// connect/disconnect/input callbacks on the app. Call once per frame.
void pollGamepads(App* app, Window* window);
} // namespace evi

#endif
