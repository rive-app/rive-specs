#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#if defined(__APPLE__)
#include <Security/Security.h>
#endif

namespace rive::cli
{
inline std::string base64url(const uint8_t* data, size_t size)
{
  static const char* table =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  for (size_t i = 0; i < size; i += 3)
  {
    uint32_t v = (uint32_t)data[i] << 16;
    if (i + 1 < size)
      v |= (uint32_t)data[i + 1] << 8;
    if (i + 2 < size)
      v |= data[i + 2];
    out += table[(v >> 18) & 63];
    out += table[(v >> 12) & 63];
    if (i + 1 < size)
      out += table[(v >> 6) & 63];
    if (i + 2 < size)
      out += table[v & 63];
  }
  return out;
}

// A DER ECDSA signature as raw r||s, 32 bytes each.
inline bool derToRaw(const uint8_t* der, size_t size, uint8_t raw[64])
{
  size_t at = 0;
  if (size < 8 || der[at++] != 0x30)
    return false;
  at += (der[at] & 0x80) ? 1 + (der[at] & 0x7f) : 1;
  for (int part = 0; part < 2; part++)
  {
    if (at + 2 > size || der[at++] != 0x02)
      return false;
    size_t len = der[at++];
    if (at + len > size)
      return false;
    const uint8_t* p = der + at;
    while (len > 32 && *p == 0)
    {
      p++;
      len--;
    }
    if (len > 32)
      return false;
    std::memset(raw + part * 32, 0, 32);
    std::memcpy(raw + part * 32 + (32 - len), p, len);
    at += (size_t)(p - (der + at)) + len;
  }
  return true;
}

// An uncompressed P-256 point, 0x04 then x and y, as a public JWK.
inline bool pointToJwk(const uint8_t* point, size_t size, std::string* jwk)
{
  if (size != 65 || point[0] != 0x04)
    return false;
  *jwk = "{\"kty\":\"EC\",\"crv\":\"P-256\",\"x\":\"" +
         base64url(point + 1, 32) + "\",\"y\":\"" + base64url(point + 33, 32) +
         "\"}";
  return true;
}

#if defined(__APPLE__)
// The public half of [key] as a JWK.
inline bool publicJwkOf(SecKeyRef key, std::string* publicJwk)
{
  SecKeyRef pub = SecKeyCopyPublicKey(key);
  CFDataRef point = pub ? SecKeyCopyExternalRepresentation(pub, nullptr)
                        : nullptr;
  if (pub)
    CFRelease(pub);
  if (point == nullptr)
    return false;
  bool ok = pointToJwk(
      CFDataGetBytePtr(point),
      (size_t)CFDataGetLength(point),
      publicJwk);
  CFRelease(point);
  return ok;
}

// What a hello carries: the public key and the raw signature in base64url.
inline bool signHelloWith(
    SecKeyRef key,
    const std::string& message,
    std::string* publicJwk,
    std::string* signature)
{
  CFDataRef data = CFDataCreate(
      nullptr,
      (const UInt8*)message.data(),
      (CFIndex)message.size());
  CFDataRef der = SecKeyCreateSignature(
      key,
      kSecKeyAlgorithmECDSASignatureMessageX962SHA256,
      data,
      nullptr);
  CFRelease(data);
  if (der == nullptr)
    return false;
  uint8_t raw[64];
  bool ok = derToRaw(
                CFDataGetBytePtr(der),
                (size_t)CFDataGetLength(der),
                raw) &&
            publicJwkOf(key, publicJwk);
  CFRelease(der);
  if (ok)
    *signature = base64url(raw, 64);
  return ok;
}
#endif
} // namespace rive::cli
