#pragma once
#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive/wasm/wasm_processors.hpp"

#include <string>
#include <vector>

namespace rive
{
class File;
namespace cli
{
// The mix of what a file's audio processors render as its scene advances,
// with no audio device. Processors started while one lives render offline.
class AudioCapture
{
public:
  explicit AudioCapture(const ProcessorFormat& format);
  ~AudioCapture();

  // Mixes in the frames that elapsed seconds last, carrying the fraction,
  // and moves the scripts' audio clock past them.
  void pull(File& file, float elapsed);

  uint64_t frames() const { return m_mix.size() / m_format.channels; }
  // Whether any processor was running for a pull.
  bool heard() const { return m_heard; }
  // Whether frames were dropped for passing what a wav file holds.
  bool full() const { return m_full; }
  // The mix as a 32 bit float wav file.
  std::string wav() const;

private:
  ProcessorFormat m_format;
  // Interleaved.
  std::vector<float> m_mix;
  std::vector<float> m_block;
  double m_owed = 0.0;
  bool m_heard = false;
  bool m_full = false;
};
} // namespace cli
} // namespace rive
#endif
