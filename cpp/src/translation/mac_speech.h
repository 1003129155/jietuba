#pragma once
#include "translation/speech_service.h"

// The system's speech synthesizer; implemented in mac_speech.mm.
namespace jietuba::mac {
// The installed voices, ranked. Safe on any thread.
std::vector<VoiceInfo> speech_voices();
std::shared_ptr<SpeechBackend> create_speech_backend();
}
