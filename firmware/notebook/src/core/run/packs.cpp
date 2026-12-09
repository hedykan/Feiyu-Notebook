// The core packs every cartridge gets (D48): sys (time, random numbers, output), input (keys),
// save (one small save per cartridge). gfx is in pack_gfx.cpp.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../clock/clock.h"
#include "../lua/lua.hpp"
#include "../net/cartnet.h"
#include "run.h"

namespace fy::run {

uint32_t &rngState();   // run.cpp keeps it with the run

namespace {

// ---------------------------------------------------------------- sys

// xorshift32: the same sequence on every machine for the same seed (D24)
uint32_t next() {
    uint32_t &x = rngState();
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}
float unit() { return (float)(next() >> 8) / 16777216.0f; }   // [0, 1)

int lTime(lua_State *L) {
    lua_pushnumber(L, (lua_Number)ticks() / (lua_Number)fps());
    return 1;
}
int lTicks(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)ticks());
    return 1;
}
int lFps(lua_State *L) {
    lua_pushinteger(L, fps());
    return 1;
}
int lRnd(lua_State *L) {
    lua_Number n = luaL_optnumber(L, 1, 1);
    lua_pushnumber(L, unit() * n);
    return 1;
}
int lSeed(lua_State *L) {
    lua_Integer s = luaL_checkinteger(L, 1);
    rngState() = s ? (uint32_t)s : 1;
    return 0;
}
int lFlr(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)floorf((float)luaL_checknumber(L, 1)));
    return 1;
}
// math.random with the cartridge's generator: random() [0,1), random(n) 1..n, random(m, n) m..n
int lRandom(lua_State *L) {
    int n = lua_gettop(L);
    if (!n) {
        lua_pushnumber(L, unit());
        return 1;
    }
    lua_Integer lo = 1, hi;
    if (n == 1) hi = luaL_checkinteger(L, 1);
    else lo = luaL_checkinteger(L, 1), hi = luaL_checkinteger(L, 2);
    luaL_argcheck(L, lo <= hi, n, "interval is empty");
    lua_pushinteger(L, lo + (lua_Integer)(next() % (uint32_t)(hi - lo + 1)));
    return 1;
}
int lPrint(lua_State *L) {
    int n = lua_gettop(L);   // before the buffer puts its placeholder on the stack
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; ++i) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, nullptr);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    logLine(false, lua_tostring(L, -1));
    return 0;
}

// the real time (D141): seconds since 1970 UTC from the replies the console gets (clock::now); a
// test run's own clock (cartnet::now), so a test repeats; nil while it is not known
int lNow(lua_State *L) {
    uint32_t t = cartnet::now(runMs());
    if (t) lua_pushinteger(L, (lua_Integer)t);
    else lua_pushnil(L);
    return 1;
}
int lDate(lua_State *L) {
    uint32_t t;
    if (lua_isnoneornil(L, 1)) {
        t = cartnet::now(runMs());
        if (!t) {
            lua_pushnil(L);
            return 1;
        }
    } else t = (uint32_t)luaL_checkinteger(L, 1);
    clock::Local l = clock::local(t);
    lua_createtable(L, 0, 7);
    const struct {
        const char *k;
        int v;
    } F[] = {{"y", l.y}, {"mo", l.mo}, {"d", l.d}, {"h", l.h}, {"mi", l.mi}, {"s", l.s}, {"wday", l.wday}};
    for (const auto &f : F) {
        lua_pushinteger(L, f.v);
        lua_setfield(L, -2, f.k);
    }
    return 1;
}

bool sysOpen(lua_State *L, char *, int) {
    lua_getglobal(L, LUA_MATHLIBNAME);
    lua_pushcfunction(L, lRandom);
    lua_setfield(L, -2, "random");
    lua_pushcfunction(L, lSeed);
    lua_setfield(L, -2, "randomseed");
    lua_pop(L, 1);
    return true;
}

const Fn SYS[] = {
    {"time", lTime, "time()", "开始运行后过了多少秒：拍数 ÷ fps，不看真实时钟，所以每次运行都一样（D24）。", "local t = time()"},
    {"ticks", lTicks, "ticks()", "开始运行后 update 被调用的次数（整数）。", "if ticks() % 30 == 0 then print(\"一秒\") end"},
    {"fps", lFps, "fps()", "这张卡带每秒的拍数（cart.cfg 的 fps）。", "local dt = 1 / fps()"},
    {"rnd", lRnd, "rnd([n])", "0 到 n（不含 n）之间的随机小数，n 缺省 1。同一个种子每次得到同样的序列；math.random 用的也是它。",
     "x = rnd(232)"},
    {"seed", lSeed, "seed(n)", "设定随机数的种子（整数）。不设时种子是 1。", "seed(42)"},
    {"flr", lFlr, "flr(x)", "向下取整，返回整数。", "local col = flr(x / 8)"},
    {"sys.now", lNow, "sys.now()",
     "真实时间：1970 年以来的秒数（UTC），来自设备任何一次联网的回复（肥鱼的、卡带自己的）；关机重开、还没联网前是 nil，卡带自己决定怎么办。"
     "测试运行里是这次运行自己的时钟：来自脚本回复的 Date，之后按拍数走，所以每次一样。",
     "local t = sys.now() or saved().last"},
    {"sys.date", lDate, "sys.date([t])",
     "把时间 t（缺省现在）按设备时区拆开：{y, mo, d, h, mi, s, wday}（wday 1 是星期日）。时间未知时返回 nil。",
     "local d = sys.date(); if d and d.h >= 22 then sleepy = true end"},
    {"print", lPrint, "print(...)", "把参数（用制表符隔开）写到标准输出 /sys/log/out；不画在屏幕上（画字用 drawString 或像素套件的 text）。",
     "print(\"得分\", score)"},
};

// ---------------------------------------------------------------- input

int lBtn(lua_State *L) {
    lua_pushboolean(L, held(luaL_checkstring(L, 1)));
    return 1;
}
int lBtnp(lua_State *L) {
    lua_pushboolean(L, pressed(luaL_checkstring(L, 1)));
    return 1;
}

const Fn INPUT[] = {
    {"btn", lBtn, "btn(name)",
     "这个键现在是否按住。name：left right up down（键盘的 , / ; .）、a（Enter）、b（x），或者任意一个字母、数字。",
     "if btn(\"left\") then x = x - 2 end"},
    {"btnp", lBtnp, "btnp(name)", "这个键是不是在上一拍之后刚按下（只算一次）。name 同 btn。", "if btnp(\"a\") then jump() end"},
};

// ---------------------------------------------------------------- save

// key = value lines: numbers as they are, strings quoted on one line, true / false
constexpr size_t SAVE_TEXT = 4096;

struct Text {
    char *p;
    size_t n = 0;
    bool full = false;
    void add(const char *s, size_t k) {
        if (n + k >= SAVE_TEXT) {
            full = true;
            return;
        }
        memcpy(p + n, s, k);
        n += k;
    }
    void add(const char *s) { add(s, strlen(s)); }
    void add(char c) { add(&c, 1); }
};

int lSave(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    Text t{static_cast<char *>(lua_newuserdatauv(L, SAVE_TEXT, 0))};   // stack slot 2; keys and values go above it
    lua_pushnil(L);
    while (lua_next(L, 1)) {
        if (lua_type(L, -2) != LUA_TSTRING) return luaL_error(L, "save: keys are strings");
        const char *k = lua_tostring(L, -2);
        for (const char *c = k; *c; ++c)
            if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_'))
                return luaL_error(L, "save: key '%s' has more than letters, digits and _", k);
        t.add(k);
        t.add(" = ");
        int ty = lua_type(L, -1);
        if (ty == LUA_TBOOLEAN) t.add(lua_toboolean(L, -1) ? "true" : "false");
        else if (ty == LUA_TNUMBER) {
            char num[32];
            if (lua_isinteger(L, -1)) snprintf(num, sizeof num, "%ld", (long)lua_tointeger(L, -1));
            else snprintf(num, sizeof num, "%.9g", (double)lua_tonumber(L, -1));
            t.add(num);
        } else if (ty == LUA_TSTRING) {
            // one line whatever the string holds: \\ \" \n, other control characters as \ddd
            size_t n;
            const char *v = lua_tolstring(L, -1, &n);
            t.add('"');
            for (size_t i = 0; i < n; ++i) {
                unsigned char c = (unsigned char)v[i];
                if (c == '\\' || c == '"') t.add('\\'), t.add((char)c);
                else if (c == '\n') t.add("\\n");
                else if (c < 32 || c == 127) {
                    char e[6];
                    snprintf(e, sizeof e, "\\%03u", c);
                    t.add(e);
                } else t.add((char)c);
            }
            t.add('"');
        } else return luaL_error(L, "save: value of '%s' is a %s (numbers, strings and booleans only)", k, lua_typename(L, ty));
        t.add('\n');
        lua_pop(L, 1);
    }
    if (t.full) return luaL_error(L, "save: more than %d bytes", (int)SAVE_TEXT - 1);
    char why[96];
    if (!saveText(t.p, t.n, why, sizeof why)) return luaL_error(L, "save: %s", why);
    return 0;
}

int lSaved(lua_State *L) {
    lua_newtable(L);
    const char *s = savedText();
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) : strlen(s);
        const char *eq = (const char *)memchr(s, '=', len);
        if (eq) {
            const char *ke = eq;
            while (ke > s && ke[-1] == ' ') ke--;
            const char *v = eq + 1;
            while (v < s + len && *v == ' ') v++;
            size_t vl = (size_t)(s + len - v);
            lua_pushlstring(L, s, (size_t)(ke - s));
            if (vl == 4 && !strncmp(v, "true", 4)) lua_pushboolean(L, 1);
            else if (vl == 5 && !strncmp(v, "false", 5)) lua_pushboolean(L, 0);
            else if (vl && *v == '"') {
                // the escapes save() writes: \\ \" \n \ddd
                luaL_Buffer b;
                luaL_buffinit(L, &b);
                for (size_t i = 1; i < vl && v[i] != '"'; ++i) {
                    char c = v[i];
                    if (c == '\\' && i + 1 < vl) {
                        c = v[++i];
                        if (c == 'n') c = '\n';
                        else if (c >= '0' && c <= '9') {
                            int d = 0, k = 0;
                            while (k < 3 && i < vl && v[i] >= '0' && v[i] <= '9') d = d * 10 + (v[i++] - '0'), k++;
                            i--;
                            c = (char)d;
                        }
                    }
                    luaL_addchar(&b, c);
                }
                luaL_pushresult(&b);
            } else {
                lua_pushlstring(L, v, vl);
                if (lua_stringtonumber(L, lua_tostring(L, -1))) lua_remove(L, -2);
            }
            lua_settable(L, -3);
        }
        s += len + (nl ? 1 : 0);
    }
    return 1;
}

const Fn SAVE[] = {
    {"save", lSave, "save(t)",
     "把表 t 存到这张卡带的存档 /saves/<卡带名>/save.txt（键是字母数字下划线，值是数字、字符串或真假）。"
     "后台写卡，不卡画面；上一次还没写完时，这一次排在它后面写（只留最新的一次）。最多 4 KB。",
     "save({ best = score, name = \"小鱼\" })"},
    {"saved", lSaved, "saved()", "开始运行时读到的存档，是一张表；没有存档时是空表。", "local best = saved().best or 0"},
};

}  // namespace

extern const Pack SYS_PACK;
const Pack SYS_PACK = {"sys", "时间、随机数、输出", "每张卡带都有。时间按拍计、随机数有固定种子，所以同样的输入每次运行结果都一样（D24）。",
                       SYS, sizeof SYS / sizeof SYS[0], true, sysOpen, nullptr};
extern const Pack INPUT_PACK;
const Pack INPUT_PACK = {"input", "按键", "每张卡带都有。Cardputer 键盘上 , / ; . 是方向，Enter 是 a，x 是 b，也可以直接用字母和数字键。",
                         INPUT, sizeof INPUT / sizeof INPUT[0], true, nullptr, nullptr};
extern const Pack SAVE_PACK;
const Pack SAVE_PACK = {"save", "存档", "每张卡带都有一份自己的存档，开始运行前读进来，保存时在后台写卡。", SAVE,
                        sizeof SAVE / sizeof SAVE[0], true, nullptr, nullptr};

}  // namespace fy::run
