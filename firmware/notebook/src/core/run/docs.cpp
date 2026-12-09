// /docs/api/: the manuals of the packs, written from the same tables that register the functions
// in Lua (run.h), so a function and its manual cannot drift apart (acceptance 4.1).
#include <stdio.h>
#include <string.h>

#include "../fs/fs.h"
#include "run.h"

namespace fy::run {

extern const Pack SYS_PACK, INPUT_PACK, SAVE_PACK, GFX_PACK, JSON_PACK, NET_PACK;

namespace {

void index(fs::TextOut &o) {
    o.str("# 能力包\n\n");
    o.str("卡带的 Lua 只能调用这些包里的函数（和 Lua 自带的 string table math utf8 coroutine；没有 io os load；`require(\"x\")` 只引入本卡带的 x.lua，一张卡带最多 8 个 .lua，D124）。"
          "每张卡带都有标「全部」的包；其余的随 cart.cfg 打开（kit = pixel 打开 pixel，有 [net] 一节打开 net）。\n\n");
    o.str("卡带写法：实现 `init()`（开始时一次）、`update()`（每拍一次：输入和逻辑）、`draw()`（每拍一次：画面）。"
          "一次调用超过 1.5 秒或 2000 万条指令会被当作死循环结束；出错时运行结束，错误连同文件名和行号写进 /sys/log/err。\n\n");
    for (int i = 0; i < packCount(); ++i) {
        const Pack *p = pack(i);
        o.fmt("- `%s` %s（%s）：/docs/api/%s.md\n", p->name, p->title, p->always ? "全部" : "按 cart.cfg", p->name);
    }
}

void manual(fs::TextOut &o, const Pack &p) {
    o.fmt("# %s：%s\n\n", p.name, p.title);
    o.str(p.about);
    o.str("\n\n");
    for (int i = 0; i < p.nfns; ++i) {
        const Fn &f = p.fns[i];
        o.str("## `");
        o.str(f.sig);
        o.str("`\n\n");
        o.str(f.about);
        o.str("\n\n```lua\n");
        o.str(f.example);
        o.str("\n```\n\n");
    }
}

int count() { return 1 + packCount(); }
bool path(int i, char *out, int cap) {
    if (i == 0) snprintf(out, cap, "/api/README.md");
    else if (const Pack *p = pack(i - 1)) snprintf(out, cap, "/api/%s.md", p->name);
    else return false;
    return true;
}
void gen(int i, fs::TextOut &o) {
    if (i == 0) index(o);
    else if (const Pack *p = pack(i - 1)) manual(o, *p);
}

const fs::Docs DOCS = {count, path, gen};

}  // namespace

void registerDocs() { fs::registerDocs(&DOCS); }

void registerCore() {
    addPack(&GFX_PACK);
    addPack(&INPUT_PACK);
    addPack(&SYS_PACK);
    addPack(&SAVE_PACK);
    addPack(&JSON_PACK);
    addPack(&NET_PACK);   // a cartridge with [net] in cart.cfg (D141)
    registerDocs();
}

}  // namespace fy::run
