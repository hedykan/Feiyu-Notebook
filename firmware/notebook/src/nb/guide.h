// What is not set up yet, and the device's own help (D53). The home page's say line points at
// what is missing (Wi-Fi, the two keys) until it is there; `sys` lets her (and the console) read
// the manual, check the setup and change the plain settings. Wi-Fi and keys are never hers: she
// only says where the person fills them in (Fn+S > Phone setup).
#pragma once

namespace fy::nb::guide {

struct Have {
    bool known = false;   // listed at least once (until then nothing is said)
    bool wifi = false;    // a network saved
    bool llm = false;     // deepseek.key: organising, talking with her, search
    bool asr = false;     // qwen.key: speech to text
};
Have have();              // front task: as last listed (listed again when the secrets change)

// front task: the home page's line about what is missing, "" when nothing is
const char *hint();

void registerCommands();

}  // namespace fy::nb::guide
