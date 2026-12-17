#include "evi/android.hpp"

#include <jni.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace evi::android
{
namespace
{
// The calling thread's way into Java, left as it was found: Android aborts
// when a thread ends still attached.
struct Java
{
  JavaVM* vm;
  JNIEnv* env = nullptr;
  bool attached = false;

  explicit Java(ANativeActivity* activity) : vm(activity->vm)
  {
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_EDETACHED)
    {
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
    }
  }
  ~Java()
  {
    if (attached)
    {
      vm->DetachCurrentThread();
    }
  }
};

// Classes in the APK only load through the activity's class loader. Null
// when the APK does not carry the service.
jclass serviceClass(ANativeActivity* activity, JNIEnv* env)
{
  jobject loader = env->CallObjectMethod(
      activity->clazz,
      env->GetMethodID(
          env->GetObjectClass(activity->clazz),
          "getClassLoader",
          "()Ljava/lang/ClassLoader;"));
  auto service = static_cast<jclass>(env->CallObjectMethod(
      loader,
      env->GetMethodID(
          env->FindClass("java/lang/ClassLoader"),
          "loadClass",
          "(Ljava/lang/String;)Ljava/lang/Class;"),
      env->NewStringUTF("app.rive.evi.ProcessService")));
  if (env->ExceptionCheck())
  {
    env->ExceptionClear();
    return nullptr;
  }
  return service;
}
} // namespace

bool startsProcesses()
{
  ANativeActivity* activity = evi::android::activity();
  return activity != nullptr && activity->sdkVersion >= 29;
}

std::unique_ptr<Process> startProcess(const char* role, bool important)
{
  ANativeActivity* activity = evi::android::activity();
  int sockets[2];
  if (activity == nullptr ||
      socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0)
  {
    return nullptr;
  }
  Java java(activity);
  jclass service = java.env != nullptr ? serviceClass(activity, java.env)
                                       : nullptr;
  // The service takes the second socket whether or not it starts.
  jlong
      binding = service == nullptr
                    ? 0
                    : java.env->CallStaticLongMethod(
                          service,
                          java.env->GetStaticMethodID(
                              service,
                              "start",
                              "(Landroid/app/Activity;Ljava/lang/String;ZI)J"),
                          activity->clazz,
                          java.env->NewStringUTF(role),
                          (jboolean)important,
                          sockets[1]);
  if (service == nullptr)
  {
    close(sockets[1]);
  }
  if (binding == 0)
  {
    close(sockets[0]);
    return nullptr;
  }
  std::unique_ptr<Process> process(new Process());
  process->m_socket = sockets[0];
  process->m_binding = binding;
  return process;
}

int Process::takeSocket()
{
  int socket = m_socket;
  m_socket = -1;
  return socket;
}

Process::~Process()
{
  if (m_socket >= 0)
  {
    close(m_socket);
  }
  ANativeActivity* activity = evi::android::activity();
  if (activity == nullptr)
  {
    return;
  }
  Java java(activity);
  jclass service = java.env != nullptr ? serviceClass(activity, java.env)
                                       : nullptr;
  if (service != nullptr)
  {
    java.env->CallStaticVoidMethod(
        service,
        java.env
            ->GetStaticMethodID(service, "stop", "(Landroid/app/Activity;J)V"),
        activity->clazz,
        (jlong)m_binding);
  }
}
} // namespace evi::android

__attribute__((weak)) void evi_android_process_main(const char*, int) {}

// In main_android.cpp.
void forwardStdioToLogcat();

// In the process the service started, on a thread of its own.
extern "C" JNIEXPORT void JNICALL Java_app_rive_evi_ProcessService_run(
    JNIEnv* env,
    jclass,
    jint socket,
    jstring role)
{
  forwardStdioToLogcat();
  // Android keeps a process it has no more use for, work and all.
  std::thread([socket] {
    pollfd app{socket, POLLRDHUP, 0};
    while ((app.revents & (POLLRDHUP | POLLHUP | POLLERR)) == 0)
    {
      poll(&app, 1, -1);
    }
    _exit(0);
  }).detach();
  const char* utf8 = env->GetStringUTFChars(role, nullptr);
  evi_android_process_main(utf8, socket);
  env->ReleaseStringUTFChars(role, utf8);
}
