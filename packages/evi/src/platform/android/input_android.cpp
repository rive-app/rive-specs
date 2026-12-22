#include "input_android.h"

#include "rive/text/utf.hpp"

#include <android/keycodes.h>
#include <jni.h>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace evi::android
{
namespace
{

constexpr float kInputEpsilon = 1e-3f;

struct Gamepad
{
  int32_t deviceId = 0;
  std::array<float, kGamepadStandardButtonCount> buttons{};
  std::array<float, kGamepadStandardAxisCount> axes{};
  // Axis code to the device's flat zone, filled on first use.
  std::unordered_map<int32_t, float> flats;
};

// Touched by the activity thread (events) and the render thread (unplug poll).
std::mutex s_mutex;
std::vector<Gamepad> s_gamepads;

// android.view.InputDevice through JNI; the NDK exposes no motion ranges or
// device list.
struct InputDeviceJni
{
  JNIEnv* env = nullptr;
  jclass cls = nullptr;

  explicit InputDeviceJni(ANativeActivity* activity)
  {
    if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
    {
      env = nullptr;
      return;
    }
    cls = env->FindClass("android/view/InputDevice");
  }

  ~InputDeviceJni()
  {
    if (cls != nullptr)
    {
      env->DeleteLocalRef(cls);
    }
  }

  bool ok() const { return env != nullptr && cls != nullptr; }

  float flat(int32_t deviceId, int32_t axis, int32_t source) const
  {
    jmethodID getDevice = env->GetStaticMethodID(
        cls,
        "getDevice",
        "(I)Landroid/view/InputDevice;");
    jobject device = env->CallStaticObjectMethod(cls, getDevice, deviceId);
    if (device == nullptr)
    {
      return 0.f;
    }
    jmethodID getRange = env->GetMethodID(
        cls,
        "getMotionRange",
        "(II)Landroid/view/InputDevice$MotionRange;");
    jobject range = env->CallObjectMethod(device, getRange, axis, source);
    float flat = 0.f;
    if (range != nullptr)
    {
      jclass rangeClass = env->GetObjectClass(range);
      jmethodID getFlat = env->GetMethodID(rangeClass, "getFlat", "()F");
      flat = env->CallFloatMethod(range, getFlat);
      env->DeleteLocalRef(rangeClass);
      env->DeleteLocalRef(range);
    }
    env->DeleteLocalRef(device);
    return flat;
  }

  std::unordered_set<int32_t> deviceIds() const
  {
    std::unordered_set<int32_t> ids;
    jmethodID getIds = env->GetStaticMethodID(cls, "getDeviceIds", "()[I");
    auto array = (jintArray)env->CallStaticObjectMethod(cls, getIds);
    if (array == nullptr)
    {
      return ids;
    }
    jsize count = env->GetArrayLength(array);
    std::vector<jint> values((size_t)count);
    env->GetIntArrayRegion(array, 0, count, values.data());
    env->DeleteLocalRef(array);
    ids.insert(values.begin(), values.end());
    return ids;
  }
};

Gamepad& gamepadFor(int32_t deviceId, std::vector<InputRecord>& out)
{
  for (Gamepad& pad : s_gamepads)
  {
    if (pad.deviceId == deviceId)
    {
      return pad;
    }
  }
  s_gamepads.push_back(Gamepad{deviceId});
  InputRecord record{InputRecord::Kind::gamepadConnected};
  record.info = GamepadInfo{
      deviceId,
      kGamepadStandardButtonCount,
      kGamepadStandardAxisCount};
  out.push_back(record);
  return s_gamepads.back();
}

void setButton(
    Gamepad& pad,
    uint8_t index,
    float value,
    std::vector<InputRecord>& out)
{
  if (std::abs(pad.buttons[index] - value) <= kInputEpsilon)
  {
    return;
  }
  pad.buttons[index] = value;
  InputRecord record{InputRecord::Kind::gamepadInput};
  record.gamepad = GamepadInputEvent{
      pad.deviceId,
      GamepadInputKind::button,
      index,
      value};
  out.push_back(record);
}

void setAxis(
    Gamepad& pad,
    uint8_t index,
    float value,
    std::vector<InputRecord>& out)
{
  if (std::abs(pad.axes[index] - value) <= kInputEpsilon)
  {
    return;
  }
  pad.axes[index] = value;
  InputRecord record{InputRecord::Kind::gamepadInput};
  record.gamepad = GamepadInputEvent{
      pad.deviceId,
      GamepadInputKind::axis,
      index,
      value};
  out.push_back(record);
}

// Standard layout index for a gamepad key, or -1 for keys the system keeps.
int gamepadButtonIndex(int32_t keyCode)
{
  switch (keyCode)
  {
    case AKEYCODE_BUTTON_A:
      return 0;
    case AKEYCODE_BUTTON_B:
      return 1;
    case AKEYCODE_BUTTON_X:
      return 2;
    case AKEYCODE_BUTTON_Y:
      return 3;
    case AKEYCODE_BUTTON_L1:
      return 4;
    case AKEYCODE_BUTTON_R1:
      return 5;
    case AKEYCODE_BUTTON_L2:
      return 6;
    case AKEYCODE_BUTTON_R2:
      return 7;
    case AKEYCODE_BUTTON_SELECT:
      return 8;
    case AKEYCODE_BUTTON_START:
      return 9;
    case AKEYCODE_BUTTON_THUMBL:
      return 10;
    case AKEYCODE_BUTTON_THUMBR:
      return 11;
    case AKEYCODE_DPAD_UP:
      return 12;
    case AKEYCODE_DPAD_DOWN:
      return 13;
    case AKEYCODE_DPAD_LEFT:
      return 14;
    case AKEYCODE_DPAD_RIGHT:
      return 15;
    case AKEYCODE_BUTTON_MODE:
      return 16;
    default:
      return -1;
  }
}

KeyCode keyCodeFromAndroidKeyCode(int32_t androidKeyCode)
{
  auto offsetFrom = [](KeyCode first, int32_t offset) {
    return static_cast<KeyCode>(static_cast<uint32_t>(first) + offset);
  };
  if (androidKeyCode >= AKEYCODE_A && androidKeyCode <= AKEYCODE_Z)
    return offsetFrom(KeyCode::A, androidKeyCode - AKEYCODE_A);
  if (androidKeyCode >= AKEYCODE_0 && androidKeyCode <= AKEYCODE_9)
    return offsetFrom(KeyCode::Num0, androidKeyCode - AKEYCODE_0);
  // evi has no keypad digits, so they read as the number row.
  if (androidKeyCode >= AKEYCODE_NUMPAD_0 &&
      androidKeyCode <= AKEYCODE_NUMPAD_9)
    return offsetFrom(KeyCode::Num0, androidKeyCode - AKEYCODE_NUMPAD_0);
  if (androidKeyCode >= AKEYCODE_F1 && androidKeyCode <= AKEYCODE_F12)
    return offsetFrom(KeyCode::F1, androidKeyCode - AKEYCODE_F1);
  switch (androidKeyCode)
  {
    case AKEYCODE_SPACE:
      return KeyCode::Space;
    case AKEYCODE_APOSTROPHE:
      return KeyCode::Apostrophe;
    case AKEYCODE_COMMA:
      return KeyCode::Comma;
    case AKEYCODE_MINUS:
      return KeyCode::Minus;
    case AKEYCODE_PERIOD:
      return KeyCode::Period;
    case AKEYCODE_SLASH:
      return KeyCode::Slash;
    case AKEYCODE_SEMICOLON:
      return KeyCode::Semicolon;
    case AKEYCODE_EQUALS:
      return KeyCode::Equal;
    case AKEYCODE_LEFT_BRACKET:
      return KeyCode::LeftBracket;
    case AKEYCODE_BACKSLASH:
      return KeyCode::Backslash;
    case AKEYCODE_RIGHT_BRACKET:
      return KeyCode::RightBracket;
    case AKEYCODE_GRAVE:
      return KeyCode::GraveAccent;
    case AKEYCODE_ESCAPE:
      return KeyCode::Escape;
    case AKEYCODE_ENTER:
    case AKEYCODE_NUMPAD_ENTER:
    // A remote's select, which Android also treats as a confirm key.
    case AKEYCODE_DPAD_CENTER:
      return KeyCode::Enter;
    case AKEYCODE_TAB:
      return KeyCode::Tab;
    case AKEYCODE_DEL:
      return KeyCode::Backspace;
    case AKEYCODE_FORWARD_DEL:
      return KeyCode::Delete;
    case AKEYCODE_INSERT:
      return KeyCode::Insert;
    case AKEYCODE_DPAD_RIGHT:
      return KeyCode::Right;
    case AKEYCODE_DPAD_LEFT:
      return KeyCode::Left;
    case AKEYCODE_DPAD_DOWN:
      return KeyCode::Down;
    case AKEYCODE_DPAD_UP:
      return KeyCode::Up;
    case AKEYCODE_PAGE_UP:
      return KeyCode::PageUp;
    case AKEYCODE_PAGE_DOWN:
      return KeyCode::PageDown;
    case AKEYCODE_MOVE_HOME:
      return KeyCode::Home;
    case AKEYCODE_MOVE_END:
      return KeyCode::End;
    case AKEYCODE_CAPS_LOCK:
      return KeyCode::CapsLock;
    case AKEYCODE_SCROLL_LOCK:
      return KeyCode::ScrollLock;
    case AKEYCODE_NUM_LOCK:
      return KeyCode::NumLock;
    case AKEYCODE_SYSRQ:
      return KeyCode::PrintScreen;
    case AKEYCODE_SHIFT_LEFT:
      return KeyCode::LeftShift;
    case AKEYCODE_SHIFT_RIGHT:
      return KeyCode::RightShift;
    case AKEYCODE_CTRL_LEFT:
      return KeyCode::LeftControl;
    case AKEYCODE_CTRL_RIGHT:
      return KeyCode::RightControl;
    case AKEYCODE_ALT_LEFT:
      return KeyCode::LeftAlt;
    case AKEYCODE_ALT_RIGHT:
      return KeyCode::RightAlt;
    case AKEYCODE_META_LEFT:
      return KeyCode::LeftSuper;
    case AKEYCODE_META_RIGHT:
      return KeyCode::RightSuper;
    default:
      return KeyCode::Unknown;
  }
}

ModifierKeys modifiersFromMetaState(int32_t metaState)
{
  ModifierKeys modifiers = ModifierKeys::None;
  if (metaState & AMETA_SHIFT_ON)
    modifiers = modifiers | ModifierKeys::Shift;
  if (metaState & AMETA_CTRL_ON)
    modifiers = modifiers | ModifierKeys::Control;
  if (metaState & AMETA_ALT_ON)
    modifiers = modifiers | ModifierKeys::Alt;
  if (metaState & AMETA_META_ON)
    modifiers = modifiers | ModifierKeys::Super;
  return modifiers;
}

// The NDK can't say which character a key types, so it asks Java's KeyEvent,
// which reads the keyboard's layout. Empty for keys that type nothing.
std::string textTypedByKey(ANativeActivity* activity, const AInputEvent* event)
{
  JNIEnv* env = nullptr;
  activity->vm->AttachCurrentThread(&env, nullptr);
  jclass keyEventClass = env->FindClass("android/view/KeyEvent");
  jmethodID constructor = env->GetMethodID(
      keyEventClass,
      "<init>",
      "(JJIIIIII)V");
  jlong timesUnusedByGetUnicodeChar = 0;
  jobject keyEvent = env->NewObject(
      keyEventClass,
      constructor,
      timesUnusedByGetUnicodeChar,
      timesUnusedByGetUnicodeChar,
      AKeyEvent_getAction(event),
      AKeyEvent_getKeyCode(event),
      AKeyEvent_getRepeatCount(event),
      AKeyEvent_getMetaState(event),
      AInputEvent_getDeviceId(event),
      AKeyEvent_getScanCode(event));
  jmethodID getUnicodeChar = env->GetMethodID(
      keyEventClass,
      "getUnicodeChar",
      "()I");
  jint character = env->CallIntMethod(keyEvent, getUnicodeChar);
  env->DeleteLocalRef(keyEvent);
  env->DeleteLocalRef(keyEventClass);

  // Below space are control characters (Enter, Tab); 0x7f is Delete.
  // A dead key (an accent waiting for its letter) comes back negative.
  if (character < ' ' || character == 0x7f)
  {
    return {};
  }
  uint8_t utf8[4];
  uint32_t length = rive::UTF::Encode(utf8, (rive::Unichar)character);
  return std::string((const char*)utf8, length);
}

// Arrow keys on a keyboard and a gamepad's d-pad share key codes; only a
// gamepad's events carry the gamepad source.
bool isFromGamepad(const AInputEvent* event)
{
  return (AInputEvent_getSource(event) & AINPUT_SOURCE_GAMEPAD) ==
         AINPUT_SOURCE_GAMEPAD;
}

void translateGamepadButton(
    const AInputEvent* event,
    int buttonIndex,
    std::vector<InputRecord>& out)
{
  if (AKeyEvent_getRepeatCount(event) > 0)
  {
    return;
  }
  Gamepad& pad = gamepadFor(AInputEvent_getDeviceId(event), out);
  bool down = AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_DOWN;
  setButton(pad, (uint8_t)buttonIndex, down ? 1.f : 0.f, out);
}

void translateKeyboardKey(
    ANativeActivity* activity,
    const AInputEvent* event,
    KeyCode key,
    std::vector<InputRecord>& out)
{
  bool isDown = AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_DOWN;
  InputRecord keyRecord{
      isDown ? InputRecord::Kind::keyDown : InputRecord::Kind::keyUp};
  keyRecord.keyboard = KeyboardEvent{
      .key = key,
      .modifiers = modifiersFromMetaState(AKeyEvent_getMetaState(event)),
      .isRepeat = AKeyEvent_getRepeatCount(event) > 0};
  out.push_back(keyRecord);

  // As on macOS, a key pressed with Control or Super is a shortcut, not text.
  bool isShortcut = keyRecord.keyboard.modifiers &
                    (ModifierKeys::Control | ModifierKeys::Super);
  if (!isDown || isShortcut)
  {
    return;
  }
  InputRecord textRecord{InputRecord::Kind::textInput};
  textRecord.text = textTypedByKey(activity, event);
  if (!textRecord.text.empty())
  {
    out.push_back(textRecord);
  }
}

bool translateKey(
    ANativeActivity* activity,
    const AInputEvent* event,
    std::vector<InputRecord>& out)
{
  int32_t androidKeyCode = AKeyEvent_getKeyCode(event);
  if (androidKeyCode == AKEYCODE_BACK)
  {
    if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_UP &&
        !backArrivesByCallback())
    {
      out.push_back(InputRecord{InputRecord::Kind::back});
    }
    return true;
  }
  int gamepadButton = gamepadButtonIndex(androidKeyCode);
  if (gamepadButton >= 0 && isFromGamepad(event))
  {
    translateGamepadButton(event, gamepadButton, out);
    return true;
  }
  // Keys evi has no code for, such as volume, stay with the system.
  KeyCode key = keyCodeFromAndroidKeyCode(androidKeyCode);
  if (key == KeyCode::Unknown)
  {
    return false;
  }
  translateKeyboardKey(activity, event, key, out);
  return true;
}

// Sticks report -1..1 and triggers 0..1, but the framework leaves the
// device's flat zone to the app, so centre noise is zeroed here. Triggers
// arrive as LTRIGGER/RTRIGGER or BRAKE/GAS depending on the controller.
void translateJoystick(
    ANativeActivity* activity,
    const AInputEvent* event,
    std::vector<InputRecord>& out)
{
  Gamepad& pad = gamepadFor(AInputEvent_getDeviceId(event), out);
  int32_t source = AInputEvent_getSource(event);
  std::optional<InputDeviceJni> jni;
  auto axis = [&](int32_t code) {
    float value = AMotionEvent_getAxisValue(event, code, 0);
    auto it = pad.flats.find(code);
    if (it == pad.flats.end())
    {
      if (!jni)
      {
        jni.emplace(activity);
      }
      float flat = jni->ok() ? jni->flat(pad.deviceId, code, source) : 0.f;
      it = pad.flats.emplace(code, flat).first;
    }
    return std::abs(value) <= it->second ? 0.f : value;
  };
  float leftTrigger = std::max(
      axis(AMOTION_EVENT_AXIS_LTRIGGER),
      axis(AMOTION_EVENT_AXIS_BRAKE));
  float rightTrigger = std::max(
      axis(AMOTION_EVENT_AXIS_RTRIGGER),
      axis(AMOTION_EVENT_AXIS_GAS));
  setAxis(pad, 0, axis(AMOTION_EVENT_AXIS_X), out);
  setAxis(pad, 1, axis(AMOTION_EVENT_AXIS_Y), out);
  setAxis(pad, 2, axis(AMOTION_EVENT_AXIS_Z), out);
  setAxis(pad, 3, axis(AMOTION_EVENT_AXIS_RZ), out);
  setAxis(pad, 4, leftTrigger, out);
  setAxis(pad, 5, rightTrigger, out);
  setButton(pad, 6, leftTrigger, out);
  setButton(pad, 7, rightTrigger, out);
  float hatX = axis(AMOTION_EVENT_AXIS_HAT_X);
  float hatY = axis(AMOTION_EVENT_AXIS_HAT_Y);
  setButton(pad, 12, hatY < -0.5f ? 1.f : 0.f, out);
  setButton(pad, 13, hatY > 0.5f ? 1.f : 0.f, out);
  setButton(pad, 14, hatX < -0.5f ? 1.f : 0.f, out);
  setButton(pad, 15, hatX > 0.5f ? 1.f : 0.f, out);
}

void pushPointer(
    InputRecord::Kind kind,
    const AInputEvent* event,
    size_t index,
    std::vector<InputRecord>& out)
{
  InputRecord record{kind};
  record.pointer.x = AMotionEvent_getX(event, index);
  record.pointer.y = AMotionEvent_getY(event, index);
  record.pointer.button = PointerButton::Left;
  record.pointer.touchIndex = (uint32_t)AMotionEvent_getPointerId(event, index);
  switch (AMotionEvent_getToolType(event, index))
  {
    case AMOTION_EVENT_TOOL_TYPE_MOUSE:
      record.pointer.kind = PointerKind::mouse;
      break;
    case AMOTION_EVENT_TOOL_TYPE_STYLUS:
    case AMOTION_EVENT_TOOL_TYPE_ERASER:
      record.pointer.kind = PointerKind::pen;
      break;
    default:
      // A touchscreen that does not say is still a finger.
      record.pointer.kind = PointerKind::touch;
      break;
  }
  out.push_back(record);
}

void translateTouch(const AInputEvent* event, std::vector<InputRecord>& out)
{
  int32_t action = AMotionEvent_getAction(event);
  size_t index = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                 AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
  size_t count = AMotionEvent_getPointerCount(event);
  switch (action & AMOTION_EVENT_ACTION_MASK)
  {
    case AMOTION_EVENT_ACTION_DOWN:
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
      // A finger lands with no hover first, which a mouse always has.
      pushPointer(InputRecord::Kind::pointerMove, event, index, out);
      pushPointer(InputRecord::Kind::pointerDown, event, index, out);
      break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:
      pushPointer(InputRecord::Kind::pointerUp, event, index, out);
      break;
    case AMOTION_EVENT_ACTION_CANCEL:
      for (size_t i = 0; i < count; i++)
      {
        pushPointer(InputRecord::Kind::pointerUp, event, i, out);
      }
      break;
    case AMOTION_EVENT_ACTION_MOVE:
    case AMOTION_EVENT_ACTION_HOVER_MOVE:
      for (size_t i = 0; i < count; i++)
      {
        pushPointer(InputRecord::Kind::pointerMove, event, i, out);
      }
      break;
    default:
      break;
  }
}

// The NDK has no call for this, so it goes through Java.
void sendAppToBackground(ANativeActivity* activity)
{
  JNIEnv* env = nullptr;
  if (activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
  {
    ANativeActivity_finish(activity);
    return;
  }
  jclass cls = env->GetObjectClass(activity->clazz);
  jmethodID moveTaskToBack = env->GetMethodID(cls, "moveTaskToBack", "(Z)Z");
  env->CallBooleanMethod(activity->clazz, moveTaskToBack, JNI_TRUE);
  env->DeleteLocalRef(cls);
}

} // namespace

bool translateInputEvent(
    ANativeActivity* activity,
    const AInputEvent* event,
    std::vector<InputRecord>& out)
{
  int32_t source = AInputEvent_getSource(event);
  std::lock_guard<std::mutex> lock(s_mutex);
  switch (AInputEvent_getType(event))
  {
    case AINPUT_EVENT_TYPE_KEY:
      return translateKey(activity, event, out);
    case AINPUT_EVENT_TYPE_MOTION:
      if ((source & AINPUT_SOURCE_CLASS_MASK) == AINPUT_SOURCE_CLASS_JOYSTICK)
      {
        translateJoystick(activity, event, out);
        return true;
      }
      if ((source & AINPUT_SOURCE_CLASS_MASK) == AINPUT_SOURCE_CLASS_POINTER)
      {
        translateTouch(event, out);
        return true;
      }
      return false;
    default:
      return false;
  }
}

void pollGamepadRemovals(
    ANativeActivity* activity,
    std::vector<InputRecord>& out)
{
  std::lock_guard<std::mutex> lock(s_mutex);
  if (s_gamepads.empty())
  {
    return;
  }
  InputDeviceJni jni(activity);
  if (!jni.ok())
  {
    return;
  }
  std::unordered_set<int32_t> present = jni.deviceIds();
  for (auto it = s_gamepads.begin(); it != s_gamepads.end();)
  {
    if (present.count(it->deviceId) != 0)
    {
      ++it;
      continue;
    }
    InputRecord record{InputRecord::Kind::gamepadDisconnected};
    record.info.deviceId = it->deviceId;
    out.push_back(record);
    it = s_gamepads.erase(it);
  }
}

void dispatchInput(
    ANativeActivity* activity,
    App* app,
    Window* window,
    const std::vector<InputRecord>& records)
{
  // Touches arrive in pixels; apps take pointers in points.
  float scale = window != nullptr ? window->dpiScale() : 1.f;
  for (const InputRecord& record : records)
  {
    PointerEvent pointer = record.pointer;
    pointer.x /= scale;
    pointer.y /= scale;
    switch (record.kind)
    {
      case InputRecord::Kind::pointerDown:
        app->onPointerDown(window, pointer);
        break;
      case InputRecord::Kind::pointerUp:
        app->onPointerUp(window, pointer);
        break;
      case InputRecord::Kind::pointerMove:
        app->onPointerMove(window, pointer);
        break;
      case InputRecord::Kind::gamepadConnected:
        app->onGamepadConnected(window, record.info);
        break;
      case InputRecord::Kind::gamepadDisconnected:
        app->onGamepadDisconnected(window, record.info.deviceId);
        break;
      case InputRecord::Kind::gamepadInput:
        app->onGamepadInput(window, record.gamepad);
        break;
      case InputRecord::Kind::back:
        if (appHandlesBack())
        {
          app->onBack(window);
        }
        else
        {
          sendAppToBackground(activity);
        }
        break;
      case InputRecord::Kind::keyDown:
        app->onKeyDown(window, record.keyboard);
        break;
      case InputRecord::Kind::keyUp:
        app->onKeyUp(window, record.keyboard);
        break;
      case InputRecord::Kind::textInput:
        app->onTextInput(window, record.text.c_str());
        break;
      case InputRecord::Kind::link:
        app->onOpenLink(record.text.c_str());
        break;
    }
  }
}

void forgetGamepads()
{
  std::lock_guard<std::mutex> lock(s_mutex);
  s_gamepads.clear();
}

} // namespace evi::android
