#ifndef _RIVE_CLI_LOG_SINK_HPP_
#define _RIVE_CLI_LOG_SINK_HPP_

#include <cstdint>
#include <string>

namespace rive::cli
{

// Where the scene's messages go. LogHub implements it on the host; the
// on-device player implements one that ships lines back over the live link.
class LogSink
{
public:
  virtual ~LogSink() = default;

  virtual void appendSystem(const std::string& message) = 0;
  virtual void appendConsole(
      const std::string& script,
      uint32_t line,
      const std::string& message,
      bool isError) = 0;
};

} // namespace rive::cli
#endif
