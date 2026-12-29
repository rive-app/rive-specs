#include "rive_cli/player/app_cloud.hpp"

#if defined(EVI_PLATFORM_IOS) && defined(WITH_RIVE_SCRIPTNET)
#import <Foundation/Foundation.h>

#include "rive_cli/player/device_key.hpp"
#include "rive_cli/player/live_link.hpp"
#include <cstdio>
#include <mutex>

namespace rive::cli
{
namespace
{
using namespace rive::scriptnet;

NSDictionary* keyQuery(NSData* tag)
{
  return @{
    (id)kSecClass : (id)kSecClassKey,
    (id)kSecAttrKeyClass : (id)kSecAttrKeyClassPrivate,
    (id)kSecAttrKeyType : (id)kSecAttrKeyTypeECSECPrimeRandom,
    (id)kSecAttrApplicationTag : tag,
  };
}

SecKeyRef makeKey(NSData* tag, bool enclave, CFErrorRef* error)
{
  SecAccessControlRef access = SecAccessControlCreateWithFlags(
      nullptr,
      kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
      enclave ? kSecAccessControlPrivateKeyUsage : 0,
      error);
  if (access == nullptr)
    return nullptr;
  NSMutableDictionary* privateKey = [@{
    (id)kSecAttrIsPermanent : @YES,
    (id)kSecAttrApplicationTag : tag,
    (id)kSecAttrAccessControl : (__bridge id)access,
  } mutableCopy];
  CFRelease(access);
  if (!enclave)
    privateKey[(id)kSecAttrIsExtractable] = @NO;
  NSMutableDictionary* attributes = [@{
    (id)kSecAttrKeyType : (id)kSecAttrKeyTypeECSECPrimeRandom,
    (id)kSecAttrKeySizeInBits : @256,
    (id)kSecPrivateKeyAttrs : privateKey,
  } mutableCopy];
  if (enclave)
    attributes[(id)kSecAttrTokenID] = (id)kSecAttrTokenIDSecureEnclave;
  return SecKeyCreateRandomKey((__bridge CFDictionaryRef)attributes, error);
}

// Returned retained, for the caller to release.
SecKeyRef deviceKey(NSData* tag)
{
  // Two hellos racing here would each make a key under the one tag.
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  NSMutableDictionary* query = [keyQuery(tag) mutableCopy];
  query[(id)kSecReturnRef] = @YES;
  CFTypeRef found = nullptr;
  OSStatus status = SecItemCopyMatching(
      (__bridge CFDictionaryRef)query, &found);
  if (status == errSecSuccess)
    return (SecKeyRef)found;
  // Before the first unlock the key is there but cannot be read, and a new
  // one would leave the player and their saves behind.
  if (status != errSecItemNotFound)
  {
    std::fprintf(
        stderr,
        "Rive Cloud: could not read the device key (%d)\n",
        (int)status);
    return nullptr;
  }

  for (bool enclave : {true, false})
  {
    CFErrorRef error = nullptr;
    if (SecKeyRef key = makeKey(tag, enclave, &error))
      return key;
    if (error == nullptr)
      continue;
    // The simulator has no Secure Enclave, so its refusal says nothing.
    if (!(enclave && TARGET_OS_SIMULATOR))
    {
      std::fprintf(
          stderr,
          "Rive Cloud: could not make a %s device key: %s\n",
          enclave ? "Secure Enclave" : "Keychain",
          ((__bridge NSError*)error).description.UTF8String);
    }
    CFRelease(error);
  }
  return nullptr;
}

void signHello(
    NSData* tag,
    const std::string& message,
    const CloudEndpoint::HelloSigned& done)
{
  std::string jwk, signature;
  bool ok = false;
  if (SecKeyRef key = deviceKey(tag))
  {
    ok = signHelloWith(key, message, &jwk, &signature);
    CFRelease(key);
  }
  done(ok, std::move(jwk), std::move(signature));
}

void forgetKey(NSData* tag)
{
  OSStatus status = SecItemDelete((__bridge CFDictionaryRef)keyQuery(tag));
  if (status != errSecSuccess && status != errSecItemNotFound)
  {
    std::fprintf(
        stderr,
        "Rive Cloud: could not remove the device key (%d)\n",
        (int)status);
  }
}
} // namespace

uint64_t appCloudEndpoint(const std::string& rivPath)
{
  // Found through the signed bundle, never beside a path an argument named.
  NSString* path = [NSBundle.mainBundle pathForResource:@(kCloudAsset)
                                                 ofType:nil];
  NSString* text = path
                       ? [NSString stringWithContentsOfFile:path
                                                   encoding:NSUTF8StringEncoding
                                                      error:nil]
                       : nil;
  CloudEndpoint endpoint;
  if (text == nil || !readAppCloudConfig(
                         decomposed(text.UTF8String),
                         decomposed(appBundleDirectory()),
                         decomposed(rivPath),
                         endpoint))
  {
    return 0;
  }

  // No install id. It is only a label, and keeping one would need another
  // entry in the app's privacy manifest.
  std::string name = "rive.cloud.device." + cloudKeyScope(endpoint);
  NSData* tag = [NSData dataWithBytes:name.data() length:name.size()];
  endpoint.signHello =
      [tag](const std::string& message, CloudEndpoint::HelloSigned done) {
        @autoreleasepool
        {
          signHello(tag, message, done);
        }
      };
  endpoint.forgetDevice = [tag]() {
    @autoreleasepool
    {
      forgetKey(tag);
    }
  };
  return addCloudEndpoint(std::move(endpoint));
}
} // namespace rive::cli
#endif
