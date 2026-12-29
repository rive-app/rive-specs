#ifndef _RIVE_CLI_LIVE_LINK_HPP_
#define _RIVE_CLI_LIVE_LINK_HPP_

#include "rive/span.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rive::cli
{
// Beside an app's riv, says the same as LiveBuild::unmetered for an app with
// no link.
constexpr const char* kDangerouslyFastMarker = "dangerously_fast";
// Beside an app's riv, lets its scripts fetch, as --allow-net does on the host.
constexpr const char* kAllowNetMarker = "allow_net";
// The Cloud engine, namespace and bundled file name for a standalone app.
constexpr const char* kCloudAsset = "rive_cloud";

// Default port for the dev link. Nothing registers it; it is just out of the
// way of the usual dev servers.
constexpr uint16_t kLiveLinkDefaultPort = 9640;

enum class LinkSeverity : uint8_t
{
  system = 0,
  console = 1,
  error = 2,
};

// A wasm module compiled ahead of time for one device target, named by the
// runtime's content hash of the module bytes.
struct LiveArtifact
{
  std::string target;
  uint64_t moduleKey = 0;
  std::vector<uint8_t> bytes;
  // Skips bounds checks, so it runs only over a hardware bounds reservation.
  bool hardwareBounds = false;
};

// A build pushed from the host baker to a device.
struct LiveBuild
{
  std::string artboard;
  // The project's cursor.property from rive.yaml, so a device shows the
  // scene's cursor requests too; empty when the project has none.
  std::string cursorProperty;
  // The project opted out of script time limits (dangerouslyFast), which
  // a device honors the same as the host.
  bool unmetered = false;
  std::vector<uint8_t> riv;
  // Sent ahead of the riv, each only to devices of its target, so the
  // scene boots straight onto them.
  std::vector<LiveArtifact> artifacts;
  // Every module the build loads, so a device keeps artifacts for these
  // alone; empty from a host older than it.
  std::vector<uint64_t> moduleKeys;
  // Host side: the build waits on AOT, and aotTargets are the targets it
  // was compiled for. A device of any other target gets it only once a
  // republish covers that target.
  bool aotGated = false;
  std::vector<std::string> aotTargets;
  // Host side: the build this was published from, when republishes of it
  // for another device's target need not reach peers that already hold it.
  uint64_t source = 0;
};

// A line a device sent back.
struct LinkLog
{
  LinkSeverity severity = LinkSeverity::system;
  std::string device;
  std::string text;
};

// Host side: accepts device connections and pushes every good build at them.
// A device that connects late gets the newest build immediately, so the order
// of "start serving" and "launch the app" never matters.
//
// Clients speak either the raw framing or WebSocket (sniffed from the first
// bytes), so a wasm player on the same port needs no second server.
class LiveLinkServer
{
public:
  // network=false: loopback only.
  explicit LiveLinkServer(uint16_t port, bool network = false);
  ~LiveLinkServer();

  bool listening() const;
  uint16_t port() const;

  void publish(
      const std::string& artboard,
      rive::Span<const uint8_t> riv,
      const std::string& cursorProperty = "",
      bool unmetered = false);
  void publish(std::shared_ptr<const LiveBuild> build);

  // Log lines received from devices since the last call.
  std::vector<LinkLog> takeLogs();

  // Distinct AOT targets of the connected devices that asked for them.
  std::vector<std::string> aotTargets() const;

  size_t clientCount() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

// Device side: connects to the host baker, retrying until it is there, and
// hands the newest build to the frame loop. Intermediate builds are dropped,
// same contract as the host's build mailbox.
class LiveLinkClient
{
public:
  // aotTarget names the wamrc target this device loads, empty when it
  // cannot load AOT.
  LiveLinkClient(
      std::string host,
      uint16_t port,
      std::string identity,
      std::string aotTarget = "");
  ~LiveLinkClient();

  std::shared_ptr<const LiveBuild> takeBuild();
  void sendLog(LinkSeverity severity, const std::string& text);
  bool connected() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

} // namespace rive::cli
#endif
