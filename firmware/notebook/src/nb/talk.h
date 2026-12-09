// ③ 肥鱼 as the agent (D23, docs/05 docs/06): what is said goes to her, and she decides what to do with
// it through her four operations; the notebook's abilities are `nb` commands she runs with sh. This
// file is the glue: her prompt, the line before each question, her tools, the vault read-only to her,
// and handing a recognised entry to her (and knowing when her turn on it is over).
#pragma once
#include "inbox.h"

namespace fy::nb::talk {

void begin();   // before App::begin: prompt, context, tools, the vault's policies; her last words heard
// feiyu task: a recognised voice entry goes to her as a question; false when it cannot (then the
// worker notes it itself)
bool hand(const inbox::Entry &e, const char *words);
bool over(int seq);
bool pending();       // an entry is with her (tests wait for it)
// feiyu task (the worker, after her turn): what she did with the entry - commands, notes changed,
// her reply - read from her transcript into <seq>.her (D39)
void record();
void tick(uint32_t now);   // front task, every frame: whether her turn is over   // her turn on what was handed ended: an entry she left undecided is noted (docs/05 §2)

}  // namespace fy::nb::talk
