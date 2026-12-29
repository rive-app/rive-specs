#pragma once

#if defined(EVI_PLATFORM_ANDROID) && defined(WITH_RIVE_SCRIPTNET)
#include <jni.h>

namespace rive::cli
{
JNIEnv* cloudEnv();
bool clearPendingJavaException(JNIEnv* env);
bool initCloudSockets(JNIEnv* env, jclass socketClass);
} // namespace rive::cli
#endif
