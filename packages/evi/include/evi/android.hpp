#ifndef _EVI_ANDROID_HPP_
#define _EVI_ANDROID_HPP_

#ifdef __ANDROID__
#include <android/native_activity.h>

#include <cstdint>
#include <memory>

namespace evi::android
{
// The app's Android activity, for calling Android APIs that evi doesn't
// cover. Null before the app starts and after it closes.
ANativeActivity* activity();

// Load an app class on the calling thread, including a native render thread.
jclass loadClassFromApk(
    ANativeActivity* activity,
    JNIEnv* env,
    const char* name);

// True while the app has a screen to go back to; otherwise back leaves the app.
void setHandlesBack(bool handles);

// Lets the system splash go. An app whose activity is EviActivity with
// <meta-data android:name="app.rive.evi.holdSplash" android:value="true"/>
// keeps the splash up over its first frames until it calls this.
void releaseSplash();

// A sandboxed process of the app's own, running the app's native code. It
// has neither the app's files nor the network: what it needs comes over the
// socket. It ends when the app's end of that socket closes.
class Process
{
public:
  ~Process();
  // This end of the socket, the caller's to close from then on.
  int takeSocket();

private:
  friend std::unique_ptr<Process> startProcess(const char*, bool);
  int m_socket = -1;
  int64_t m_binding = 0;
};

// Whether this Android starts them: 10 and later.
bool startsProcesses();
// Starts one, which loads the app's library and calls
// evi_android_process_main with role and the other end of the socket. Each
// call starts a process of its own. important gives it the app's priority,
// for what the user is looking at. Null before Android 10, and when the
// app's manifest does not declare app.rive.evi.ProcessService with
// android:isolatedProcess="true".
std::unique_ptr<Process> startProcess(const char* role, bool important);
} // namespace evi::android

// What a process startProcess made runs, after which it ends. An app that
// starts processes defines it.
extern "C" void evi_android_process_main(const char* role, int socket);
#endif

#endif
