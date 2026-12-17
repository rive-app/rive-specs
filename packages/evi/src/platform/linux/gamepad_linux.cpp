#if defined(EVI_PLATFORM_LINUX)

#include "gamepad_linux.h"

#include "evi/app.hpp"
#include "evi/event.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace evi
{
namespace
{
// Smallest change worth reporting. Keeps analog stick and trigger jitter from
// flooding the event stream every frame.
constexpr float kInputEpsilon = 0.005f;
// Hotplug is a directory listing, cheap enough to do this often.
constexpr double kRescanInterval = 1.0;
constexpr const char* kInputDir = "/dev/input";

constexpr size_t kBitsPerWord = 8 * sizeof(unsigned long);
constexpr size_t words(size_t bits) { return bits / kBitsPerWord + 1; }

struct AxisRange
{
  int32_t min = 0;
  int32_t max = 0;
  // The kernel's own deadzone around centre.
  int32_t flat = 0;
  bool present = false;
};

struct Device
{
  int fd = -1;
  std::string node;
  int32_t deviceId = 0;
  std::array<AxisRange, ABS_CNT> ranges{};
  std::array<int32_t, ABS_CNT> abs{};
  std::array<bool, KEY_CNT> keys{};
  std::array<float, kGamepadStandardButtonCount> buttons{};
  std::array<float, kGamepadStandardAxisCount> axes{};
  bool dirty = false;
};

std::vector<Device> s_devices;
// Nodes that opened fine and turned out not to be gamepads, so the scan
// stops reopening keyboards and mice.
std::set<std::string> s_ignored;
int32_t s_nextDeviceId = 1;
double s_lastScan = -1.0;

bool hasBit(const unsigned long* bits, unsigned bit)
{
  return (bits[bit / kBitsPerWord] & (1UL << (bit % kBitsPerWord))) != 0;
}

double now()
{
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

bool isOpen(const std::string& node)
{
  for (const Device& device : s_devices)
  {
    if (device.node == node)
    {
      return true;
    }
  }
  return false;
}

float normalizeStick(const AxisRange& range, int32_t value)
{
  if (!range.present || range.max <= range.min)
  {
    return 0.f;
  }
  float mid = (range.max + range.min) * 0.5f;
  float half = (range.max - range.min) * 0.5f;
  if (std::abs(value - mid) <= range.flat)
  {
    return 0.f;
  }
  return std::max(-1.f, std::min(1.f, (value - mid) / half));
}

float normalizeTrigger(const AxisRange& range, int32_t value)
{
  if (!range.present || range.max <= range.min)
  {
    return 0.f;
  }
  return std::max(
      0.f,
      std::min(1.f, (float)(value - range.min) / (range.max - range.min)));
}

// Drivers disagree on where the right stick and triggers live. xpad and the
// PlayStation driver use RX/RY and Z/RZ, generic HID pads Z/RZ and BRAKE/GAS.
void readStandardLayout(
    const Device& device,
    std::array<float, kGamepadStandardButtonCount>& buttons,
    std::array<float, kGamepadStandardAxisCount>& axes)
{
  const auto& ranges = device.ranges;
  auto key = [&](unsigned code) { return device.keys[code] ? 1.f : 0.f; };
  auto stick = [&](unsigned code) {
    return normalizeStick(ranges[code], device.abs[code]);
  };
  auto trigger = [&](unsigned code) {
    return normalizeTrigger(ranges[code], device.abs[code]);
  };

  bool stickOnRxRy = ranges[ABS_RX].present || ranges[ABS_RY].present;
  float leftTrigger = ranges[ABS_BRAKE].present ? trigger(ABS_BRAKE)
                      : ranges[ABS_Z].present && stickOnRxRy ? trigger(ABS_Z)
                                                             : key(BTN_TL2);
  float rightTrigger = ranges[ABS_GAS].present ? trigger(ABS_GAS)
                       : ranges[ABS_RZ].present && stickOnRxRy ? trigger(ABS_RZ)
                                                               : key(BTN_TR2);

  float up, down, left, right;
  if (ranges[ABS_HAT0X].present || ranges[ABS_HAT0Y].present)
  {
    up = device.abs[ABS_HAT0Y] < 0 ? 1.f : 0.f;
    down = device.abs[ABS_HAT0Y] > 0 ? 1.f : 0.f;
    left = device.abs[ABS_HAT0X] < 0 ? 1.f : 0.f;
    right = device.abs[ABS_HAT0X] > 0 ? 1.f : 0.f;
  }
  else
  {
    up = key(BTN_DPAD_UP);
    down = key(BTN_DPAD_DOWN);
    left = key(BTN_DPAD_LEFT);
    right = key(BTN_DPAD_RIGHT);
  }

  buttons[0] = key(BTN_SOUTH);
  buttons[1] = key(BTN_EAST);
  buttons[2] = key(BTN_WEST);
  buttons[3] = key(BTN_NORTH);
  buttons[4] = key(BTN_TL);
  buttons[5] = key(BTN_TR);
  buttons[6] = leftTrigger;
  buttons[7] = rightTrigger;
  buttons[8] = key(BTN_SELECT);
  buttons[9] = key(BTN_START);
  buttons[10] = key(BTN_THUMBL);
  buttons[11] = key(BTN_THUMBR);
  buttons[12] = up;
  buttons[13] = down;
  buttons[14] = left;
  buttons[15] = right;
  buttons[16] = key(BTN_MODE);

  axes[0] = stick(ABS_X);
  axes[1] = stick(ABS_Y);
  axes[2] = stickOnRxRy ? stick(ABS_RX) : stick(ABS_Z);
  axes[3] = stickOnRxRy ? stick(ABS_RY) : stick(ABS_RZ);
  axes[4] = leftTrigger;
  axes[5] = rightTrigger;
}

// A node that will not open is left for the next scan since udev grants the
// user access a moment after it appears.
bool openDevice(const std::string& node, Device& device)
{
  std::string path = std::string(kInputDir) + "/" + node;
  int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0)
  {
    return false;
  }
  unsigned long eventBits[words(EV_CNT)] = {};
  unsigned long keyBits[words(KEY_CNT)] = {};
  unsigned long absBits[words(ABS_CNT)] = {};
  bool gamepad = ioctl(fd, EVIOCGBIT(0, sizeof(eventBits)), eventBits) >= 0 &&
                 hasBit(eventBits, EV_KEY) && hasBit(eventBits, EV_ABS) &&
                 ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits) >= 0 &&
                 hasBit(keyBits, BTN_GAMEPAD) &&
                 ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) >= 0;
  if (!gamepad)
  {
    close(fd);
    s_ignored.insert(node);
    return false;
  }

  device.fd = fd;
  device.node = node;
  for (unsigned code = 0; code < ABS_CNT; code++)
  {
    if (!hasBit(absBits, code))
    {
      continue;
    }
    input_absinfo info = {};
    if (ioctl(fd, EVIOCGABS(code), &info) < 0)
    {
      continue;
    }
    device.ranges[code] = {info.minimum, info.maximum, info.flat, true};
    device.abs[code] = info.value;
  }
  unsigned long pressed[words(KEY_CNT)] = {};
  if (ioctl(fd, EVIOCGKEY(sizeof(pressed)), pressed) >= 0)
  {
    for (unsigned code = 0; code < KEY_CNT; code++)
    {
      device.keys[code] = hasBit(pressed, code);
    }
  }
  return true;
}

void scan(App* app, Window* window)
{
  DIR* dir = opendir(kInputDir);
  if (dir == nullptr)
  {
    return;
  }
  std::set<std::string> present;
  while (dirent* entry = readdir(dir))
  {
    std::string node = entry->d_name;
    if (node.rfind("event", 0) != 0)
    {
      continue;
    }
    present.insert(node);
    if (isOpen(node) || s_ignored.count(node) != 0)
    {
      continue;
    }
    Device device;
    if (!openDevice(node, device))
    {
      continue;
    }
    device.deviceId = s_nextDeviceId++;
    // Controls already held at discovery report on the first poll.
    device.dirty = true;
    s_devices.push_back(std::move(device));
    app->onGamepadConnected(
        window,
        GamepadInfo{
            s_devices.back().deviceId,
            kGamepadStandardButtonCount,
            kGamepadStandardAxisCount});
  }
  closedir(dir);
  // A node number gets reused after an unplug, so forget verdicts on
  // nodes that are gone.
  for (auto it = s_ignored.begin(); it != s_ignored.end();)
  {
    it = present.count(*it) == 0 ? s_ignored.erase(it) : std::next(it);
  }
}

void apply(Device& device, const input_event& event)
{
  switch (event.type)
  {
    case EV_KEY:
      if (event.code < KEY_CNT)
      {
        device.keys[event.code] = event.value != 0;
      }
      break;
    case EV_ABS:
      if (event.code < ABS_CNT)
      {
        device.abs[event.code] = event.value;
      }
      break;
    case EV_SYN:
      if (event.code == SYN_REPORT)
      {
        device.dirty = true;
      }
      break;
    default:
      break;
  }
}

void emitChanges(App* app, Window* window, Device& device)
{
  std::array<float, kGamepadStandardButtonCount> buttons{};
  std::array<float, kGamepadStandardAxisCount> axes{};
  readStandardLayout(device, buttons, axes);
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
} // namespace

void pollGamepads(App* app, Window* window)
{
  double time = now();
  if (s_lastScan < 0 || time - s_lastScan >= kRescanInterval)
  {
    s_lastScan = time;
    scan(app, window);
  }

  for (size_t i = 0; i < s_devices.size();)
  {
    Device& device = s_devices[i];
    bool lost = false;
    input_event events[32];
    for (;;)
    {
      ssize_t bytes = read(device.fd, events, sizeof(events));
      if (bytes < 0)
      {
        if (errno == EINTR)
          continue;
        // Anything but a dry queue means the device went away.
        lost = errno != EAGAIN;
        break;
      }
      if (bytes == 0)
      {
        break;
      }
      for (size_t k = 0; k < bytes / sizeof(input_event); k++)
      {
        apply(device, events[k]);
      }
    }
    if (lost)
    {
      int32_t deviceId = device.deviceId;
      close(device.fd);
      s_devices.erase(s_devices.begin() + i);
      app->onGamepadDisconnected(window, deviceId);
      continue;
    }
    if (device.dirty)
    {
      device.dirty = false;
      emitChanges(app, window, device);
    }
    i++;
  }
}
} // namespace evi

#endif
