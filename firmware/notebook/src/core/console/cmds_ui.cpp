// Commands that drive the pages: go back focus act key (and say, which plays the mascot until M6).
// They post events to the bus; the page changes when the front task drains it, so "OK" means
// "sent" and the effect shows in the next PAGE line and in /sys/page.
#include <stdio.h>
#include <string.h>

#include "../agent/transcript.h"
#include "../app/app.h"
#include "../cmd/cmd.h"
#include "console.h"

namespace fy::console {

namespace {

using cmd::Arg;
using cmd::Call;
using cmd::Cat;
using cmd::Cmd;
using cmd::Kind;
using cmd::Res;

Res doGo(Call &c) {
    const char *r = c.arg(0);
    if (strpbrk(r, ":#")) {   // a place in a cartridge (D123), not a page
        char why[112];
        if (!app().jumpHook) return c.fail("not-found", "places are not known here");
        if (!app().jumpHook(app(), r, why, sizeof why)) return c.fail("not-found", "%s", why);
        return c.ok("at %s", r);
    }
    if (!routeExists(r)) {
        char names[96];
        int n = 0;
        names[0] = 0;
        for (int i = 0; routeName(i) && n < (int)sizeof names - 1; ++i)
            n += snprintf(names + n, sizeof names - n, " %s", routeName(i));
        return c.fail("not-found", "%s: no such route (routes:%s)", r, names);
    }
    app().bus.publish(Ev::Navigate, r);
    return c.ok();
}

Res doBack(Call &c) {
    app().bus.publish(Ev::Back);
    return c.ok();
}

// focus / act on the page shown: a key that is not there is an error (D125 A27: OK was said and
// nothing happened); with a change of page still on its way, the event waits for it, said as queued
Res onNode(Call &c, Ev ev) {
    App &a = app();
    const char *key = c.arg(0);
    if (a.bus.pending()) {
        a.bus.publish(ev, key);
        return c.ok("queued (the page is changing; read /sys/page to see it)");
    }
    bool ok = ev == Ev::Focus ? a.focusKey(key) : a.activateKey(key);
    if (ok) return c.ok();
    if (!a.nodes().find(key)) return c.fail("not-found", "%s: no such node on %s (read /sys/page for the keys)", key, a.route());
    if (ev == Ev::Focus) return c.fail("not-focusable", "%s cannot take the focus", key);
    return c.fail("refused", "%s: the page did nothing with it", key);
}

Res doFocus(Call &c) { return onNode(c, Ev::Focus); }
Res doAct(Call &c) { return onNode(c, Ev::Activate); }

const struct {
    const char *n;
    uint8_t c;
} KEYS[] = {{"up", K_UP}, {"down", K_DOWN}, {"left", K_LEFT}, {"right", K_RIGHT}, {"ok", K_OK},
            {"enter", K_OK}, {"back", K_BACK}, {"tab", K_TAB}, {"del", K_DEL}, {"ime", K_IME}};

Res doKey(Call &c) {
    const char *name = c.arg(0);
    Event e;
    e.type = Ev::Key;
    e.key = KeyEvent{};
    if (!strncmp(name, "fn+", 3) && name[3]) {   // Fn held: fn+1 fn+tab fn+back fn+`
        e.key.fn = true;
        name += 3;
    }
    bool known = false;
    for (auto &k : KEYS)
        if (!strcmp(name, k.n)) {
            e.key.code = k.c;
            known = true;
        }
    if (!known && !strcmp(name, "space")) {
        e.key.code = K_CHAR;
        e.key.ch = ' ';
        known = true;
    }
    if (!known && name[0] && !name[1]) {
        e.key.code = K_CHAR;
        e.key.ch = name[0];
        known = true;
    }
    if (!known) return c.fail("usage", "unknown key '%s' (up down left right ok enter back tab del ime space, or one character; fn+ before any)", name);
    app().bus.publish(e);
    return c.ok();
}

Res doLcdClock(Call &c) {   // D122: a test of the panel's SPI clock (a full frame took 13 ms at 40 MHz)
    int mhz = c.num(0, 40);
    if (!hal::setLcdClock(mhz)) return c.fail("usage", "lcdclock <MHz>: 10 to 80");
    return c.ok("lcdclock %d MHz", mhz);
}

Res doKeylog(Call &c) {
    hal::keyLog = !strcmp(c.arg(0), "on");
    return c.ok("keylog %s", hal::keyLog ? "on" : "off");
}

Res doAsk(Call &c) {   // not sent (too long) is said, not OK (12-02: a long ask was dropped while the console said OK)
    if (!app().ask(c.arg(0))) return c.fail("too-long", "ask: %u bytes, at most %d; not sent", (unsigned)strlen(c.arg(0)), limits::ASK);
    return c.ok();
}

Res doSay(Call &c) {
    transcript::add(transcript::SAY, c.arg(0));   // as her words are (D101)
    app().bus.publish(Ev::AgentSay, c.arg(0));
    return c.ok();
}

const Arg A_ROUTE[] = {{"route", Kind::Word, false, "路由名，可带一段参数（名字/参数）；路由由界面登记，写错时错误信息列出全部路由"}};
const Arg A_KEY_NODE[] = {{"key", Kind::Word, false, "节点的 key，见 read /sys/page 每行的 \"key\""}};
const Arg A_KEYNAME[] = {{"name", Kind::Word, false, "up down left right ok（同 enter）back tab del，或一个字符；前面加 fn+ 是按住 Fn（fn+1 fn+tab）"}};
const Arg A_ASK[] = {{"text", Kind::Text, false, "要问的话"}};
const Arg A_ONOFF[] = {{"on", Kind::Word, false, "on 或 off"}};
const Arg A_MHZ[] = {{"mhz", Kind::Int, false, "MHz，10 到 80"}};
const Arg A_TEXT[] = {{"text", Kind::Text, false, "回复的文字"}};

constexpr uint8_t HA = cmd::HUMAN | cmd::AGENT;

const Cmd UI[] = {
    {"go", A_ROUTE, 1, HA, Cat::Ui, cmd::F_FRONT, "打开一个页面或浮层",
     "打开 route 指定的页面并压入页面栈；浮层（cart pause ask）盖在当前页面上。\n"
     "路由名不存在时报 not-found 并列出全部路由。OK 表示已发出：页面在下一帧切换，"
     "串口随后打印 PAGE <路由>；切换后读 /sys/page 确认。\n"
     "也可以是卡带里的一个位置（D123）：[<卡带>/]<标签页>:<目标>——code:<文件>:<行>[-<行>]、outline#<章>、design#<章>、"
     "sprite:<编号>、map:<x>,<y>、anim:<名字>、asset:<名字>；工作台切过去、光标放在那里、把这一段框出来。问肥鱼的浮层开着时它会关掉，"
     "人看到的就是那里。回答里写 [[code:main.lua:160-175]] 这样的链接，对话页里能选中跳过去。",
     "go settings\ngo work/code  # 工作台的代码页\ngo code:main.lua:160-175  # 代码的这几行（框出 3 秒）\ngo mistisle/outline#主角\ngo sprite:48\ngo map:30,12\ngo anim:walk\ngo asset:run", doGo},
    {"back", nullptr, 0, HA, Cat::Ui, cmd::F_FRONT, "关闭最上面的页面或浮层",
     "等同按返回键关闭栈顶页面；只剩一个页面时不动。", "back", doBack},
    {"focus", A_KEY_NODE, 1, HA, Cat::Ui, cmd::F_FRONT, "把焦点移到一个节点",
     "把最上层页面的焦点移到 key 指定的可聚焦节点（/sys/page 里带 \"focused\" 的就是当前焦点）。"
     "key 不存在时报 not-found；正在换页时先排队，回 queued。",
     "focus cart.bloom", doFocus},
    {"act", A_KEY_NODE, 1, HA, Cat::Ui, cmd::F_FRONT, "激活一个节点（等同选中后按 Enter）",
     "先把焦点移到 key 指定的节点，再交给页面处理，效果和用户选中它后按 Enter 一样。"
     "例如切换设置项、打开卡带。key 不存在时报 not-found，页面不处理时报 refused。",
     "act setting.language\nact cart.tidal", doAct},
    {"key", A_KEYNAME, 1, HA, Cat::Ui, cmd::F_FRONT, "模拟按一个键",
     "注入一次按键，和键盘按下一样经事件总线交给当前页面。tab 在任何页面打开或关闭「问肥鱼」浮层；"
     "back 关闭最上面的页面。",
     "key down\nkey enter\nkey a", doKey},
    {"lcdclock", A_MHZ, 1, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "屏幕 SPI 写时钟（测试用）",
     "设置屏幕的 SPI 写时钟（MHz，10–80），立即生效、重启后恢复默认。整屏推送 40 MHz 时 13 ms；时钟越高推得越快、卷动时撕裂越轻，"
     "但超出屏幕能接受的范围会花屏：要人看着屏幕试。perf 的 present 是每帧推屏的毫秒数。",
     "lcdclock 80", doLcdClock},
    {"keylog", A_ONOFF, 1, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "打印实体键盘每次按键的原始值",
     "keylog on 之后每按一个键，串口打印一行 KEYRAW：键盘给出的字符（十六进制）、Fn / Shift / Ctrl / Alt / Opt、是否文字输入页，"
     "以及翻译成的按键（code、ch）。查某个键在机器上实际是什么时用；keylog off 关掉。",
     "keylog on", doKeylog},
    {"ask", A_ASK, 1, cmd::HUMAN, Cat::System, cmd::F_FRONT, "问肥鱼一句话（和在问肥鱼浮层里输入一样）",
     "把这句话连同当前页面交给肥鱼，她在后台做完后把回复显示在屏幕上，串口打印 SAY <回复>；做的每个操作打印一行 "
     "AGENT tool=<操作> <路径或命令>。进度和结果见 /sys/status 的 agent 一行，对话记录在 /agent/window.jsonl。",
     "ask 把接金币的篮子速度改成两倍", doAsk},
    {"say", A_TEXT, 1, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "以肥鱼的身份回一句话",
     "测试界面用：文字直接显示在对话页或浮层提示里，不经过模型。",
     "say 好的，我来改篮子的速度。", doSay},
};

}  // namespace

void registerUi() { cmd::addTable(UI, sizeof UI / sizeof UI[0]); }

}  // namespace fy::console
