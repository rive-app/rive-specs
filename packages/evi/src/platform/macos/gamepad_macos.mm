#include "gamepad_macos.h"

#include "evi/app.hpp"
#include "evi/event.hpp"

#import <GameController/GameController.h>

#include <array>
#include <utility>
#include <vector>

namespace evi
{
namespace
{
// Smallest change worth reporting. Keeps analog stick and trigger jitter from
// flooding the event stream every frame.
constexpr float kInputEpsilon = 0.005f;

struct DeviceState
{
  GCController* controller = nil; // not retained; GameController owns it
  int32_t deviceId = 0;
  std::array<float, kGamepadStandardButtonCount> buttons{};
  std::array<float, kGamepadStandardAxisCount> axes{};
};

std::vector<DeviceState> s_devices;
int32_t s_nextDeviceId = 1;
bool s_discoveryStarted = false;

float buttonValue(GCControllerButtonInput* button)
{
  return button != nil ? button.value : 0.f;
}

// GameController names these pads' face buttons by printed letter, so its
// buttonA is the right button rather than the bottom one.
bool hasNintendoFaceButtons(GCController* controller)
{
  NSString* category = controller.productCategory;
  return [category isEqualToString:@"Switch Pro Controller"] ||
         [category isEqualToString:@"Nintendo Switch Joy-Con (L/R)"];
}

// Reads a controller's extended gamepad into the W3C standard layout. The y
// axes are negated so down is positive, matching the W3C convention.
void readStandardLayout(
    GCExtendedGamepad* pad,
    std::array<float, kGamepadStandardButtonCount>& buttons,
    std::array<float, kGamepadStandardAxisCount>& axes)
{
  buttons[0] = buttonValue(pad.buttonA);
  buttons[1] = buttonValue(pad.buttonB);
  buttons[2] = buttonValue(pad.buttonX);
  buttons[3] = buttonValue(pad.buttonY);
  if (hasNintendoFaceButtons(pad.controller))
  {
    std::swap(buttons[0], buttons[1]);
    std::swap(buttons[2], buttons[3]);
  }
  buttons[4] = buttonValue(pad.leftShoulder);
  buttons[5] = buttonValue(pad.rightShoulder);
  buttons[6] = buttonValue(pad.leftTrigger);
  buttons[7] = buttonValue(pad.rightTrigger);
  buttons[8] = buttonValue(pad.buttonOptions);
  buttons[9] = buttonValue(pad.buttonMenu);
  buttons[10] = buttonValue(pad.leftThumbstickButton);
  buttons[11] = buttonValue(pad.rightThumbstickButton);
  buttons[12] = buttonValue(pad.dpad.up);
  buttons[13] = buttonValue(pad.dpad.down);
  buttons[14] = buttonValue(pad.dpad.left);
  buttons[15] = buttonValue(pad.dpad.right);
  buttons[16] = buttonValue(pad.buttonHome);

  axes[0] = pad.leftThumbstick.xAxis.value;
  axes[1] = -pad.leftThumbstick.yAxis.value;
  axes[2] = pad.rightThumbstick.xAxis.value;
  axes[3] = -pad.rightThumbstick.yAxis.value;
  axes[4] = buttonValue(pad.leftTrigger);
  axes[5] = buttonValue(pad.rightTrigger);
}

DeviceState* findDevice(GCController* controller)
{
  for (auto& device : s_devices)
  {
    if (device.controller == controller)
    {
      return &device;
    }
  }
  return nullptr;
}
} // namespace

void pollGamepads(App* app, Window* window)
{
  if (!s_discoveryStarted)
  {
    [GCController startWirelessControllerDiscoveryWithCompletionHandler:nil];
    s_discoveryStarted = true;
  }

  NSArray<GCController*>* current = [GCController controllers];

  // Disconnect devices no longer present.
  for (size_t i = 0; i < s_devices.size();)
  {
    if (![current containsObject:s_devices[i].controller])
    {
      app->onGamepadDisconnected(window, s_devices[i].deviceId);
      s_devices.erase(s_devices.begin() + i);
    }
    else
    {
      i++;
    }
  }

  for (GCController* controller in current)
  {
    GCExtendedGamepad* pad = controller.extendedGamepad;
    if (pad == nil)
    {
      continue; // only standard-layout controllers are supported
    }

    DeviceState* device = findDevice(controller);
    if (device == nullptr)
    {
      DeviceState fresh;
      fresh.controller = controller;
      fresh.deviceId = s_nextDeviceId++;
      s_devices.push_back(fresh);
      device = &s_devices.back();
      app->onGamepadConnected(
          window,
          GamepadInfo{
              fresh.deviceId,
              kGamepadStandardButtonCount,
              kGamepadStandardAxisCount});
    }

    std::array<float, kGamepadStandardButtonCount> buttons{};
    std::array<float, kGamepadStandardAxisCount> axes{};
    readStandardLayout(pad, buttons, axes);

    for (uint8_t i = 0; i < kGamepadStandardButtonCount; i++)
    {
      if (std::abs(buttons[i] - device->buttons[i]) > kInputEpsilon)
      {
        device->buttons[i] = buttons[i];
        app->onGamepadInput(
            window,
            GamepadInputEvent{
                device->deviceId, GamepadInputKind::button, i, buttons[i]});
      }
    }
    for (uint8_t i = 0; i < kGamepadStandardAxisCount; i++)
    {
      if (std::abs(axes[i] - device->axes[i]) > kInputEpsilon)
      {
        device->axes[i] = axes[i];
        app->onGamepadInput(
            window,
            GamepadInputEvent{
                device->deviceId, GamepadInputKind::axis, i, axes[i]});
      }
    }
  }
}
} // namespace evi
