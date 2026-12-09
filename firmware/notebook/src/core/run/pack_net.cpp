// The net pack (docs/DESIGN-net.md, D141) and the json pack. net is opened for a cartridge whose
// cart.cfg has a [net] section; json for every cartridge. The requests themselves are carried out
// by core/net/cartnet: here they become ids, and what arrives is copied into Lua at the tick
// boundary (the pack's tick hook, D24).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <initializer_list>

#include "../hal/hal.h"
#include "../lua/lua.hpp"
#include "../net/cartnet.h"
#include "../net/net.h"
#include "run.h"

namespace fy::run {

// ---------------------------------------------------------------- JSON (also net.chat's messages)

namespace {

constexpr int JSON_DEPTH = 16;

struct JOut {
    char *p = nullptr;   // nullptr: counting only (the first pass)
    size_t n = 0;
    void put(const char *s, size_t k) {
        if (p) memcpy(p + n, s, k);
        n += k;
    }
    void ch(char c) { put(&c, 1); }
};

// the length of the UTF-8 character at s (n bytes left), 0 when it is not one
int utf8Len(const unsigned char *s, size_t n) {
    unsigned c = s[0];
    int k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 && c >= 0xC2 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 && c <= 0xF4 ? 4 : 0;
    if (!k || (size_t)k > n) return 0;
    for (int i = 1; i < k; ++i)
        if ((s[i] & 0xC0) != 0x80) return 0;
    if (k == 3 && ((c == 0xE0 && s[1] < 0xA0) || (c == 0xED && s[1] >= 0xA0))) return 0;   // overlong, surrogates
    if (k == 4 && ((c == 0xF0 && s[1] < 0x90) || (c == 0xF4 && s[1] >= 0x90))) return 0;
    return k;
}

void encodeString(const char *s, size_t n, JOut &o) {
    o.ch('"');
    const unsigned char *u = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        unsigned char c = u[i];
        if (c == '"' || c == '\\') o.ch('\\'), o.ch((char)c), i++;
        else if (c == '\n') o.put("\\n", 2), i++;
        else if (c == '\r') o.put("\\r", 2), i++;
        else if (c == '\t') o.put("\\t", 2), i++;
        else if (c < 0x20) {
            char e[8];
            snprintf(e, sizeof e, "\\u%04x", c);
            o.put(e, 6), i++;
        } else if (c < 0x80) o.ch((char)c), i++;
        else {
            int k = utf8Len(u + i, n - i);
            if (k) o.put(s + i, (size_t)k), i += (size_t)k;
            else o.put("\\ufffd", 6), i++;   // not UTF-8: the services refuse the whole request for it
        }
    }
    o.ch('"');
}

struct KeyRef {
    const char *s;
    size_t n;
};
int keyCmp(const void *a, const void *b) {
    const KeyRef &x = *static_cast<const KeyRef *>(a), &y = *static_cast<const KeyRef *>(b);
    int c = memcmp(x.s, y.s, x.n < y.n ? x.n : y.n);
    return c ? c : x.n < y.n ? -1 : x.n > y.n;
}

// the value at idx; raises a Lua error for what JSON cannot hold
void encodeValue(lua_State *L, int idx, JOut &o, int depth) {
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
    case LUA_TNIL: o.put("null", 4); return;
    case LUA_TBOOLEAN: lua_toboolean(L, idx) ? o.put("true", 4) : o.put("false", 5); return;
    case LUA_TNUMBER: {
        char num[32];
        if (lua_isinteger(L, idx)) snprintf(num, sizeof num, "%lld", (long long)lua_tointeger(L, idx));
        else {
            double d = (double)lua_tonumber(L, idx);
            if (!isfinite(d)) luaL_error(L, "json: %f is not a JSON number", d);
            snprintf(num, sizeof num, "%.14g", d);
        }
        o.put(num, strlen(num));
        return;
    }
    case LUA_TSTRING: {
        size_t n;
        const char *s = lua_tolstring(L, idx, &n);
        encodeString(s, n, o);
        return;
    }
    case LUA_TTABLE: break;
    default: luaL_error(L, "json: a %s cannot be written as JSON", luaL_typename(L, idx)); return;
    }
    if (depth >= JSON_DEPTH) luaL_error(L, "json: tables nested deeper than %d (or a table inside itself)", JSON_DEPTH);
    luaL_checkstack(L, 6, "json");
    // an array when the keys are exactly 1..n; an object otherwise (string or number keys, sorted so
    // the same table is always the same text: Lua's order of keys changes from run to run)
    lua_Integer n = 0, maxKey = 0;
    bool ints = true;
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        lua_pop(L, 1);
        n++;
        if (lua_isinteger(L, -1) && lua_tointeger(L, -1) >= 1) {
            if (lua_tointeger(L, -1) > maxKey) maxKey = lua_tointeger(L, -1);
        } else ints = false;
    }
    if (n == 0) {   // empty: an array (messages = {} and lists are the usual empty things)
        o.put("[]", 2);
        return;
    }
    if (ints && maxKey == n) {
        o.ch('[');
        for (lua_Integer i = 1; i <= n; ++i) {
            if (i > 1) o.ch(',');
            lua_rawgeti(L, idx, i);
            encodeValue(L, -1, o, depth + 1);
            lua_pop(L, 1);
        }
        o.ch(']');
        return;
    }
    // the keys as strings, in a table (they stay alive) and a sorted array of them
    lua_createtable(L, (int)n, 0);   // k -> original key
    int keys = lua_absindex(L, -1);
    KeyRef *refs = static_cast<KeyRef *>(lua_newuserdatauv(L, sizeof(KeyRef) * (size_t)n, 0));
    int m = 0;
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        lua_pop(L, 1);
        int t = lua_type(L, -1);
        if (t != LUA_TSTRING && t != LUA_TNUMBER) luaL_error(L, "json: a %s key cannot be written as JSON", lua_typename(L, t));
        lua_pushvalue(L, -1);
        lua_tolstring(L, -1, nullptr);   // the number key as its text
        lua_pushvalue(L, -1);
        lua_pushvalue(L, -3);
        lua_rawset(L, keys);   // keys[text] = key
        size_t kl;
        const char *ks = lua_tolstring(L, -1, &kl);   // kept alive by keys
        refs[m++] = {ks, kl};
        lua_pop(L, 1);
    }
    qsort(refs, (size_t)m, sizeof(KeyRef), keyCmp);
    o.ch('{');
    for (int i = 0; i < m; ++i) {
        if (i) o.ch(',');
        encodeString(refs[i].s, refs[i].n, o);
        o.ch(':');
        lua_pushlstring(L, refs[i].s, refs[i].n);
        lua_rawget(L, keys);   // the original key
        lua_rawget(L, idx);    // its value
        encodeValue(L, -1, o, depth + 1);
        lua_pop(L, 1);
    }
    o.ch('}');
    lua_pop(L, 2);
}

// the value at idx as JSON text, pushed (two passes: the length, then the text into one string)
void encode(lua_State *L, int idx) {
    idx = lua_absindex(L, idx);
    JOut count;
    encodeValue(L, idx, count, 0);
    JOut out;
    luaL_Buffer b;
    out.p = luaL_buffinitsize(L, &b, count.n);
    encodeValue(L, idx, out, 0);
    luaL_pushresultsize(&b, out.n);
}

struct JIn {
    const char *p, *e;
    char why[64];
};

void skipWs(JIn &in) {
    while (in.p < in.e && (*in.p == ' ' || *in.p == '\t' || *in.p == '\n' || *in.p == '\r')) in.p++;
}
bool bad(JIn &in, const char *what) {
    snprintf(in.why, sizeof in.why, "%s", what);
    return false;
}

void addCp(luaL_Buffer &b, uint32_t cp) {
    char u[4];
    int k;
    if (cp < 0x80) u[0] = (char)cp, k = 1;
    else if (cp < 0x800) u[0] = (char)(0xC0 | cp >> 6), u[1] = (char)(0x80 | (cp & 0x3F)), k = 2;
    else if (cp < 0x10000) u[0] = (char)(0xE0 | cp >> 12), u[1] = (char)(0x80 | (cp >> 6 & 0x3F)), u[2] = (char)(0x80 | (cp & 0x3F)), k = 3;
    else
        u[0] = (char)(0xF0 | cp >> 18), u[1] = (char)(0x80 | (cp >> 12 & 0x3F)), u[2] = (char)(0x80 | (cp >> 6 & 0x3F)),
        u[3] = (char)(0x80 | (cp & 0x3F)), k = 4;
    luaL_addlstring(&b, u, (size_t)k);
}

bool hex4(JIn &in, uint32_t &v) {
    if (in.e - in.p < 4) return false;
    v = 0;
    for (int i = 0; i < 4; ++i) {
        char c = in.p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (uint32_t)d;
    }
    in.p += 4;
    return true;
}

// a string at in.p (after its quote), pushed
bool decodeString(lua_State *L, JIn &in) {
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (;;) {
        const char *s = in.p;
        while (in.p < in.e && *in.p != '"' && *in.p != '\\' && (unsigned char)*in.p >= 0x20) in.p++;
        luaL_addlstring(&b, s, (size_t)(in.p - s));
        if (in.p >= in.e) {
            luaL_pushresult(&b);
            lua_pop(L, 1);
            return bad(in, "a string does not end");
        }
        char c = *in.p++;
        if (c == '"') break;
        if (c != '\\') {
            luaL_pushresult(&b);
            lua_pop(L, 1);
            return bad(in, "a control character in a string");
        }
        if (in.p >= in.e) break;
        char e = *in.p++;
        uint32_t cp;
        switch (e) {
        case '"': case '\\': case '/': luaL_addchar(&b, e); break;
        case 'n': luaL_addchar(&b, '\n'); break;
        case 'r': luaL_addchar(&b, '\r'); break;
        case 't': luaL_addchar(&b, '\t'); break;
        case 'b': luaL_addchar(&b, '\b'); break;
        case 'f': luaL_addchar(&b, '\f'); break;
        case 'u':
            if (!hex4(in, cp)) {
                luaL_pushresult(&b);
                lua_pop(L, 1);
                return bad(in, "a bad \\u escape");
            }
            if (cp >= 0xD800 && cp < 0xDC00 && in.e - in.p >= 6 && in.p[0] == '\\' && in.p[1] == 'u') {
                JIn save = in;
                in.p += 2;
                uint32_t lo;
                if (hex4(in, lo) && lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                else in = save, cp = 0xFFFD;
            } else if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
            addCp(b, cp);
            break;
        default:
            luaL_pushresult(&b);
            lua_pop(L, 1);
            return bad(in, "a bad escape in a string");
        }
    }
    luaL_pushresult(&b);
    return true;
}

bool decodeValue(lua_State *L, JIn &in, int depth) {
    skipWs(in);
    if (in.p >= in.e) return bad(in, "the text ends early");
    luaL_checkstack(L, 4, "json");
    char c = *in.p;
    if (c == '"') {
        in.p++;
        return decodeString(L, in);
    }
    if (c == '{' || c == '[') {
        if (depth >= JSON_DEPTH * 2) return bad(in, "nested too deep");
        bool arr = c == '[';
        in.p++;
        lua_newtable(L);
        lua_Integer i = 0;
        skipWs(in);
        if (in.p < in.e && *in.p == (arr ? ']' : '}')) {
            in.p++;
            return true;
        }
        for (;;) {
            if (arr) {
                if (!decodeValue(L, in, depth + 1)) return false;
                lua_rawseti(L, -2, ++i);   // null leaves a hole
            } else {
                skipWs(in);
                if (in.p >= in.e || *in.p != '"') return bad(in, "an object key is not a string");
                in.p++;
                if (!decodeString(L, in)) return false;
                skipWs(in);
                if (in.p >= in.e || *in.p != ':') return bad(in, "':' expected after a key");
                in.p++;
                if (!decodeValue(L, in, depth + 1)) return false;
                lua_rawset(L, -3);   // null: the key is left out
            }
            skipWs(in);
            if (in.p < in.e && *in.p == ',') {
                in.p++;
                continue;
            }
            if (in.p < in.e && *in.p == (arr ? ']' : '}')) {
                in.p++;
                return true;
            }
            return bad(in, arr ? "',' or ']' expected" : "',' or '}' expected");
        }
    }
    if (in.e - in.p >= 4 && !strncmp(in.p, "true", 4)) return in.p += 4, lua_pushboolean(L, 1), true;
    if (in.e - in.p >= 5 && !strncmp(in.p, "false", 5)) return in.p += 5, lua_pushboolean(L, 0), true;
    if (in.e - in.p >= 4 && !strncmp(in.p, "null", 4)) return in.p += 4, lua_pushnil(L), true;
    if (c == '-' || (c >= '0' && c <= '9')) {
        char num[40];
        int k = 0;
        bool real = false;
        while (in.p < in.e && k < (int)sizeof num - 1 && (strchr("+-0123456789.eE", *in.p))) {
            real = real || *in.p == '.' || *in.p == 'e' || *in.p == 'E';
            num[k++] = *in.p++;
        }
        num[k] = 0;
        char *end;
        if (!real) {
            long long v = strtoll(num, &end, 10);
            if (*end) return bad(in, "a bad number");
            lua_pushinteger(L, (lua_Integer)v);
        } else {
            double d = strtod(num, &end);
            if (*end) return bad(in, "a bad number");
            lua_pushnumber(L, (lua_Number)d);
        }
        return true;
    }
    return bad(in, "a value expected");
}

int lEncode(lua_State *L) {
    luaL_checkany(L, 1);
    lua_settop(L, 1);
    encode(L, 1);
    return 1;
}

int lDecode(lua_State *L) {
    size_t n;
    const char *s = luaL_checklstring(L, 1, &n);
    JIn in{s, s + n, ""};
    int top = lua_gettop(L);
    if (decodeValue(L, in, 0)) {
        skipWs(in);
        if (in.p == in.e) return 1;
        snprintf(in.why, sizeof in.why, "more after the value");
    }
    lua_settop(L, top);
    lua_pushnil(L);
    lua_pushfstring(L, "json: %s at byte %d", in.why, (int)(in.p - s) + 1);
    return 2;
}

const Fn JSON[] = {
    {"json.encode", lEncode, "json.encode(v)",
     "把 Lua 的值写成 JSON 文本：表的键正好是 1..n 时是数组，否则是对象（键按字母顺序，每次一样）；空表写成 []。"
     "字符串按 UTF-8 写，不是 UTF-8 的字节写成 \\ufffd；函数等写不成 JSON 的值会报错。",
     "local s = json.encode({name = \"小鱼\", hp = 3})"},
    {"json.decode", lDecode, "json.decode(s)",
     "把 JSON 文本读成 Lua 的值（对象和数组都是表，数组从 1 开始；null 读成 nil，对象里就没有这个键）。"
     "不是合法的 JSON 时返回 nil 和原因（第几个字节）。",
     "local t, err = json.decode(text)"},
};

// ---------------------------------------------------------------- net

constexpr const char *REQS = "fy.net";   // registry: id -> {st, text, err, status, src, keep}
constexpr int KEEP_DONE = 8;             // finished requests whose results are kept (older ones forgotten)
uint32_t nextId = 1;
uint32_t slotId[cartnet::SLOTS];

void pushReqs(lua_State *L) { lua_getfield(L, LUA_REGISTRYINDEX, REQS); }

// forget the oldest finished requests past KEEP_DONE
void trim(lua_State *L) {
    pushReqs(L);
    for (;;) {
        int done = 0;
        lua_Integer oldest = 0;
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            lua_getfield(L, -1, "st");
            const char *st = lua_tostring(L, -1);
            if (st && (!strcmp(st, "done") || !strcmp(st, "fail"))) {
                done++;
                lua_Integer id = lua_tointeger(L, -3);
                if (!oldest || id < oldest) oldest = id;
            }
            lua_pop(L, 2);
        }
        if (done <= KEEP_DONE) break;
        lua_pushnil(L);
        lua_rawseti(L, -2, oldest);
    }
    lua_pop(L, 1);
}

// a new request: its entry, then into cartnet. keep (at the top of the stack) holds the strings the
// request reads until it ends. Returns the id pushed.
int issue(lua_State *L, cartnet::Req &r) {
    int keep = lua_absindex(L, -1);
    uint32_t id = nextId++;
    pushReqs(L);
    lua_createtable(L, 0, 6);
    const char *err = "";
    int slot = cartnet::request(r, runMs(), err);
    lua_pushstring(L, slot < 0 ? "fail" : "wait");
    lua_setfield(L, -2, "st");
    lua_pushliteral(L, "");
    lua_setfield(L, -2, "text");
    lua_pushstring(L, err);
    lua_setfield(L, -2, "err");
    if (slot >= 0) {
        slotId[slot] = id;
        lua_pushvalue(L, keep);
        lua_setfield(L, -2, "keep");
    }
    lua_rawseti(L, -2, id);
    lua_pop(L, 1);
    if (slot < 0) trim(L);
    lua_pushinteger(L, id);
    return 1;
}

// net.get / net.post's opts.headers: "name\0value\0..." into keep
int headers(lua_State *L, int opts, int keep, int &count) {
    count = 0;
    if (lua_isnoneornil(L, opts)) return 0;
    luaL_checktype(L, opts, LUA_TTABLE);
    if (lua_getfield(L, opts, "headers") == LUA_TNIL) {
        lua_pop(L, 1);
        return 0;
    }
    luaL_argcheck(L, lua_istable(L, -1), opts, "headers is a table of name = value");
    int h = lua_absindex(L, -1);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    // collected first: a buffer and lua_next cannot share the stack
    char names[8][40];
    int n = 0;
    lua_pushnil(L);
    while (lua_next(L, h)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "net: a header's name is a string");
        if (n == 8) luaL_error(L, "net: at most 8 headers");
        size_t kl;
        const char *k = lua_tolstring(L, -1, &kl);
        if (!kl || kl >= sizeof names[0]) luaL_error(L, "net: header name '%s' is not 1 to 39 characters", k);
        for (size_t i = 0; i < kl; ++i)
            if (k[i] <= ' ' || k[i] == ':' || k[i] >= 127) luaL_error(L, "net: header name '%s' has a space, ':' or a control character", k);
        for (const char *own : {"host", "content-length", "connection", "transfer-encoding"})
            if (!strcasecmp(k, own)) luaL_error(L, "net: the header %s is set by the console", k);
        memcpy(names[n++], k, kl + 1);
    }
    qsort(names, (size_t)n, sizeof names[0], [](const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); });
    size_t total = 0;
    for (int i = 0; i < n; ++i) {
        lua_getfield(L, h, names[i]);
        size_t vl;
        const char *v = lua_tolstring(L, -1, &vl);
        if (!v) luaL_error(L, "net: header %s is not a string", names[i]);
        for (size_t j = 0; j < vl; ++j)
            if (v[j] == '\r' || v[j] == '\n' || !v[j]) luaL_error(L, "net: header %s has a line break", names[i]);
        total += strlen(names[i]) + vl + 2;
        if (total > 500) luaL_error(L, "net: the headers are over 500 bytes");
        lua_pop(L, 1);
    }
    for (int i = 0; i < n; ++i) {
        luaL_addlstring(&b, names[i], strlen(names[i]) + 1);
        lua_getfield(L, h, names[i]);   // balanced: added and popped by addvalue
        luaL_addvalue(&b);
        luaL_addchar(&b, '\0');
    }
    luaL_pushresult(&b);
    lua_setfield(L, keep, "headers");
    lua_pop(L, 1);
    count = n;
    return n;
}

int lChat(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    lua_createtable(L, 0, 2);   // 2: keep
    if (lua_getfield(L, 1, "messages") != LUA_TTABLE) luaL_error(L, "net.chat: messages is a list of {role = ..., content = ...}");
    encode(L, 3);   // 4
    lua_setfield(L, 2, "body");
    lua_pop(L, 1);
    lua_getfield(L, 1, "max");
    lua_Integer max = lua_isnil(L, -1) ? 512 : luaL_checkinteger(L, -1);
    lua_getfield(L, 1, "search");
    bool search = lua_toboolean(L, -1);
    lua_pop(L, 2);
    if (max < 1) max = 1;
    if (max > 4096) max = 4096;
    lua_getfield(L, 2, "body");
    size_t n;
    const char *body = lua_tolstring(L, -1, &n);
    lua_pop(L, 1);   // kept alive by keep
    cartnet::Req r{cartnet::Kind::Chat, nullptr, body, n, nullptr, 0, (int)max, search};
    lua_settop(L, 2);
    return issue(L, r);
}

int request(lua_State *L, cartnet::Kind kind) {
    size_t ul;
    const char *url = luaL_checklstring(L, 1, &ul);
    int opts = kind == cartnet::Kind::Post ? 3 : 2;
    lua_settop(L, opts);
    lua_createtable(L, 0, 3);   // keep
    int keep = lua_gettop(L);
    lua_pushvalue(L, 1);
    lua_setfield(L, keep, "url");
    const char *body = nullptr;
    size_t bl = 0;
    if (kind == cartnet::Kind::Post) {
        body = luaL_checklstring(L, 2, &bl);
        lua_pushvalue(L, 2);
        lua_setfield(L, keep, "body");
    }
    int nh;
    headers(L, opts, keep, nh);
    lua_getfield(L, keep, "headers");
    const char *hs = lua_tostring(L, -1);
    lua_pop(L, 1);
    cartnet::Req r{kind, url, body, bl, hs ? hs : "", nh, 0, false};
    lua_settop(L, keep);
    return issue(L, r);
}
int lGet(lua_State *L) { return request(L, cartnet::Kind::Get); }
int lPost(lua_State *L) { return request(L, cartnet::Kind::Post); }

int lPoll(lua_State *L) {
    lua_Integer id = luaL_checkinteger(L, 1);
    pushReqs(L);
    if (lua_rawgeti(L, -1, id) != LUA_TTABLE) {
        lua_pushliteral(L, "fail");
        lua_pushliteral(L, "");
        lua_pushliteral(L, "unknown");
        return 3;
    }
    int e = lua_gettop(L);
    lua_getfield(L, e, "st");
    lua_getfield(L, e, "text");
    lua_getfield(L, e, "err");
    if (!lua_tostring(L, -1) || !*lua_tostring(L, -1)) lua_pop(L, 1), lua_pushnil(L);
    lua_getfield(L, e, "status");
    return 4;
}

int lCancel(lua_State *L) {
    lua_Integer id = luaL_checkinteger(L, 1);
    for (int i = 0; i < cartnet::SLOTS; ++i)
        if (slotId[i] == (uint32_t)id) cartnet::cancel(i), slotId[i] = 0;
    pushReqs(L);
    lua_pushnil(L);
    lua_rawseti(L, -2, id);
    return 0;
}

int lSources(lua_State *L) {
    lua_Integer id = luaL_checkinteger(L, 1);
    pushReqs(L);
    if (lua_rawgeti(L, -1, id) != LUA_TTABLE || lua_getfield(L, -1, "src") != LUA_TTABLE) lua_newtable(L);
    return 1;
}

int lOnline(lua_State *L) {
    // a test run: online only with scripted replies (D142), so it is the same run every time
    lua_pushboolean(L, cartnet::test() ? cartnet::scripted() : net::enabled() && hal::wifiConnected());
    return 1;
}

const Fn NET[] = {
    {"net.chat", lChat, "net.chat({messages = {...}, max = 512, search = false})",
     "和设备上配好的模型对话（cart.cfg 的 [net] 要写 chat = deepseek），立刻返回一个编号，回复在之后的拍里用 net.poll 取。"
     "messages 是 {role = \"system\"|\"user\"|\"assistant\", content = \"...\"} 的列表（写成 JSON 最多 8 KB）；max 是回复最多的 token 数（1~4096，缺省 512）。"
     "回复是流式的：net.poll 的 text 是到目前为止拼好的文字（思考过程不给卡带）。"
     "search = true 时模型可以自己上网搜（DeepSeek 的联网搜索，不另收费）：搜的时候状态是 search，结束后 net.sources 给出引用的来源；备用服务（qwen）不能搜，search 被忽略。"
     "密钥只发给模型服务自己的网站，卡带拿不到。每张卡带每天最多 100 次（set netchats <次数> 可改），用量记在 /saves/<卡带>/net.log。",
     "local id = net.chat{messages = {{role = \"user\", content = \"今天去哪玩？\"}}, max = 200}  -- 只有一个表时可省括号"},
    {"net.get", lGet, "net.get(url, {headers = {...}})",
     "GET 一个网址，立刻返回编号。只能是 https，而且网站要写在 cart.cfg 的 [net] hosts 里（不在里面的返回 denied）；不带设备上的任何密钥。"
     "headers 可省（最多 8 个，一共 500 字节以内）。回复的正文（最多 8 KB）在 net.poll 的 text 里，是 JSON 时用 json.decode 读。",
     "local id = net.get(\"https://news.example.com/today.json\")"},
    {"net.post", lPost, "net.post(url, body, {headers = {...}})",
     "POST 一个字符串（最多 8 KB）到网址，规则同 net.get。没写 Content-Type 时按 application/json 发。",
     "local id = net.post(\"https://api.example.com/score\", json.encode({best = 12}))"},
    {"net.poll", lPoll, "net.poll(id)",
     "一个请求现在怎么样：返回 st, text, err, status。st 是 wait（排队：肥鱼或别的请求正在用网络）、run（进行中，text 是到目前为止的文字）、"
     "search（模型在上网搜）、done（完成，text 是全部）或 fail（err 说为什么：no-wifi denied busy limit too-big timeout http connect tls protocol …；"
     "too-big 时已收到的 8 KB 保留在 text 里）。status 是 HTTP 状态码。结果在拍与拍之间才更新，同一拍里不会变（D24）。"
     "完成的请求只保留最近 8 个的结果，更早的返回 fail、unknown。",
     "local st, text, err = net.poll(id)"},
    {"net.cancel", lCancel, "net.cancel(id)", "不要这个请求了：还在进行就停下，它的结果也一起丢掉。", "net.cancel(id)"},
    {"net.sources", lSources, "net.sources(id)",
     "联网搜索（net.chat 的 search = true）引用的来源：{{title = \"...\", url = \"...\"}, ...}，最多 8 条；没有时是空表。标题太长时截短、末尾带 …",
     "for _, s in ipairs(net.sources(id)) do print(s.title, s.url) end"},
    {"net.online", lOnline, "net.online()",
     "现在有没有连上 Wi-Fi（不发请求）。测试运行（run --ticks）不联网：有 --net 脚本时是 true，没有时是 false。", "if not net.online() then msg = \"她今天待在家里\" end"},
};

bool netOpen(lua_State *L, char *, int) {
    nextId = 1;
    memset(slotId, 0, sizeof slotId);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, REQS);
    return true;
}
void netClose() {
    cartnet::stop();   // before Lua frees the strings the requests read
    memset(slotId, 0, sizeof slotId);
}

// the tick boundary: what each request got since, into its entry
struct Into {
    lua_State *L;
    int entry;
};
void piece(void *ctx, char kind, const char *a, size_t an, const char *b, size_t bn) {
    Into &in = *static_cast<Into *>(ctx);
    lua_State *L = in.L;
    if (kind == 'T') {
        lua_getfield(L, in.entry, "text");
        lua_pushlstring(L, a, an);
        lua_concat(L, 2);
        lua_setfield(L, in.entry, "text");
    } else if (kind == 'S') {
        if (lua_getfield(L, in.entry, "src") != LUA_TTABLE) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, in.entry, "src");
        }
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, a, an);
        lua_setfield(L, -2, "title");
        lua_pushlstring(L, b, bn);
        lua_setfield(L, -2, "url");
        lua_rawseti(L, -2, (lua_Integer)lua_rawlen(L, -2) + 1);
        lua_pop(L, 1);
    }
}

int drainAll(lua_State *L) {
    bool ended = false;
    pushReqs(L);
    int reqs = lua_gettop(L);
    for (int i = 0; i < cartnet::SLOTS; ++i) {
        if (!slotId[i]) continue;
        if (lua_rawgeti(L, reqs, slotId[i]) != LUA_TTABLE) {   // forgotten meanwhile
            lua_pop(L, 1);
            cartnet::release(i);
            slotId[i] = 0;
            continue;
        }
        Into in{L, lua_gettop(L)};
        cartnet::Now now = cartnet::drain(i, piece, &in);
        lua_pushstring(L, cartnet::stName(now.st));
        lua_setfield(L, in.entry, "st");
        lua_pushstring(L, now.err);
        lua_setfield(L, in.entry, "err");
        if (now.status) {
            lua_pushinteger(L, now.status);
            lua_setfield(L, in.entry, "status");
        }
        if (now.final) {
            cartnet::release(i);
            slotId[i] = 0;
            lua_pushnil(L);
            lua_setfield(L, in.entry, "keep");   // its strings may go now
            ended = true;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    if (ended) trim(L);
    return 0;
}

bool netTick(lua_State *L, char *why, int cap) {
    cartnet::boundary(runMs());
    lua_pushcfunction(L, drainAll);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        snprintf(why, cap, "%s", lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    // a test run: a request is finished before the next update, however long it takes (D24)
    if (cartnet::test() && cartnet::inFlight()) holdFor(HOLD_NET);
    else releaseFor(HOLD_NET);
    return true;
}

}  // namespace

extern const Pack NET_PACK, JSON_PACK;
const Pack NET_PACK = {"net", "联网",
                       "cart.cfg 里有 [net] 一节的卡带才有（D141）。第一次运行时设备列出它要访问的网站，人允许了才联网（记在 /saves/<卡带>/net.ok，"
                       "网站变了再问）；拒绝时卡带照常运行，请求都返回 denied。\n\n"
                       "```\n[net]\nhosts = api.example.com, news.example.com   # net.get / net.post 能访问的网站（https，最多 6 个）\n"
                       "chat = deepseek                               # net.chat 用设备上的哪个模型服务（不写就不能用 net.chat）\n```\n\n"
                       "所有请求都是异步的：发出去立刻返回一个编号，卡带照常每拍运行，结果在之后的拍里用 net.poll 取。"
                       "实际发送和肥鱼的请求排队共用一条连接（她正在请求时状态是 wait）。限制：同时最多 2 个请求在途（多的返回 busy），"
                       "每分钟最多 6 个（limit），回复最多 8 KB 文字（too-big），请求体最多 8 KB。卡带不运行时不联网。"
                       "联网卡带运行时，游戏块里先留出 26 KB 给联网（TLS）和 3 KB 的接收缓冲，Lua 能用的内存相应少一些。\n\n"
                       "测试运行（run --ticks）不联网：加 --net <目录> 时第 n 个请求的回复读自 <目录>/<n>.http（整段 HTTP 回复，流式的模型回复是 SSE），"
                       "每个请求在下一拍之前完成，所以同样的脚本每次结果一样；不加时请求都返回 no-wifi。",
                       NET, sizeof NET / sizeof NET[0], false, netOpen, netClose, netTick};
const Pack JSON_PACK = {"json", "JSON 读写", "每张卡带都有。和 net 包一起用：net.chat 的消息、net.get 读回的数据都是 JSON。", JSON,
                        sizeof JSON / sizeof JSON[0], true, nullptr, nullptr, nullptr};

}  // namespace fy::run
