#include "rive_cli/player/live_link.hpp"

#include "ws_frame.hpp"

#include "rive/wasm/aot_artifact.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include <emscripten/websocket.h>
#else
#include "socket_compat.hpp"

#include <thread>
using namespace rive::cli::sockets;
#endif

namespace
{
// Wire framing, identical in both directions and inside a WebSocket binary
// message: magic, version, type, payload size, payload.
constexpr uint8_t kMagic[4] = {'R', 'V', 'L', 'K'};
constexpr uint16_t kProtocolVersion = 1;
constexpr size_t kHeaderSize = 12;
// Builds arrive in chunks, so any message larger than one is a desync. This
// bounds the parse buffer, it is not a limit on project size.
constexpr uint32_t kMaxMessage = 4u * 1024u * 1024u;
constexpr size_t kChunkSize = 256u * 1024u;
// How much queued output a connection may hold before the server stops
// cutting chunks for it. A slow device costs latency, never memory.
constexpr size_t kSendHighWater = 2 * kChunkSize;

enum class MessageType : uint16_t
{
  log = 2,
  hello = 3,
  buildBegin = 4,
  buildChunk = 5,
  buildEnd = 6,
  // Host to device, inside a build: u32 build id, u64 module key, u64
  // artifact size, then the next bytes of that artifact.
  aotChunk = 7,
  // The same for an artifact that skips bounds checks. A player older than
  // it ignores these and runs the checked artifact.
  aotChunkHardwareBounds = 8,
};

void putU32(std::vector<uint8_t>& out, uint32_t value)
{
  out.push_back((uint8_t)value);
  out.push_back((uint8_t)(value >> 8));
  out.push_back((uint8_t)(value >> 16));
  out.push_back((uint8_t)(value >> 24));
}

uint32_t getU32(const uint8_t* bytes)
{
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
         ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

void putU64(std::vector<uint8_t>& out, uint64_t value)
{
  for (int shift = 0; shift < 64; shift += 8)
  {
    out.push_back((uint8_t)(value >> shift));
  }
}

uint64_t getU64(const uint8_t* bytes)
{
  uint64_t value = 0;
  for (int i = 7; i >= 0; i--)
  {
    value = (value << 8) | bytes[i];
  }
  return value;
}

std::vector<uint8_t> encodeMessage(
    MessageType type,
    const uint8_t* payload,
    size_t size)
{
  std::vector<uint8_t> out;
  out.reserve(kHeaderSize + size);
  out.insert(out.end(), kMagic, kMagic + 4);
  out.push_back((uint8_t)kProtocolVersion);
  out.push_back((uint8_t)(kProtocolVersion >> 8));
  out.push_back((uint8_t)type);
  out.push_back((uint8_t)((uint16_t)type >> 8));
  putU32(out, (uint32_t)size);
  out.insert(out.end(), payload, payload + size);
  return out;
}

std::vector<uint8_t> encodeText(MessageType type, const std::string& text)
{
  return encodeMessage(type, (const uint8_t*)text.data(), text.size());
}

// The AOT target rides in hello after a nul, so the host knows it before it
// serves the device anything.
std::vector<uint8_t> encodeHello(
    const std::string& identity,
    const std::string& aotTarget)
{
  std::string text = identity;
  if (!aotTarget.empty())
  {
    text.push_back('\0');
    text += aotTarget;
  }
  return encodeText(MessageType::hello, text);
}

// Pops one message off the front of `buffer`. False means "need more bytes",
// unless `desync` came back true, which means the peer is not speaking our
// protocol and the connection should go.
bool popMessage(
    std::vector<uint8_t>& buffer,
    MessageType& type,
    std::vector<uint8_t>& payload,
    bool& desync)
{
  desync = false;
  if (buffer.size() < kHeaderSize)
  {
    return false;
  }
  if (memcmp(buffer.data(), kMagic, 4) != 0)
  {
    desync = true;
    return false;
  }
  uint16_t version = (uint16_t)buffer[4] | ((uint16_t)buffer[5] << 8);
  if (version != kProtocolVersion)
  {
    desync = true;
    return false;
  }
  uint32_t size = getU32(&buffer[8]);
  if (size > kMaxMessage)
  {
    desync = true;
    return false;
  }
  if (buffer.size() < kHeaderSize + size)
  {
    return false;
  }
  type = (MessageType)((uint16_t)buffer[6] | ((uint16_t)buffer[7] << 8));
  payload.assign(
      buffer.begin() + kHeaderSize,
      buffer.begin() + kHeaderSize + size);
  buffer.erase(buffer.begin(), buffer.begin() + kHeaderSize + size);
  return true;
}

// Trailing fields are optional both ways: a player older than a field stops
// reading before it, and a host older than one sends nothing there, which
// reads as empty.
std::vector<uint8_t> encodeBuildBegin(
    uint32_t buildId,
    uint64_t totalSize,
    const std::string& artboard,
    const std::string& cursorProperty,
    const std::vector<uint64_t>& moduleKeys,
    bool unmetered)
{
  std::vector<uint8_t> payload;
  putU32(payload, buildId);
  putU64(payload, totalSize);
  putU32(payload, (uint32_t)artboard.size());
  payload.insert(payload.end(), artboard.begin(), artboard.end());
  putU32(payload, (uint32_t)cursorProperty.size());
  payload.insert(payload.end(), cursorProperty.begin(), cursorProperty.end());
  putU32(payload, (uint32_t)moduleKeys.size());
  for (uint64_t key : moduleKeys)
  {
    putU64(payload, key);
  }
  payload.push_back(unmetered ? 1 : 0);
  return encodeMessage(MessageType::buildBegin, payload.data(), payload.size());
}

std::vector<uint8_t> encodeBuildChunk(
    uint32_t buildId,
    const uint8_t* bytes,
    size_t size)
{
  std::vector<uint8_t> payload;
  payload.reserve(4 + size);
  putU32(payload, buildId);
  payload.insert(payload.end(), bytes, bytes + size);
  return encodeMessage(MessageType::buildChunk, payload.data(), payload.size());
}

std::vector<uint8_t> encodeBuildEnd(uint32_t buildId)
{
  std::vector<uint8_t> payload;
  putU32(payload, buildId);
  return encodeMessage(MessageType::buildEnd, payload.data(), payload.size());
}

std::vector<uint8_t> encodeAotChunk(
    uint32_t buildId,
    const rive::cli::LiveArtifact& artifact,
    size_t offset,
    size_t size)
{
  std::vector<uint8_t> payload;
  payload.reserve(20 + size);
  putU32(payload, buildId);
  putU64(payload, artifact.moduleKey);
  putU64(payload, artifact.bytes.size());
  payload.insert(
      payload.end(),
      artifact.bytes.begin() + offset,
      artifact.bytes.begin() + offset + size);
  return encodeMessage(
      artifact.hardwareBounds ? MessageType::aotChunkHardwareBounds
                              : MessageType::aotChunk,
      payload.data(),
      payload.size());
}

// The host sends an artifact once, so a build replaced before the app took
// it hands its artifacts on.
void supersede(
    std::shared_ptr<const rive::cli::LiveBuild>& latest,
    std::shared_ptr<rive::cli::LiveBuild> build)
{
  if (latest != nullptr)
  {
    build->artifacts.insert(
        build->artifacts.begin(),
        latest->artifacts.begin(),
        latest->artifacts.end());
  }
  latest = std::move(build);
}

// Reassembles one build across begin/chunk/end. A begin for a newer build
// discards whatever was in flight: the newest build is the only one worth
// finishing.
struct BuildAssembly
{
  uint32_t id = 0;
  uint64_t total = 0;
  bool active = false;
  std::string artboard;
  std::string cursorProperty;
  bool unmetered = false;
  std::vector<uint8_t> riv;
  std::vector<rive::cli::LiveArtifact> artifacts;
  std::vector<uint64_t> moduleKeys;
  // Size the host declared for the last artifact in artifacts, and whether
  // a bad chunk spoiled it.
  uint64_t artifactTotal = 0;
  bool artifactBroken = false;

  // Feeds one host message, returning the build it completes.
  std::shared_ptr<rive::cli::LiveBuild> feed(
      MessageType type,
      const std::vector<uint8_t>& payload)
  {
    switch (type)
    {
      case MessageType::buildBegin:
        begin(payload);
        break;
      case MessageType::aotChunk:
        artifactChunk(payload, false);
        break;
      case MessageType::aotChunkHardwareBounds:
        artifactChunk(payload, true);
        break;
      case MessageType::buildChunk:
        chunk(payload);
        break;
      case MessageType::buildEnd:
        return end(payload);
      default:
        break;
    }
    return nullptr;
  }

  void begin(const std::vector<uint8_t>& payload)
  {
    active = false;
    artifacts.clear();
    artifactBroken = false;
    if (payload.size() < 16)
    {
      return;
    }
    uint32_t nameSize = getU32(&payload[12]);
    if (payload.size() < 16 + nameSize)
    {
      return;
    }
    id = getU32(payload.data());
    total = getU64(&payload[4]);
    artboard.assign(payload.begin() + 16, payload.begin() + 16 + nameSize);
    // Optional trailing field; a host older than it sends nothing
    // here. Lengths are checked by subtraction so a forged size cannot
    // wrap on a 32-bit player, and a field that is present but cut
    // short is a malformed begin, not an empty field.
    cursorProperty.clear();
    moduleKeys.clear();
    unmetered = false;
    size_t cursorAt = 16 + nameSize;
    size_t remaining = payload.size() - cursorAt;
    if (remaining > 0)
    {
      if (remaining < 4)
      {
        return;
      }
      uint32_t cursorSize = getU32(&payload[cursorAt]);
      if (remaining - 4 < cursorSize)
      {
        return;
      }
      cursorProperty.assign(
          payload.begin() + cursorAt + 4,
          payload.begin() + cursorAt + 4 + cursorSize);
      size_t keysAt = cursorAt + 4 + cursorSize;
      remaining = payload.size() - keysAt;
      if (remaining > 0)
      {
        if (remaining < 4 || (remaining - 4) / 8 < getU32(&payload[keysAt]))
        {
          return;
        }
        uint32_t count = getU32(&payload[keysAt]);
        for (uint32_t i = 0; i < count; i++)
        {
          moduleKeys.push_back(getU64(&payload[keysAt + 4 + i * 8]));
        }
        size_t flagsAt = keysAt + 4 + (size_t)count * 8;
        unmetered = flagsAt < payload.size() && payload[flagsAt] != 0;
      }
    }
    riv.clear();
    riv.reserve((size_t)total);
    active = true;
  }

  // A short or spoiled artifact is dropped; the scene boots without it
  // rather than on a truncated one.
  void closeArtifact()
  {
    if (!artifacts.empty() &&
        (artifactBroken || artifacts.back().bytes.size() != artifactTotal))
    {
      artifacts.pop_back();
    }
    artifactBroken = false;
  }

  // Artifacts stream one after another, so a new key starts the next.
  void artifactChunk(const std::vector<uint8_t>& payload, bool hardwareBounds)
  {
    if (!active || payload.size() < 20 || getU32(payload.data()) != id)
    {
      return;
    }
    uint64_t key = getU64(&payload[4]);
    uint64_t total = getU64(&payload[12]);
    if (artifacts.empty() || artifacts.back().moduleKey != key ||
        artifacts.back().hardwareBounds != hardwareBounds)
    {
      closeArtifact();
      artifacts.push_back({"", key, {}, hardwareBounds});
      artifactTotal = total;
    }
    std::vector<uint8_t>& bytes = artifacts.back().bytes;
    if (artifactBroken || total != artifactTotal ||
        bytes.size() + payload.size() - 20 > total)
    {
      artifactBroken = true;
      return;
    }
    bytes.insert(bytes.end(), payload.begin() + 20, payload.end());
  }

  void chunk(const std::vector<uint8_t>& payload)
  {
    if (!active || payload.size() < 4 || getU32(payload.data()) != id)
    {
      return;
    }
    if (riv.size() + payload.size() - 4 > total)
    {
      active = false; // sender and receiver disagree; wait for a begin
      return;
    }
    riv.insert(riv.end(), payload.begin() + 4, payload.end());
  }

  // Returns the finished build, or null when this end is not ours.
  std::shared_ptr<rive::cli::LiveBuild> end(const std::vector<uint8_t>& payload)
  {
    if (!active || payload.size() < 4 || getU32(payload.data()) != id ||
        riv.size() != total)
    {
      active = false;
      return nullptr;
    }
    active = false;
    auto build = std::make_shared<rive::cli::LiveBuild>();
    build->artboard = artboard;
    build->cursorProperty = cursorProperty;
    build->unmetered = unmetered;
    build->riv = std::move(riv);
    riv.clear();
    closeArtifact();
    build->artifacts = std::move(artifacts);
    artifacts.clear();
    build->moduleKeys = std::move(moduleKeys);
    moduleKeys.clear();
    return build;
  }
};

std::vector<uint8_t> encodeLog(
    rive::cli::LinkSeverity severity,
    const std::string& text)
{
  std::vector<uint8_t> payload;
  payload.reserve(1 + text.size());
  payload.push_back((uint8_t)severity);
  payload.insert(payload.end(), text.begin(), text.end());
  return encodeMessage(MessageType::log, payload.data(), payload.size());
}

bool decodeLog(const std::vector<uint8_t>& payload, rive::cli::LinkLog& out)
{
  if (payload.empty())
  {
    return false;
  }
  out.severity = (rive::cli::LinkSeverity)payload[0];
  out.text.assign(payload.begin() + 1, payload.end());
  return true;
}
} // namespace

#ifndef __EMSCRIPTEN__
namespace
{

// One peer's buffers. The same struct serves the server's clients and the
// client's single connection.
struct Connection
{
  SocketHandle fd = kInvalidSocket;
  std::vector<uint8_t> in;  // raw socket bytes
  std::vector<uint8_t> app; // protocol bytes, unwrapped
  std::vector<uint8_t> out; // pending writes
  size_t sent = 0;          // bytes of `out` already written
  bool isWebSocket = false;
  bool framingKnown = false;
  bool wsHandshakeDone = false;
  std::vector<uint8_t> wsMessage; // reassembly across continuation frames
  std::string identity;
  std::string aotTarget;
  bool greeted = false;
  // Artifacts whose build reached this peer whole, never sent again, by
  // module key and whether they skip bounds checks.
  std::vector<std::pair<uint64_t, bool>> sentArtifacts;
  // Source of the last build that reached this peer whole.
  uint64_t heldSource = 0;

  // Outbound build stream. The bytes stay shared with every other
  // connection; only the cursor is per peer.
  std::shared_ptr<const rive::cli::LiveBuild> stream;
  uint32_t streamId = 0;
  // Newest build weighed for this peer; a begun stream keeps its streamId.
  uint32_t consideredId = 0;
  size_t streamOffset = 0;
  bool streamBegun = false;
  size_t artifactIndex = 0;
  size_t artifactOffset = 0;

  size_t queuedBytes() const { return out.size() - sent; }

  // Nothing may be queued before this: a WebSocket peer must get its 101
  // before any framed payload.
  bool framingResolved() const
  {
    return framingKnown && (!isWebSocket || wsHandshakeDone);
  }

  void queue(const std::vector<uint8_t>& message)
  {
    if (isWebSocket)
    {
      rive::cli::ws::encodeFrame(
          rive::cli::ws::kOpcodeBinary,
          message.data(),
          message.size(),
          out);
    }
    else
    {
      out.insert(out.end(), message.begin(), message.end());
    }
  }

  // Drops the written prefix once it grows past a chunk, so a long-lived
  // connection does not keep every byte it ever sent.
  void compactOut()
  {
    if (sent > 0 && sent == out.size())
    {
      out.clear();
      sent = 0;
    }
    else if (sent > 64 * 1024)
    {
      out.erase(out.begin(), out.begin() + sent);
      sent = 0;
    }
  }
};

// True until the peer closes or errors. Reads whatever is available into
// conn.in.
bool readSocket(Connection& conn)
{
  uint8_t chunk[16 * 1024];
  for (;;)
  {
    auto received = ::recv(conn.fd, (char*)chunk, sizeof(chunk), 0);
    if (received > 0)
    {
      conn.in.insert(conn.in.end(), chunk, chunk + received);
      continue;
    }
    if (received == 0)
    {
      return false; // orderly shutdown
    }
    return wouldBlock();
  }
}

bool writeSocket(Connection& conn)
{
  while (conn.sent < conn.out.size())
  {
    auto written = ::send(
        conn.fd,
        (const char*)conn.out.data() + conn.sent,
        conn.out.size() - conn.sent,
        kSendFlags);
    if (written > 0)
    {
      conn.sent += (size_t)written;
      continue;
    }
    return wouldBlock();
  }
  conn.compactOut();
  return true;
}

// Moves socket bytes into conn.app, deciding raw-vs-WebSocket on the first
// bytes and answering the upgrade when it is one. False tears the peer down.
bool unwrap(Connection& conn, bool serverSide)
{
  if (!conn.framingKnown)
  {
    if (conn.in.size() < 4)
    {
      return true;
    }
    conn.isWebSocket = serverSide && memcmp(conn.in.data(), "GET ", 4) == 0;
    conn.framingKnown = true;
  }

  if (conn.isWebSocket && !conn.wsHandshakeDone)
  {
    size_t consumed = 0;
    std::string response;
    auto state = rive::cli::ws::readHandshake(conn.in, consumed, response);
    if (state == rive::cli::ws::HandshakeState::incomplete)
    {
      return true;
    }
    if (state == rive::cli::ws::HandshakeState::invalid)
    {
      return false;
    }
    conn.in.erase(conn.in.begin(), conn.in.begin() + consumed);
    conn.out.insert(conn.out.end(), response.begin(), response.end());
    conn.wsHandshakeDone = true;
  }

  if (!conn.isWebSocket)
  {
    conn.app.insert(conn.app.end(), conn.in.begin(), conn.in.end());
    conn.in.clear();
    return true;
  }

  for (;;)
  {
    size_t consumed = 0;
    rive::cli::ws::Frame frame;
    bool invalid = false;
    if (!rive::cli::ws::decodeFrame(conn.in, consumed, frame, invalid))
    {
      return !invalid;
    }
    conn.in.erase(conn.in.begin(), conn.in.begin() + consumed);
    if (frame.opcode == rive::cli::ws::kOpcodeClose)
    {
      return false;
    }
    if (frame.opcode == rive::cli::ws::kOpcodePing)
    {
      rive::cli::ws::encodeFrame(
          rive::cli::ws::kOpcodePong,
          frame.payload.data(),
          frame.payload.size(),
          conn.out);
      continue;
    }
    if (frame.opcode == rive::cli::ws::kOpcodeBinary ||
        frame.opcode == rive::cli::ws::kOpcodeContinuation)
    {
      conn.wsMessage.insert(
          conn.wsMessage.end(),
          frame.payload.begin(),
          frame.payload.end());
      if (frame.fin)
      {
        conn.app.insert(
            conn.app.end(),
            conn.wsMessage.begin(),
            conn.wsMessage.end());
        conn.wsMessage.clear();
      }
    }
  }
}
} // namespace
#endif // !__EMSCRIPTEN__

namespace rive::cli
{

// ===========================================================================
// Server
// ===========================================================================
#ifndef __EMSCRIPTEN__
struct LiveLinkServer::Impl
{
  WinsockScope winsock;
  uint16_t port = 0;
  SocketHandle listenFd = kInvalidSocket;
  std::atomic<bool> running{false};
  std::atomic<size_t> clients{0};
  std::thread thread;

  std::mutex mutex;
  // The newest build, shared by every connection streaming it. A late
  // joiner and a live push are the same code path.
  std::shared_ptr<const LiveBuild> latest;
  uint32_t latestId = 0;
  std::vector<LinkLog> logs;
  std::vector<std::string> targets;

  static bool contains(
      const std::vector<std::string>& list,
      const std::string& value)
  {
    return std::find(list.begin(), list.end(), value) != list.end();
  }

  // A gated build waits for hello, which says whether the peer loads AOT.
  static bool serves(const LiveBuild& build, const Connection& conn)
  {
    return !build.aotGated ||
           (conn.greeted && (conn.aotTarget.empty() ||
                             contains(build.aotTargets, conn.aotTarget)));
  }

  static bool sendsArtifact(
      const LiveArtifact& artifact,
      const Connection& conn)
  {
    return artifact.target == conn.aotTarget &&
           std::find(
               conn.sentArtifacts.begin(),
               conn.sentArtifacts.end(),
               std::make_pair(artifact.moduleKey, artifact.hardwareBounds)) ==
               conn.sentArtifacts.end();
  }

  // Cuts as many chunks as the peer's queue has room for. Called every
  // pass, so a fast peer finishes in one and a slow one trickles.
  static void pumpStream(Connection& conn)
  {
    while (conn.stream != nullptr && conn.queuedBytes() < kSendHighWater)
    {
      if (!conn.streamBegun)
      {
        conn.queue(encodeBuildBegin(
            conn.streamId,
            conn.stream->riv.size(),
            conn.stream->artboard,
            conn.stream->cursorProperty,
            conn.stream->moduleKeys,
            conn.stream->unmetered));
        conn.streamBegun = true;
        continue;
      }
      const std::vector<LiveArtifact>& artifacts = conn.stream->artifacts;
      if (conn.artifactIndex < artifacts.size())
      {
        const LiveArtifact& artifact = artifacts[conn.artifactIndex];
        size_t left = artifact.bytes.size() - conn.artifactOffset;
        if (left == 0 || !sendsArtifact(artifact, conn))
        {
          conn.artifactIndex++;
          conn.artifactOffset = 0;
          continue;
        }
        size_t size = left < kChunkSize ? left : kChunkSize;
        conn.queue(
            encodeAotChunk(conn.streamId, artifact, conn.artifactOffset, size));
        conn.artifactOffset += size;
        continue;
      }
      size_t remaining = conn.stream->riv.size() - conn.streamOffset;
      if (remaining == 0)
      {
        conn.queue(encodeBuildEnd(conn.streamId));
        // Only a whole build lands on the device; an abandoned one
        // takes its artifacts with it.
        for (const LiveArtifact& artifact : artifacts)
        {
          if (sendsArtifact(artifact, conn))
          {
            conn.sentArtifacts.emplace_back(
                artifact.moduleKey,
                artifact.hardwareBounds);
          }
        }
        // The device drops artifacts of modules this build left out.
        const std::vector<uint64_t>& keys = conn.stream->moduleKeys;
        if (!keys.empty())
        {
          conn.sentArtifacts.erase(
              std::remove_if(
                  conn.sentArtifacts.begin(),
                  conn.sentArtifacts.end(),
                  [&](const std::pair<uint64_t, bool>& sent) {
                    return std::find(keys.begin(), keys.end(), sent.first) ==
                           keys.end();
                  }),
              conn.sentArtifacts.end());
        }
        conn.heldSource = conn.stream->source;
        conn.stream = nullptr;
        conn.streamOffset = 0;
        conn.streamBegun = false;
        return;
      }
      size_t size = remaining < kChunkSize ? remaining : kChunkSize;
      conn.queue(encodeBuildChunk(
          conn.streamId,
          conn.stream->riv.data() + conn.streamOffset,
          size));
      conn.streamOffset += size;
    }
  }

  void run()
  {
    std::vector<Connection> connections;
    while (running)
    {
      std::vector<pollfd> fds;
      fds.push_back({listenFd, POLLIN, 0});
      for (Connection& conn : connections)
      {
        short events = POLLIN;
        if (conn.sent < conn.out.size())
        {
          events |= POLLOUT;
        }
        fds.push_back({conn.fd, events, 0});
      }

      // No wakeup pipe: the timeout is short enough that a build lands
      // well inside one frame of the device's own loop.
      pollSockets(fds.data(), fds.size(), 10);

      // Anything accepted below lands past this, with no poll result.
      size_t polled = fds.size() - 1;

      if (fds[0].revents & POLLIN)
      {
        for (;;)
        {
          SocketHandle fd = ::accept(listenFd, nullptr, nullptr);
          if (fd == kInvalidSocket)
          {
            break;
          }
          setNonBlocking(fd);
          closeOnExec(fd);
          disableNagle(fd);
          suppressSigPipe(fd);
          Connection conn;
          conn.fd = fd;
          connections.push_back(std::move(conn));
        }
      }

      std::shared_ptr<const LiveBuild> newest;
      uint32_t newestId;
      {
        std::lock_guard<std::mutex> lock(mutex);
        newest = latest;
        newestId = latestId;
      }

      for (size_t i = 0; i < connections.size();)
      {
        Connection& conn = connections[i];
        bool alive = true;
        short revents = i < polled ? fds[i + 1].revents : 0;
        if (revents & (POLLERR | POLLHUP | POLLNVAL))
        {
          alive = false;
        }
        if (alive && (revents & POLLIN))
        {
          alive = readSocket(conn) && unwrap(conn, true);
        }
        if (alive)
        {
          for (;;)
          {
            MessageType type;
            std::vector<uint8_t> payload;
            bool desync = false;
            if (!popMessage(conn.app, type, payload, desync))
            {
              alive = !desync;
              break;
            }
            if (type == MessageType::hello)
            {
              auto nul = std::find(payload.begin(), payload.end(), '\0');
              conn.identity.assign(payload.begin(), nul);
              // Any other target only earns a peer republishes.
              std::string target(
                  nul == payload.end() ? nul : nul + 1,
                  payload.end());
              if (rive::isAotTarget(target))
              {
                conn.aotTarget = target;
              }
              conn.greeted = true;
              std::lock_guard<std::mutex> lock(mutex);
              logs.push_back(
                  {LinkSeverity::system, conn.identity, "connected"});
            }
            else if (type == MessageType::log)
            {
              LinkLog entry;
              if (decodeLog(payload, entry))
              {
                entry.device = conn.identity;
                std::lock_guard<std::mutex> lock(mutex);
                logs.push_back(std::move(entry));
              }
            }
          }
        }
        if (alive && conn.framingResolved())
        {
          if (newest != nullptr && conn.consideredId != newestId &&
              serves(*newest, conn))
          {
            conn.consideredId = newestId;
            // Republished for another peer's target only. The
            // peer drops chunks under any id but the begin's.
            bool held = newest->source != 0 &&
                        (newest->source == conn.heldSource ||
                         (conn.stream != nullptr && conn.streamBegun &&
                          conn.stream->source == newest->source));
            // A build landing mid-stream abandons the old one;
            // the peer drops its partial when the new begin
            // arrives.
            if (!held)
            {
              conn.stream = newest;
              conn.streamId = newestId;
              conn.streamOffset = 0;
              conn.streamBegun = false;
              conn.artifactIndex = 0;
              conn.artifactOffset = 0;
            }
          }
          pumpStream(conn);
        }
        if (alive)
        {
          alive = writeSocket(conn);
        }
        if (!alive)
        {
          if (!conn.identity.empty())
          {
            std::lock_guard<std::mutex> lock(mutex);
            logs.push_back(
                {LinkSeverity::system, conn.identity, "disconnected"});
          }
          closeSocket(conn.fd);
          connections.erase(connections.begin() + i);
          continue;
        }
        i++;
      }
      clients = connections.size();
      std::vector<std::string> connectedTargets;
      for (const Connection& conn : connections)
      {
        if (!conn.aotTarget.empty() &&
            !contains(connectedTargets, conn.aotTarget))
        {
          connectedTargets.push_back(conn.aotTarget);
        }
      }
      std::lock_guard<std::mutex> lock(mutex);
      targets = std::move(connectedTargets);
    }

    for (Connection& conn : connections)
    {
      closeSocket(conn.fd);
    }
  }
};

LiveLinkServer::LiveLinkServer(uint16_t port, bool network)
    : m_impl(std::make_unique<Impl>())
{
  m_impl->port = port;
  m_impl->listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (m_impl->listenFd == kInvalidSocket)
  {
    return;
  }
  reuseListenPort(m_impl->listenFd);

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(network ? INADDR_ANY : INADDR_LOOPBACK);
  address.sin_port = htons(port);
  if (::bind(m_impl->listenFd, (sockaddr*)&address, sizeof(address)) != 0 ||
      ::listen(m_impl->listenFd, 8) != 0)
  {
    closeSocket(m_impl->listenFd);
    m_impl->listenFd = kInvalidSocket;
    return;
  }
  // Port 0 asks the OS for a free one, which callers read back from port().
  sockaddr_in bound{};
  socklen_t boundLength = sizeof(bound);
  if (::getsockname(m_impl->listenFd, (sockaddr*)&bound, &boundLength) == 0)
  {
    m_impl->port = ntohs(bound.sin_port);
  }
  setNonBlocking(m_impl->listenFd);
  closeOnExec(m_impl->listenFd);
  m_impl->running = true;
  m_impl->thread = std::thread([this]() { m_impl->run(); });
}

LiveLinkServer::~LiveLinkServer()
{
  m_impl->running = false;
  if (m_impl->thread.joinable())
  {
    m_impl->thread.join();
  }
  if (m_impl->listenFd != kInvalidSocket)
  {
    closeSocket(m_impl->listenFd);
  }
}

bool LiveLinkServer::listening() const
{
  return m_impl->listenFd != kInvalidSocket;
}

uint16_t LiveLinkServer::port() const { return m_impl->port; }

void LiveLinkServer::publish(
    const std::string& artboard,
    Span<const uint8_t> riv,
    const std::string& cursorProperty,
    bool unmetered)
{
  auto build = std::make_shared<LiveBuild>();
  build->artboard = artboard;
  build->cursorProperty = cursorProperty;
  build->unmetered = unmetered;
  build->riv.assign(riv.begin(), riv.end());
  publish(std::move(build));
}

void LiveLinkServer::publish(std::shared_ptr<const LiveBuild> build)
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  m_impl->latest = std::move(build);
  m_impl->latestId++;
}

std::vector<LinkLog> LiveLinkServer::takeLogs()
{
  std::vector<LinkLog> out;
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  out.swap(m_impl->logs);
  return out;
}

std::vector<std::string> LiveLinkServer::aotTargets() const
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  return m_impl->targets;
}

size_t LiveLinkServer::clientCount() const { return m_impl->clients; }

#else // __EMSCRIPTEN__

// A browser page bakes nothing, so there is no server to run there.
struct LiveLinkServer::Impl
{
  uint16_t port = 0;
};

LiveLinkServer::LiveLinkServer(uint16_t port, bool)
    : m_impl(std::make_unique<Impl>())
{
  m_impl->port = port;
}
LiveLinkServer::~LiveLinkServer() = default;
bool LiveLinkServer::listening() const { return false; }
uint16_t LiveLinkServer::port() const { return m_impl->port; }
void LiveLinkServer::publish(
    const std::string&,
    Span<const uint8_t>,
    const std::string&,
    bool)
{}
void LiveLinkServer::publish(std::shared_ptr<const LiveBuild>) {}
std::vector<LinkLog> LiveLinkServer::takeLogs() { return {}; }
std::vector<std::string> LiveLinkServer::aotTargets() const { return {}; }
size_t LiveLinkServer::clientCount() const { return 0; }

#endif // __EMSCRIPTEN__

// ===========================================================================
// Client
// ===========================================================================
#ifndef __EMSCRIPTEN__
struct LiveLinkClient::Impl
{
  WinsockScope winsock;
  std::string host;
  uint16_t port = 0;
  std::string identity;
  std::string aotTarget;
  std::atomic<bool> running{false};
  std::atomic<bool> connected{false};
  std::thread thread;

  std::mutex mutex;
  std::shared_ptr<const LiveBuild> latest;
  std::vector<std::vector<uint8_t>> outbound;

  SocketHandle dial()
  {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    std::string service = std::to_string(port);
    if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &results) != 0)
    {
      return kInvalidSocket;
    }
    SocketHandle fd = kInvalidSocket;
    for (addrinfo* it = results; it != nullptr; it = it->ai_next)
    {
      fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
      if (fd == kInvalidSocket)
      {
        continue;
      }
      setNonBlocking(fd);
      closeOnExec(fd);
      if (::connect(fd, it->ai_addr, (int)it->ai_addrlen) == 0)
      {
        break;
      }
      if (connectPending())
      {
        // Bounded wait: an unreachable host must not stall the retry
        // loop for the OS connect timeout.
        pollfd entry{fd, POLLOUT, 0};
        if (pollSockets(&entry, 1, 2000) > 0)
        {
          int error = 0;
          socklen_t length = sizeof(error);
          ::getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&error, &length);
          if (error == 0)
          {
            break;
          }
        }
      }
      closeSocket(fd);
      fd = kInvalidSocket;
    }
    ::freeaddrinfo(results);
    if (fd != kInvalidSocket)
    {
      disableNagle(fd);
      suppressSigPipe(fd);
    }
    return fd;
  }

  void run()
  {
    while (running)
    {
      SocketHandle fd = dial();
      if (fd == kInvalidSocket)
      {
        for (int i = 0; i < 10 && running; i++)
        {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        continue;
      }

      Connection conn;
      conn.fd = fd;
      conn.framingKnown = true; // devices always speak raw framing
      conn.queue(encodeHello(identity, aotTarget));
      connected = true;
      BuildAssembly assembly;

      while (running)
      {
        {
          std::lock_guard<std::mutex> lock(mutex);
          for (const std::vector<uint8_t>& message : outbound)
          {
            conn.queue(message);
          }
          outbound.clear();
        }

        short events = POLLIN;
        if (conn.sent < conn.out.size())
        {
          events |= POLLOUT;
        }
        pollfd entry{conn.fd, events, 0};
        pollSockets(&entry, 1, 10);

        bool alive = (entry.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0;
        if (alive && (entry.revents & POLLIN))
        {
          alive = readSocket(conn) && unwrap(conn, false);
        }
        while (alive)
        {
          MessageType type;
          std::vector<uint8_t> payload;
          bool desync = false;
          if (!popMessage(conn.app, type, payload, desync))
          {
            alive = !desync;
            break;
          }
          if (auto build = assembly.feed(type, payload))
          {
            std::lock_guard<std::mutex> lock(mutex);
            supersede(latest, std::move(build));
          }
        }
        if (alive)
        {
          alive = writeSocket(conn);
        }
        if (!alive)
        {
          break;
        }
      }

      connected = false;
      closeSocket(conn.fd);
    }
  }
};

LiveLinkClient::LiveLinkClient(
    std::string host,
    uint16_t port,
    std::string identity,
    std::string aotTarget)
    : m_impl(std::make_unique<Impl>())
{
  m_impl->host = std::move(host);
  m_impl->port = port;
  m_impl->identity = std::move(identity);
  m_impl->aotTarget = std::move(aotTarget);
  m_impl->running = true;
  m_impl->thread = std::thread([this]() { m_impl->run(); });
}

LiveLinkClient::~LiveLinkClient()
{
  m_impl->running = false;
  if (m_impl->thread.joinable())
  {
    m_impl->thread.join();
  }
}

std::shared_ptr<const LiveBuild> LiveLinkClient::takeBuild()
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  return std::move(m_impl->latest);
}

void LiveLinkClient::sendLog(LinkSeverity severity, const std::string& text)
{
  std::lock_guard<std::mutex> lock(m_impl->mutex);
  m_impl->outbound.push_back(encodeLog(severity, text));
}

bool LiveLinkClient::connected() const { return m_impl->connected; }

#else // __EMSCRIPTEN__

// The browser has no TCP, so the same protocol rides a WebSocket. The server
// sniffs the upgrade and speaks it back.
struct LiveLinkClient::Impl
{
  std::string url;
  std::string identity;
  std::string aotTarget;
  EMSCRIPTEN_WEBSOCKET_T socket = 0;
  bool open = false;
  std::vector<uint8_t> app;
  BuildAssembly assembly;
  std::shared_ptr<const LiveBuild> latest;

  void connect()
  {
    EmscriptenWebSocketCreateAttributes attributes = {
        url.c_str(),
        nullptr,
        EM_TRUE};
    socket = emscripten_websocket_new(&attributes);
    if (socket <= 0)
    {
      return;
    }
    emscripten_websocket_set_onopen_callback(socket, this, onOpen);
    emscripten_websocket_set_onmessage_callback(socket, this, onMessage);
    emscripten_websocket_set_onclose_callback(socket, this, onClose);
    emscripten_websocket_set_onerror_callback(socket, this, onError);
  }

  void send(const std::vector<uint8_t>& message)
  {
    if (open)
    {
      emscripten_websocket_send_binary(
          socket,
          (void*)message.data(),
          (uint32_t)message.size());
    }
  }

  static EM_BOOL onOpen(int, const EmscriptenWebSocketOpenEvent*, void* user)
  {
    auto* impl = (Impl*)user;
    impl->open = true;
    impl->send(encodeHello(impl->identity, impl->aotTarget));
    return EM_TRUE;
  }

  static EM_BOOL onMessage(
      int,
      const EmscriptenWebSocketMessageEvent* event,
      void* user)
  {
    auto* impl = (Impl*)user;
    if (event->isText)
    {
      return EM_TRUE;
    }
    impl->app.insert(
        impl->app.end(),
        event->data,
        event->data + event->numBytes);
    for (;;)
    {
      MessageType type;
      std::vector<uint8_t> payload;
      bool desync = false;
      if (!popMessage(impl->app, type, payload, desync))
      {
        if (desync)
        {
          impl->app.clear();
        }
        break;
      }
      if (auto build = impl->assembly.feed(type, payload))
      {
        supersede(impl->latest, std::move(build));
      }
    }
    return EM_TRUE;
  }

  static void reconnect(void* user) { ((Impl*)user)->connect(); }

  static EM_BOOL onClose(int, const EmscriptenWebSocketCloseEvent*, void* user)
  {
    auto* impl = (Impl*)user;
    impl->open = false;
    impl->app.clear();
    emscripten_set_timeout(reconnect, 1000, impl);
    return EM_TRUE;
  }

  static EM_BOOL onError(int, const EmscriptenWebSocketErrorEvent*, void* user)
  {
    ((Impl*)user)->open = false;
    return EM_TRUE;
  }
};

LiveLinkClient::LiveLinkClient(
    std::string host,
    uint16_t port,
    std::string identity,
    std::string aotTarget)
    : m_impl(std::make_unique<Impl>())
{
  m_impl->url = "ws://" + host + ":" + std::to_string(port) + "/";
  m_impl->identity = std::move(identity);
  m_impl->aotTarget = std::move(aotTarget);
  m_impl->connect();
}

LiveLinkClient::~LiveLinkClient()
{
  if (m_impl->socket > 0)
  {
    emscripten_websocket_close(m_impl->socket, 1000, "shutdown");
    emscripten_websocket_delete(m_impl->socket);
  }
}

std::shared_ptr<const LiveBuild> LiveLinkClient::takeBuild()
{
  return std::move(m_impl->latest);
}

void LiveLinkClient::sendLog(LinkSeverity severity, const std::string& text)
{
  m_impl->send(encodeLog(severity, text));
}

bool LiveLinkClient::connected() const { return m_impl->open; }

#endif // __EMSCRIPTEN__

} // namespace rive::cli
