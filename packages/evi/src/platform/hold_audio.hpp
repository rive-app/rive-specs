#ifndef _EVI_HOLD_AUDIO_HPP_
#define _EVI_HOLD_AUDIO_HPP_

#ifdef WITH_RIVE_AUDIO
#include "rive/audio/audio_engine.hpp"
#endif

namespace evi
{

// Away from the app nothing should be heard. Stopping the device holds what
// is playing; starting it carries on.
inline void holdAudio(bool away)
{
#ifdef WITH_RIVE_AUDIO
  rive::rcp<rive::AudioEngine> engine = rive::AudioEngine::RuntimeEngine(false);
  if (engine == nullptr)
  {
    return;
  }
  if (away)
  {
    engine->stop();
  }
  else
  {
    engine->start();
  }
#endif
}

} // namespace evi

#endif
