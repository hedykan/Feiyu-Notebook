// The limits text crosses modules by (D125 R4): one number each, every buffer on the way sized
// from it, the entry checking it with this number and saying it. Before, the same text met a
// different limit at each step (a key taken at 198 bytes was read back at 152; what was said was
// cut at 255, then at 191).
#pragma once

namespace fy::limits {

constexpr int SECRET = 128;    // a secret's value (a model's key, ~36 bytes): set (the queued "human secret set <40-byte name> \"...\"" fits 191), stored, read into a header
constexpr int BOX = 191;       // a text box's text, what was said into it (TextBox::ROOM)
constexpr int ASK = 319;       // a question to the mascot (App::lastAsk), the box plus where it was asked
constexpr int JOB_ARG = 191;   // a job's argument queued to a task (tasks::JOB_ARG - 1)

}  // namespace fy::limits
