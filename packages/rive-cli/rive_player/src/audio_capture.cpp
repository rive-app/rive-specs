#ifdef WITH_RIVE_SCRIPTING_WASM
#include "rive_cli/player/audio_capture.hpp"

#include "rive/file.hpp"
#include "rive/wasm/wasm_scripting_vm.hpp"

#include <algorithm>

namespace rive::cli
{
namespace
{
constexpr uint32_t kWavHeaderBytes = 44;
// A wav counts its bytes in 32 bits, the header's past the first 8 included.
constexpr uint64_t kWavDataBytes = UINT32_MAX - (kWavHeaderBytes - 8);

template <typename T> void put(std::string& out, T value)
{
  out.append((const char*)&value, sizeof(value));
}
} // namespace

AudioCapture::AudioCapture(const ProcessorFormat& format) : m_format(format)
{
  WasmProcessors::setRenderOffline(true, format);
}

AudioCapture::~AudioCapture() { WasmProcessors::setRenderOffline(false); }

void AudioCapture::pull(File& file, float elapsed)
{
  m_owed += std::max(0.0, (double)elapsed) * m_format.sampleRate;
  uint64_t frames = (uint64_t)m_owed;
  m_owed -= (double)frames;
  uint64_t samples = frames * m_format.channels;
  if ((m_mix.size() + samples) * sizeof(float) > kWavDataBytes)
  {
    m_full = true;
    return;
  }
  uint64_t startFrame = this->frames();
  size_t at = m_mix.size();
  m_mix.resize(at + samples);
  m_block.resize(samples);
  for (auto& vm : file.wasmVMs())
  {
    WasmProcessors* processors = vm->processors();
    if (processors == nullptr)
    {
      continue;
    }
    for (auto& processor : processors->lanes())
    {
      // One started before the capture renders in another format.
      if (processor->state() != LaneState::running ||
          processor->format().channels != m_format.channels)
      {
        continue;
      }
      m_heard = true;
      processor->render(m_block.data(), (uint32_t)frames, startFrame);
      for (size_t i = 0; i < samples; i++)
      {
        m_mix[at + i] += m_block[i];
      }
    }
  }
  WasmProcessors::setOfflineFrame(this->frames());
}

std::string AudioCapture::wav() const
{
  uint32_t dataBytes = (uint32_t)(m_mix.size() * sizeof(float));
  uint16_t frameBytes = (uint16_t)(m_format.channels * sizeof(float));
  std::string out;
  out.reserve(kWavHeaderBytes + dataBytes);
  out += "RIFF";
  put<uint32_t>(out, kWavHeaderBytes - 8 + dataBytes);
  out += "WAVEfmt ";
  put<uint32_t>(out, 16);
  // IEEE float.
  put<uint16_t>(out, 3);
  put<uint16_t>(out, (uint16_t)m_format.channels);
  put<uint32_t>(out, m_format.sampleRate);
  put<uint32_t>(out, m_format.sampleRate * frameBytes);
  put<uint16_t>(out, frameBytes);
  put<uint16_t>(out, 32);
  out += "data";
  put<uint32_t>(out, dataBytes);
  out.append((const char*)m_mix.data(), dataBytes);
  return out;
}
} // namespace rive::cli
#endif
