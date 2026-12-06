#ifndef MOZC_ENGINE_AUDIO_CONTEXT_IPC_H_
#define MOZC_ENGINE_AUDIO_CONTEXT_IPC_H_

#include <memory>

#include "engine/audio_context_reranker.h"

namespace mozc::engine {

inline constexpr char kAudioContextSocketName[] = "mozkey-audio-variant.sock";

std::shared_ptr<const AudioContextSnapshot> ReadAudioContext();

}  // namespace mozc::engine

#endif  // MOZC_ENGINE_AUDIO_CONTEXT_IPC_H_
