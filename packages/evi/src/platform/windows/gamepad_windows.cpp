#if defined(EVI_PLATFORM_WINDOWS) && !defined(TESTING)

#include "gamepad_windows.h"

#include "evi/app.hpp"
#include "evi/event.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace evi
{
namespace
{
// Smallest change worth reporting. Keeps analog stick and trigger jitter from
// flooding the event stream every frame. Same value as the other backends.
constexpr float kInputEpsilon = 0.005f;

// XInput exposes exactly four slots.
constexpr DWORD kMaxUsers = 4;

// An empty slot costs far more to query than a live one, so slots that came
// back disconnected are only retried every so many polls rather than every
// frame. A controller plugged in mid-session appears within a second.
constexpr uint32_t kEmptySlotRetryPolls = 60;

struct DeviceState
{
  bool connected = false;
  int32_t deviceId = 0;
  std::array<float, kGamepadStandardButtonCount> buttons{};
  std::array<float, kGamepadStandardAxisCount> axes{};
};

std::array<DeviceState, kMaxUsers> s_devices;
int32_t s_nextDeviceId = 1;
uint32_t s_pollCount = 0;

// Sticks rest a little off centre, so anything inside the deadzone reads as
// zero -- the same snap the Linux backend takes from the kernel's `flat`.
float normalizeStick(SHORT value, SHORT deadzone)
{
  if (std::abs((int)value) <= (int)deadzone)
  {
    return 0.f;
  }
  // 32767 rather than 32768: the negative extreme clamps rather than
  // reporting past -1.
  return std::max(-1.f, std::min(1.f, (float)value / 32767.f));
}

float normalizeTrigger(BYTE value)
{
  if (value <= XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
  {
    return 0.f;
  }
  return std::max(0.f, std::min(1.f, (float)value / 255.f));
}

float buttonValue(WORD buttons, WORD mask)
{
  return (buttons & mask) != 0 ? 1.f : 0.f;
}

// Reads an XInput pad into the W3C standard layout. The y axes are negated so
// down is positive: XInput reports up as positive, W3C wants the opposite.
void readStandardLayout(
    const XINPUT_GAMEPAD& pad,
    std::array<float, kGamepadStandardButtonCount>& buttons,
    std::array<float, kGamepadStandardAxisCount>& axes)
{
  const WORD b = pad.wButtons;
  buttons[0] = buttonValue(b, XINPUT_GAMEPAD_A);
  buttons[1] = buttonValue(b, XINPUT_GAMEPAD_B);
  buttons[2] = buttonValue(b, XINPUT_GAMEPAD_X);
  buttons[3] = buttonValue(b, XINPUT_GAMEPAD_Y);
  buttons[4] = buttonValue(b, XINPUT_GAMEPAD_LEFT_SHOULDER);
  buttons[5] = buttonValue(b, XINPUT_GAMEPAD_RIGHT_SHOULDER);
  // Triggers are analog here and duplicated as axes 4 and 5, matching the
  // macOS backend.
  buttons[6] = normalizeTrigger(pad.bLeftTrigger);
  buttons[7] = normalizeTrigger(pad.bRightTrigger);
  buttons[8] = buttonValue(b, XINPUT_GAMEPAD_BACK);
  buttons[9] = buttonValue(b, XINPUT_GAMEPAD_START);
  buttons[10] = buttonValue(b, XINPUT_GAMEPAD_LEFT_THUMB);
  buttons[11] = buttonValue(b, XINPUT_GAMEPAD_RIGHT_THUMB);
  buttons[12] = buttonValue(b, XINPUT_GAMEPAD_DPAD_UP);
  buttons[13] = buttonValue(b, XINPUT_GAMEPAD_DPAD_DOWN);
  buttons[14] = buttonValue(b, XINPUT_GAMEPAD_DPAD_LEFT);
  buttons[15] = buttonValue(b, XINPUT_GAMEPAD_DPAD_RIGHT);
  // The guide button is not reported by the public XInput API; only the
  // undocumented XInputGetStateEx ordinal carries it. Always zero.
  buttons[16] = 0.f;

  axes[0] = normalizeStick(pad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
  axes[1] = -normalizeStick(pad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
  axes[2] = normalizeStick(pad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
  axes[3] = -normalizeStick(pad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
  axes[4] = normalizeTrigger(pad.bLeftTrigger);
  axes[5] = normalizeTrigger(pad.bRightTrigger);
}
} // namespace

void pollGamepads(App* app, Window* window)
{
  const bool retryEmpty = (s_pollCount++ % kEmptySlotRetryPolls) == 0;

  for (DWORD user = 0; user < kMaxUsers; user++)
  {
    DeviceState& device = s_devices[user];
    if (!device.connected && !retryEmpty)
    {
      continue;
    }

    XINPUT_STATE state{};
    if (XInputGetState(user, &state) != ERROR_SUCCESS)
    {
      if (device.connected)
      {
        app->onGamepadDisconnected(window, device.deviceId);
        device = DeviceState{};
      }
      continue;
    }

    if (!device.connected)
    {
      device = DeviceState{};
      device.connected = true;
      device.deviceId = s_nextDeviceId++;
      app->onGamepadConnected(
          window,
          GamepadInfo{
              device.deviceId,
              kGamepadStandardButtonCount,
              kGamepadStandardAxisCount});
    }

    std::array<float, kGamepadStandardButtonCount> buttons{};
    std::array<float, kGamepadStandardAxisCount> axes{};
    readStandardLayout(state.Gamepad, buttons, axes);

    for (uint8_t i = 0; i < kGamepadStandardButtonCount; i++)
    {
      if (std::abs(buttons[i] - device.buttons[i]) > kInputEpsilon)
      {
        device.buttons[i] = buttons[i];
        app->onGamepadInput(
            window,
            GamepadInputEvent{
                device.deviceId,
                GamepadInputKind::button,
                i,
                buttons[i]});
      }
    }
    for (uint8_t i = 0; i < kGamepadStandardAxisCount; i++)
    {
      if (std::abs(axes[i] - device.axes[i]) > kInputEpsilon)
      {
        device.axes[i] = axes[i];
        app->onGamepadInput(
            window,
            GamepadInputEvent{
                device.deviceId,
                GamepadInputKind::axis,
                i,
                axes[i]});
      }
    }
  }
}
} // namespace evi

#endif
