#ifndef _EVI_GAMEPAD_WINDOWS_H_
#define _EVI_GAMEPAD_WINDOWS_H_

namespace evi
{
class App;
class Window;

// Polls the four XInput slots and emits connect, disconnect and input
// callbacks on the app in the W3C standard layout. Call once per frame.
void pollGamepads(App* app, Window* window);
} // namespace evi

#endif
