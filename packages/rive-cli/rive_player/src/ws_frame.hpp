#ifndef _RIVE_CLI_WS_FRAME_HPP_
#define _RIVE_CLI_WS_FRAME_HPP_

#include <cstdint>
#include <string>
#include <vector>

// The sliver of RFC 6455 the live link server needs to accept a browser
// client: the upgrade handshake and binary frames. Everything else (masking
// on the server side, extensions, text frames) is out of scope.
namespace rive::cli::ws
{

enum class HandshakeState
{
  incomplete,
  ready,
  invalid,
};

// Parses an HTTP upgrade request out of the front of `in`. On ready,
// `consumed` covers the request and `response` is the 101 to send back.
HandshakeState readHandshake(
    const std::vector<uint8_t>& in,
    size_t& consumed,
    std::string& response);

constexpr uint8_t kOpcodeContinuation = 0x0;
constexpr uint8_t kOpcodeText = 0x1;
constexpr uint8_t kOpcodeBinary = 0x2;
constexpr uint8_t kOpcodeClose = 0x8;
constexpr uint8_t kOpcodePing = 0x9;
constexpr uint8_t kOpcodePong = 0xa;

struct Frame
{
  uint8_t opcode = 0;
  bool fin = true;
  std::vector<uint8_t> payload;
};

// Largest frame we accept. Builds arrive chunked, so anything beyond this is a
// broken or hostile peer rather than a big project.
constexpr uint64_t kMaxFrameSize = 8u * 1024u * 1024u;

// Decodes one frame from the front of `in`, unmasking as needed. False means
// the frame is not all here yet, or, with `invalid` set, that the peer is not
// framing correctly and the connection should go.
bool decodeFrame(
    const std::vector<uint8_t>& in,
    size_t& consumed,
    Frame& frame,
    bool& invalid);

// Appends one unmasked server frame.
void encodeFrame(
    uint8_t opcode,
    const uint8_t* data,
    size_t size,
    std::vector<uint8_t>& out);

} // namespace rive::cli::ws
#endif
