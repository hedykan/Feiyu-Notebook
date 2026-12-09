// The model services the console can talk to (D63): the mascot's agent and a cartridge's net.chat
// (D141) use the same table, each with its key in /secrets (never handed to a cartridge). The first
// that has a key and answers is used; the others are the fallback (D40: DeepSeek often answers 503).
#pragma once

namespace fy::net {

struct Service {
    const char *name;    // deepseek qwen (cart.cfg's [net] chat = names one)
    const char *url;     // https://host/... (the key goes only to this host)
    const char *model;
    const char *key;     // the secret's name
    const char *extra;   // JSON fields put before "tools" / "messages" (DeepSeek: thinking off)
    const char *vision;  // the model that sees pictures (look, D145); nullptr: none
};

int serviceCount();
const Service &service(int i);
int serviceIndex(const char *name);   // -1: none of that name

}  // namespace fy::net
