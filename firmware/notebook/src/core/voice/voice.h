// Voice input (M8, D31): hold Tab and talk; what was said lands in the ask sheet's input.
//
// Recording runs on the feiyu task (so it never meets an agent request: one task, one thing at a
// time): 16 kHz 16-bit mono from the mic, two 4 KB halves borrowed from the agent block
// (mem::VOICE) as a ping-pong, each half appended to /agent/voice.pcm while the other fills.
// Then one request to qwen3-asr-flash (secret qwen.key): the body is written while it is sent, a
// WAV header and the samples read back from the card as base64, so the recording never has to fit
// in memory. The text goes to App::heard (the ask sheet types it in) and the console (VOICE heard).
#pragma once
#include <stdint.h>

namespace fy::voice {

constexpr uint32_t RATE = 16000;
constexpr uint32_t MAX_MS = 30000;          // the longest recording
constexpr uint32_t MIN_MS = 300;            // shorter is a tap, not speech
constexpr const char *PCM = "/agent/voice.pcm";

enum class State : uint8_t { Idle, Recording, Hearing };
State state();
uint32_t recordedMs();    // while recording: how long so far
int level();              // while recording: 0..5, how loud the last ~0.1 s was
const char *note();       // the last problem ("录音太短"), "" when none; noteAt() when it was set
uint32_t noteAt();

// front task: the key is held now (a recording started by start() goes on while it is)
void setHeld(bool held);
// front task: record while held, then transcribe; false when busy (already recording or hearing)
bool start();

void registerCommands();   // voice record | inject | status

}  // namespace fy::voice
