#include "rive_cli/player/android_cloud.hpp"

#if defined(EVI_PLATFORM_ANDROID) && defined(WITH_RIVE_SCRIPTNET)
#include "rive/scriptnet/socket.hpp"
#include <mutex>
#include <unordered_map>

namespace rive::cli
{
namespace
{
using namespace rive::scriptnet;

jclass socketClass = nullptr;
jmethodID construct, sendBytes, queuedBytes, closeStream;

// An OkHttp callback can outlive the socket. Give it only the thread-safe
// inbox, and retire its id before asking Java to close.
std::mutex inboxMutex;
std::unordered_map<jlong, std::shared_ptr<SocketInbox>> inboxes;
jlong lastId = 0;

class AndroidSocket final : public Socket
{
public:
  static std::unique_ptr<Socket> open(const std::string& url)
  {
    JNIEnv* env = cloudEnv();
    if (env == nullptr)
    {
      return nullptr;
    }

    jstring address = env->NewStringUTF(url.c_str());
    if (clearPendingJavaException(env) || address == nullptr)
    {
      return nullptr;
    }

    auto socket = std::make_unique<AndroidSocket>();
    jobject local = env->NewObject(
        socketClass,
        construct,
        socket->m_id,
        address,
        (jint)kSocketMaxMessageBytes);
    env->DeleteLocalRef(address);
    if (clearPendingJavaException(env) || local == nullptr)
    {
      return nullptr;
    }

    socket->m_stream = env->NewGlobalRef(local);
    env->DeleteLocalRef(local);
    if (clearPendingJavaException(env) || socket->m_stream == nullptr)
    {
      return nullptr;
    }
    return socket;
  }

  AndroidSocket()
  {
    std::lock_guard<std::mutex> lock(inboxMutex);
    m_id = ++lastId;
    inboxes.emplace(m_id, m_inbox);
  }

  ~AndroidSocket() override { close(kSocketCloseNormal); }

  void send(const uint8_t* data, size_t size) override
  {
    if (m_inbox->state() != SocketState::open)
    {
      return;
    }

    JNIEnv* env = cloudEnv();
    jbyteArray bytes = env ? env->NewByteArray((jsize)size) : nullptr;
    if (!env || clearPendingJavaException(env) || !bytes)
    {
      close(kSocketCloseAbnormal);
      return;
    }

    if (size != 0)
    {
      env->SetByteArrayRegion(bytes, 0, (jsize)size, (const jbyte*)data);
    }
    bool sent = !clearPendingJavaException(env) &&
                env->CallBooleanMethod(m_stream, sendBytes, bytes);
    env->DeleteLocalRef(bytes);
    if (clearPendingJavaException(env) || !sent)
    {
      close(kSocketCloseAbnormal);
    }
  }

  size_t buffered() const override
  {
    JNIEnv* env = cloudEnv();
    if (m_stream == nullptr || env == nullptr)
    {
      return 0;
    }

    jlong queued = env->CallLongMethod(m_stream, queuedBytes);
    if (clearPendingJavaException(env))
    {
      m_inbox->closed(kSocketCloseAbnormal);
      return 0;
    }
    return (size_t)queued;
  }

  void close(uint16_t code) override
  {
    {
      std::lock_guard<std::mutex> lock(inboxMutex);
      if (!inboxes.erase(m_id))
      {
        return;
      }
    }
    m_inbox->closed(code);

    JNIEnv* env = cloudEnv();
    if (env != nullptr && m_stream != nullptr)
    {
      // 1006 describes a transport failure locally and cannot go on the wire.
      jint wire = code == kSocketCloseAbnormal ? 1011 : code;
      env->CallVoidMethod(m_stream, closeStream, wire);
      clearPendingJavaException(env);
      env->DeleteGlobalRef(m_stream);
    }
    m_stream = nullptr;
  }

private:
  jlong m_id;
  jobject m_stream = nullptr;
};

std::shared_ptr<SocketInbox> findInbox(jlong id)
{
  std::lock_guard<std::mutex> lock(inboxMutex);
  auto it = inboxes.find(id);
  return it == inboxes.end() ? nullptr : it->second;
}

void JNICALL onOpen(JNIEnv*, jclass, jlong id)
{
  if (auto inbox = findInbox(id))
  {
    inbox->opened();
  }
}

jboolean JNICALL onMessage(JNIEnv* env, jclass, jlong id, jbyteArray bytes)
{
  auto inbox = findInbox(id);
  if (!inbox)
  {
    return JNI_FALSE;
  }

  jsize size = env->GetArrayLength(bytes);
  jbyte* data = env->GetByteArrayElements(bytes, nullptr);
  if (clearPendingJavaException(env) || data == nullptr)
  {
    inbox->closed(kSocketCloseAbnormal);
    return JNI_FALSE;
  }

  bool accepted = inbox->received((const uint8_t*)data, size);
  env->ReleaseByteArrayElements(bytes, data, JNI_ABORT);
  return accepted;
}

void JNICALL onClose(JNIEnv*, jclass, jlong id, jint code)
{
  if (auto inbox = findInbox(id))
  {
    inbox->closed((uint16_t)code);
  }
}
} // namespace

bool initCloudSockets(JNIEnv* env, jclass type)
{
  if (socketClass == nullptr)
  {
    static const JNINativeMethod methods[] = {
        {"opened", "(J)V", (void*)onOpen},
        {"received", "(J[B)Z", (void*)onMessage},
        {"closed", "(JI)V", (void*)onClose},
    };
    jint result = env->RegisterNatives(type, methods, 3);
    if (clearPendingJavaException(env) || result != JNI_OK)
    {
      return false;
    }

    auto method = [&](jmethodID& id, const char* name, const char* signature) {
      id = env->GetMethodID(type, name, signature);
      return !clearPendingJavaException(env) && id != nullptr;
    };
    if (!method(construct, "<init>", "(JLjava/lang/String;I)V") ||
        !method(sendBytes, "send", "([B)Z") ||
        !method(queuedBytes, "buffered", "()J") ||
        !method(closeStream, "close", "(I)V"))
    {
      return false;
    }

    socketClass = static_cast<jclass>(env->NewGlobalRef(type));
    if (clearPendingJavaException(env) || socketClass == nullptr)
    {
      return false;
    }
  }

  scriptnet::setSocketOpener(AndroidSocket::open);
  return true;
}
} // namespace rive::cli
#endif
