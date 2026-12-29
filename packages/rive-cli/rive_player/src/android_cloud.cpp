#include "rive_cli/player/android_cloud.hpp"

#if defined(EVI_PLATFORM_ANDROID) && defined(WITH_RIVE_SCRIPTNET)
#include "evi/android.hpp"
#include "rive/scriptnet/net.hpp"
#include "rive/scriptnet/socket.hpp"
#include "rive_cli/player/app_cloud.hpp"
#include "rive_cli/player/live_link.hpp"
#include <android/asset_manager.h>
#include <cstdio>
#include <memory>

namespace rive::cli
{
namespace
{
using namespace rive::scriptnet;
uint64_t install(ANativeActivity*, JNIEnv*, CloudEndpoint);
} // namespace

uint64_t appCloudEndpoint(const std::string& rivPath)
{
  auto* activity = evi::android::activity();
  // Read the signed asset directly, never a path selected by an intent.
  AAsset* asset = AAssetManager_open(
      activity->assetManager,
      kCloudAsset,
      AASSET_MODE_BUFFER);
  if (!asset)
    return 0;

  const char* data = static_cast<const char*>(AAsset_getBuffer(asset));
  std::string config(data ? std::string(data, AAsset_getLength(asset)) : "");
  AAsset_close(asset);

  CloudEndpoint endpoint;
  if (!readAppCloudConfig(
          config,
          activity->internalDataPath,
          rivPath,
          endpoint))
  {
    return 0;
  }

  JNIEnv* env = cloudEnv();
  if (!env || env->PushLocalFrame(32) != JNI_OK)
    return 0;
  uint64_t id = install(activity, env, std::move(endpoint));
  env->PopLocalFrame(nullptr);
  if (!id)
    std::fprintf(stderr, "Rive Cloud: Android setup failed\n");
  return id;
}

namespace
{
// The device key stays in Java. A hello in flight can outlive the scene
// that started it, so its callback keeps the identity alive.
class Device
{
public:
  bool init(JNIEnv* env, ANativeActivity* activity, CloudEndpoint& endpoint)
  {
    jclass type = evi::android::loadClassFromApk(
        activity,
        env,
        "app.rive.player.CloudIdentity");
    if (!type)
      return false;
    auto constructor = env->GetMethodID(
        type,
        "<init>",
        "(Landroid/content/Context;Ljava/lang/String;)V");
    if (clearPendingJavaException(env))
      return false;
    auto installId = env->GetMethodID(
        type,
        "installId",
        "()Ljava/lang/String;");
    if (clearPendingJavaException(env))
      return false;
    m_sign = env->GetMethodID(type, "signHello", "([B)[Ljava/lang/String;");
    if (clearPendingJavaException(env))
      return false;
    m_forget = env->GetMethodID(type, "forgetDevice", "()V");
    if (clearPendingJavaException(env))
      return false;

    std::string scope = cloudKeyScope(endpoint);
    auto key = env->NewStringUTF(scope.c_str());
    if (clearPendingJavaException(env))
      return false;
    jobject identity = env->NewObject(type, constructor, activity->clazz, key);
    if (clearPendingJavaException(env))
      return false;
    m_identity = env->NewGlobalRef(identity);
    if (clearPendingJavaException(env))
      return false;

    jobject id = env->CallObjectMethod(identity, installId);
    if (clearPendingJavaException(env))
      return false;
    endpoint.installId = ascii(env, id);
    return !endpoint.installId.empty();
  }

  ~Device()
  {
    if (m_identity)
    {
      if (JNIEnv* env = cloudEnv())
        env->DeleteGlobalRef(m_identity);
    }
  }

  void sign(const std::string& message, CloudEndpoint::HelloSigned done)
  {
    std::string jwk, signature;
    JNIEnv* env = cloudEnv();
    if (env && env->PushLocalFrame(4) == JNI_OK)
    {
      auto bytes = env->NewByteArray(message.size());
      if (bytes)
      {
        env->SetByteArrayRegion(
            bytes,
            0,
            message.size(),
            (const jbyte*)message.data());
        auto pair = static_cast<jobjectArray>(
            env->CallObjectMethod(m_identity, m_sign, bytes));
        if (!clearPendingJavaException(env) && pair)
        {
          jwk = ascii(env, env->GetObjectArrayElement(pair, 0));
          signature = ascii(env, env->GetObjectArrayElement(pair, 1));
        }
      }
      env->PopLocalFrame(nullptr);
    }
    if (env)
      clearPendingJavaException(env);

    bool ok = !jwk.empty() && !signature.empty();
    done(ok, std::move(jwk), std::move(signature));
  }

  void forget()
  {
    if (JNIEnv* env = cloudEnv())
    {
      env->CallVoidMethod(m_identity, m_forget);
      clearPendingJavaException(env);
    }
  }

private:
  // Install IDs, public JWKs and base64url signatures are ASCII.
  static std::string ascii(JNIEnv* env, jobject obj)
  {
    auto value = static_cast<jstring>(obj);
    const char* chars = value ? env->GetStringUTFChars(value, nullptr)
                              : nullptr;
    if (clearPendingJavaException(env) || !chars)
      return {};
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
  }

  jobject m_identity = nullptr;
  jmethodID m_sign, m_forget;
};

uint64_t install(ANativeActivity* activity, JNIEnv* env, CloudEndpoint endpoint)
{
  auto device = std::make_shared<Device>();
  if (!device->init(env, activity, endpoint))
    return 0;

  auto socket = evi::android::loadClassFromApk(
      activity,
      env,
      "app.rive.player.CloudSocket");
  if (!socket || !initCloudSockets(env, socket))
    return 0;

  endpoint.signHello =
      [device](const std::string& message, CloudEndpoint::HelloSigned done) {
        device->sign(message, std::move(done));
      };
  endpoint.forgetDevice = [device]() { device->forget(); };
  // File::import takes ownership. Other activities and live previews
  // in the same process must never inherit this player's identity.
  return addCloudEndpoint(std::move(endpoint));
}
} // namespace

JNIEnv* cloudEnv()
{
  // A socket sends on every frame. Keep the native thread attached until
  // it ends, and leave Java's own threads alone.
  static JavaVM* vm = evi::android::activity()->vm;
  struct Attachment
  {
    bool owned = false;
    ~Attachment()
    {
      if (owned)
        vm->DetachCurrentThread();
    }
  };
  static thread_local Attachment thread;
  JNIEnv* env = nullptr;
  if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_EDETACHED)
  {
    thread.owned = vm->AttachCurrentThreadAsDaemon(&env, nullptr) == JNI_OK;
  }
  return env;
}

bool clearPendingJavaException(JNIEnv* env)
{
  if (!env->ExceptionCheck())
    return false;
  env->ExceptionClear();
  return true;
}
} // namespace rive::cli
#endif
