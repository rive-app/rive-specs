#include "ws_frame.hpp"

#include <cstring>

namespace
{
std::vector<uint8_t> sha1(const std::string& input)
{
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};

  std::vector<uint8_t> message(input.begin(), input.end());
  uint64_t bitLength = (uint64_t)message.size() * 8;
  message.push_back(0x80);
  while (message.size() % 64 != 56)
  {
    message.push_back(0);
  }
  for (int shift = 56; shift >= 0; shift -= 8)
  {
    message.push_back((uint8_t)(bitLength >> shift));
  }

  auto rotate = [](uint32_t value, uint32_t bits) {
    return (value << bits) | (value >> (32 - bits));
  };

  for (size_t chunk = 0; chunk < message.size(); chunk += 64)
  {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
    {
      const uint8_t* p = &message[chunk + i * 4];
      w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
             ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    }
    for (int i = 16; i < 80; i++)
    {
      w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++)
    {
      uint32_t f, k;
      if (i < 20)
      {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      }
      else if (i < 40)
      {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      }
      else if (i < 60)
      {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      }
      else
      {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      uint32_t temp = rotate(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rotate(b, 30);
      b = a;
      a = temp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }

  std::vector<uint8_t> digest(20);
  for (int i = 0; i < 5; i++)
  {
    digest[i * 4 + 0] = (uint8_t)(h[i] >> 24);
    digest[i * 4 + 1] = (uint8_t)(h[i] >> 16);
    digest[i * 4 + 2] = (uint8_t)(h[i] >> 8);
    digest[i * 4 + 3] = (uint8_t)h[i];
  }
  return digest;
}

std::string base64(const std::vector<uint8_t>& input)
{
  static const char* kAlphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < input.size(); i += 3)
  {
    uint32_t bits = (uint32_t)input[i] << 16;
    size_t remaining = input.size() - i;
    if (remaining > 1)
    {
      bits |= (uint32_t)input[i + 1] << 8;
    }
    if (remaining > 2)
    {
      bits |= input[i + 2];
    }
    out.push_back(kAlphabet[(bits >> 18) & 0x3f]);
    out.push_back(kAlphabet[(bits >> 12) & 0x3f]);
    out.push_back(remaining > 1 ? kAlphabet[(bits >> 6) & 0x3f] : '=');
    out.push_back(remaining > 2 ? kAlphabet[bits & 0x3f] : '=');
  }
  return out;
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
} // namespace

namespace rive::cli::ws
{

HandshakeState readHandshake(
    const std::vector<uint8_t>& in,
    size_t& consumed,
    std::string& response)
{
  static const char kTerminator[] = "\r\n\r\n";
  std::string request(in.begin(), in.end());
  size_t end = request.find(kTerminator);
  if (end == std::string::npos)
  {
    // A request this long without headers ending is not one of ours.
    return in.size() > 8192 ? HandshakeState::invalid
                            : HandshakeState::incomplete;
  }
  consumed = end + 4;

  std::string lowered;
  lowered.reserve(request.size());
  for (char c : request)
  {
    lowered.push_back(lower(c));
  }
  size_t keyPos = lowered.find("sec-websocket-key:");
  if (keyPos == std::string::npos || keyPos > end)
  {
    return HandshakeState::invalid;
  }
  size_t valueStart = request.find_first_not_of(" \t", keyPos + 18);
  size_t valueEnd = request.find("\r\n", valueStart);
  if (valueStart == std::string::npos || valueEnd == std::string::npos)
  {
    return HandshakeState::invalid;
  }
  std::string key = request.substr(valueStart, valueEnd - valueStart);

  std::string accept = base64(
      sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
  response = "HTTP/1.1 101 Switching Protocols\r\n"
             "Upgrade: websocket\r\n"
             "Connection: Upgrade\r\n"
             "Sec-WebSocket-Accept: " +
             accept + "\r\n\r\n";
  return HandshakeState::ready;
}

bool decodeFrame(
    const std::vector<uint8_t>& in,
    size_t& consumed,
    Frame& frame,
    bool& invalid)
{
  invalid = false;
  if (in.size() < 2)
  {
    return false;
  }
  frame.fin = (in[0] & 0x80) != 0;
  frame.opcode = in[0] & 0x0f;
  bool masked = (in[1] & 0x80) != 0;
  uint64_t length = in[1] & 0x7f;
  size_t offset = 2;
  if (length == 126)
  {
    if (in.size() < offset + 2)
    {
      return false;
    }
    length = ((uint64_t)in[offset] << 8) | in[offset + 1];
    offset += 2;
  }
  else if (length == 127)
  {
    if (in.size() < offset + 8)
    {
      return false;
    }
    length = 0;
    for (int i = 0; i < 8; i++)
    {
      length = (length << 8) | in[offset + i];
    }
    offset += 8;
  }
  if (length > kMaxFrameSize)
  {
    invalid = true;
    return false;
  }
  uint8_t mask[4] = {0, 0, 0, 0};
  if (masked)
  {
    if (in.size() < offset + 4)
    {
      return false;
    }
    memcpy(mask, &in[offset], 4);
    offset += 4;
  }
  if (in.size() < offset + length)
  {
    return false;
  }
  frame.payload.resize(length);
  for (uint64_t i = 0; i < length; i++)
  {
    frame.payload[i] = masked ? (uint8_t)(in[offset + i] ^ mask[i & 3])
                              : in[offset + i];
  }
  consumed = offset + (size_t)length;
  return true;
}

void encodeFrame(
    uint8_t opcode,
    const uint8_t* data,
    size_t size,
    std::vector<uint8_t>& out)
{
  out.push_back(0x80 | opcode);
  if (size < 126)
  {
    out.push_back((uint8_t)size);
  }
  else if (size <= 0xffff)
  {
    out.push_back(126);
    out.push_back((uint8_t)(size >> 8));
    out.push_back((uint8_t)size);
  }
  else
  {
    out.push_back(127);
    for (int shift = 56; shift >= 0; shift -= 8)
    {
      out.push_back((uint8_t)((uint64_t)size >> shift));
    }
  }
  out.insert(out.end(), data, data + size);
}

} // namespace rive::cli::ws
