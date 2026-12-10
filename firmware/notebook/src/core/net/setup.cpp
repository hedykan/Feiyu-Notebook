#include "net.h"
#include "../mem/mem.h"
#include "setup.h"
#include "../limits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../app/app.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/os.h"
#include "../task/tasks.h"
#include "../ui/i18n.h"
#include "wifi.h"

namespace fy::setup {

void closing();

namespace {

constexpr int SCAN = 12;

std::atomic<uint8_t> st{(uint8_t)State::Off};
std::atomic<bool> stopAsked{false};
Shown sh;
hal::ScanEntry scan[SCAN];
int nscan = 0;
uint32_t lastRequest = 0;

struct Key {
    const char *id, *secret, *zh, *en;
    const char *label() const { return tr(zh, en); }
};
// the notebook's keys (D31): DeepSeek organises, answers and searches; Qwen hears
const Key KEYS[] = {{"deepseek", "deepseek.key", "DeepSeek（整理、对话、搜索）", "DeepSeek (notes, answers, search)"},
                    {"qwen", "qwen.key", "Qwen（语音识别）", "Qwen (speech to text)"}};

// The page: one file, its script asks /api/state and posts "a=b&c=d" bodies as text/plain (the web
// server then hands them over as they are). Keys are written only: the page shows their last four.
const char PAGE[] = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Feiyu Notebook</title>
<style>
:root{--bg:#1f1f1f;--card:#181818;--line:#2b2b2b;--text:#cccccc;--dim:#9d9d9d;--acc:#0078d4;--warn:#f48771}
*{box-sizing:border-box}body{margin:0;font:16px/1.5 system-ui,-apple-system,sans-serif;background:var(--bg);color:var(--text)}
main{max-width:520px;margin:0 auto;padding:16px}h1{font-size:20px;margin:4px 0 12px}h2{font-size:16px;margin:0 0 8px;color:var(--acc)}
section{background:var(--card);border:1px solid var(--line);border-radius:12px;padding:14px;margin-bottom:14px}
label{display:block;color:var(--dim);font-size:14px;margin:8px 0 4px}
input,select{width:100%;padding:10px;border-radius:8px;border:1px solid var(--line);background:#111;color:var(--text);font-size:16px}
button{padding:10px 16px;border:0;border-radius:8px;background:var(--acc);color:#fff;font-size:16px;font-weight:600;margin-top:10px}
button.ghost{background:transparent;color:var(--dim);border:1px solid var(--line)}
.row{display:flex;justify-content:space-between;align-items:center;padding:6px 0;border-bottom:1px solid var(--line)}
.row:last-child{border-bottom:0}.dim{color:var(--dim);font-size:14px}.msg{min-height:22px;color:var(--acc);font-size:14px}.err{color:var(--warn)}
#done{width:100%;padding:14px;font-size:18px}
</style></head><body><main>
<h1 data-t="title"></h1>
<section><h2>Wi-Fi</h2><div id="nets"></div>
<label for="ssid" data-t="net"></label><select id="ssid"></select>
<input id="ssid2" style="margin-top:6px">
<label for="pw" data-t="pw"></label><input id="pw" type="password" autocomplete="off">
<button onclick="saveWifi()" data-t="saveNet"></button> <button class="ghost" onclick="rescan()" data-t="rescan"></button>
<div class="msg" id="wmsg"></div><div class="dim" data-t="later"></div></section>
<section><h2 data-t="keys"></h2><div id="keys"></div><div class="msg" id="kmsg"></div></section>
<button id="done" onclick="done()" data-t="done"></button><div class="msg" id="dmsg"></div>
</main><script>
const L={zh:{title:'肥鱼笔记本 · 设置',net:'网络',pw:'密码',saveNet:'保存这个网络',rescan:'重新扫描',later:'保存后不会马上切换：点最下面的「完成」，笔记本再去连。',keys:'密钥',done:'完成',
 manual:'或手动输入网络名',pwHint:'开放网络留空',del:'删除',none:'还没有保存的网络',pick:'选择附近的网络…',open:'（开放）',isSet:'已设置 …',notSet:'未设置',paste:'粘贴新的密钥',save:'保存',
 needNet:'先选或输入网络名',saved:'已保存',scanning:'扫描中…',bye:'好了，笔记本关掉热点，改过设置会重启一下再去连 Wi-Fi。这个页面可以关掉了。'},
 en:{title:'Feiyu Notebook · Settings',net:'Network',pw:'Password',saveNet:'Save this network',rescan:'Scan again',later:'Nothing changes until you tap Done below: then the notebook joins.',keys:'Keys',done:'Done',
 manual:'or type a network name',pwHint:'empty for an open network',del:'Remove',none:'No networks saved yet',pick:'Pick a network nearby…',open:' (open)',isSet:'set …',notSet:'not set',paste:'paste a new key',save:'Save',
 needNet:'Pick or type a network first',saved:'Saved',scanning:'Scanning…',bye:'Done: the notebook closed its hotspot; with settings changed it restarts, then joins Wi-Fi. You can close this page.'}};
let t=L.zh;
const $=i=>document.getElementById(i);
const enc=o=>Object.entries(o).map(([k,v])=>k+'='+encodeURIComponent(v)).join('&');
async function post(p,o){const r=await fetch(p,{method:'POST',headers:{'Content-Type':'text/plain'},body:enc(o)});return r.json()}
function esc(s){return s.replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
async function load(){const s=await (await fetch('/api/state')).json();t=L[s.lang]||L.zh;document.documentElement.lang=s.lang;
 document.querySelectorAll('[data-t]').forEach(e=>e.textContent=t[e.dataset.t]);document.title=t.title;$('ssid2').placeholder=t.manual;$('pw').placeholder=t.pwHint;
 $('nets').innerHTML=s.networks.length?s.networks.map(n=>'<div class="row"><span>'+esc(n)+'</span><button class="ghost" onclick="forget(\''+encodeURIComponent(n)+'\')">'+t.del+'</button></div>').join(''):'<div class="dim">'+t.none+'</div>';
 $('ssid').innerHTML='<option value="">'+t.pick+'</option>'+s.scan.map(n=>'<option value="'+esc(n.ssid)+'">'+esc(n.ssid)+(n.open?t.open:'')+'  '+n.rssi+' dBm</option>').join('');
 $('keys').innerHTML=s.keys.map(k=>'<label for="k_'+k.id+'">'+esc(k.label)+' <span class="dim">'+(k.set?t.isSet+esc(k.tail):t.notSet)+'</span></label><input id="k_'+k.id+'" autocomplete="off" placeholder="'+t.paste+'"><button onclick="saveKey(\''+k.id+'\')">'+t.save+'</button>').join('')}
async function saveWifi(){const ssid=$('ssid2').value.trim()||$('ssid').value;if(!ssid){$('wmsg').textContent=t.needNet;return}
 const r=await post('/api/wifi',{ssid,password:$('pw').value});$('wmsg').className='msg'+(r.ok?'':' err');$('wmsg').textContent=r.ok?t.saved+' '+ssid:r.why;if(r.ok){$('pw').value='';$('ssid2').value='';load()}}
async function forget(n){await post('/api/forget',{ssid:decodeURIComponent(n)});load()}
async function rescan(){$('wmsg').textContent=t.scanning;await post('/api/scan',{});$('wmsg').textContent='';load()}
async function saveKey(id){const v=$('k_'+id).value.trim();const r=await post('/api/key',{id,value:v});$('kmsg').className='msg'+(r.ok?'':' err');$('kmsg').textContent=r.ok?t.saved:r.why;if(r.ok){$('k_'+id).value='';load()}}
async function done(){await post('/api/done',{});$('dmsg').textContent=t.bye}
load();
</script></body></html>)HTML";

// "a=b&c=d" -> the value of key (URL-decoded), "" when absent
void field(const char *body, const char *key, char *out, int cap) {
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *p = body; p && *p;) {
        const char *amp = strchr(p, '&');
        size_t n = amp ? (size_t)(amp - p) : strlen(p);
        if (n > kl && p[kl] == '=' && !strncmp(p, key, kl)) {
            int k = 0;
            for (size_t i = kl + 1; i < n && k < cap - 1; ++i) {
                char c = p[i];
                if (c == '+') c = ' ';
                else if (c == '%' && i + 2 < n) {
                    char h[3] = {p[i + 1], p[i + 2], 0};
                    c = (char)strtol(h, nullptr, 16);
                    i += 2;
                }
                out[k++] = c;
            }
            out[k] = 0;
            return;
        }
        p = amp ? amp + 1 : nullptr;
    }
}

struct Buf : fs::TextOut {   // a reply built in a fixed buffer
    char *b;
    size_t cap, n = 0;
    Buf(char *buf, size_t c) : b(buf), cap(c) { b[0] = 0; }
    void write(const char *s, size_t k) override {
        if (n + k >= cap) k = cap - 1 - n;
        memcpy(b + n, s, k);
        n += k;
        b[n] = 0;
    }
};

char reply[2048];

void note(const char *what) {
    snprintf(sh.last, sizeof sh.last, "%s", what);
    sh.lastAt = hal::ms();
    app().invalidate();
    logs::put(logs::OUT, "setup: %s", what);
}

void ok(hal::WebRes &res, bool good, const char *why = "") {
    Buf o(reply, sizeof reply);
    o.str(good ? "{\"ok\":true}" : "{\"ok\":false,\"why\":");
    if (!good) o.json(why), o.str("}");
    res.type = "application/json";
    res.body = reply;
}

void state(hal::WebRes &res) {
    Buf o(reply, sizeof reply);
    char names[wifi::SLOTS][wifi::SSID_LEN];
    int n = wifi::saved(names, wifi::SLOTS);
    o.str("{\"lang\":"), o.json(langCode()), o.str(",\"networks\":[");
    for (int i = 0; i < n; ++i) {
        if (i) o.str(",");
        o.json(names[i]);
    }
    o.str("],\"scan\":[");
    for (int i = 0; i < nscan; ++i) {
        if (i) o.str(",");
        o.str("{\"ssid\":"), o.json(scan[i].ssid), o.fmt(",\"rssi\":%d,\"open\":%s}", scan[i].rssi, scan[i].open ? "true" : "false");
    }
    o.str("],\"keys\":[");
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; ++i) {
        char v[200];
        int l = fs::secret(KEYS[i].secret, v, sizeof v);
        if (i) o.str(",");
        o.str("{\"id\":"), o.json(KEYS[i].id), o.str(",\"label\":"), o.json(KEYS[i].label());
        o.fmt(",\"set\":%s,\"tail\":", l > 0 ? "true" : "false");
        o.json(l >= 4 ? v + l - 4 : "");   // the last four characters: which key it is, not the key
        o.str("}");
        memset(v, 0, sizeof v);
    }
    o.str("]}");
    res.type = "application/json";
    res.body = reply;
}

// The hotspot's memory (D56): with Wi-Fi up the heap has ~17 KB, the hotspot, its DHCP, DNS and the
// web server take ~14 KB and a phone's WPA2 handshake more (measured: 3.3 KB left, phones could not
// join). TLS is idle meanwhile, so its region is lent to the heap: after the scan (the radio's own
// memory is taken by then, outside it) and the hotspot is up (what it keeps too) until it is closed, then taken back before Wi-Fi
// is joined. Not taken back (something the setup made still sits in it): the device restarts, once
// no recording is under way.
std::atomic<bool> changed{false};   // a network or a key saved or removed this time (D58)

void lendTls() {
    // no connection open (requests run on this task: none is under way), nothing of TLS in the region
    if (!net::dropKept() || mem::arena(mem::TLS).used()) return;
    hal::tlsRegion(false);
    if (!mem::lend(mem::TLS)) hal::tlsRegion(true);
}

// once no recording is under way (60 s at most), and the log line is on the card
void restartSoon() {
    for (int i = 0; i < 600 && hal::micBusy() > 0; ++i) os::sleepMs(100);
    os::sleepMs(1500);
    hal::restart();
}

void reclaimTls() {
    if (!mem::lent(mem::TLS)) return;
    if (mem::reclaim(mem::TLS)) {
        hal::tlsRegion(true);
        return;
    }
    logs::put(logs::ERR, "setup: the TLS region could not be taken back (free %d, largest %d): restarting", hal::freeHeap(),
              hal::heapLargest());
    restartSoon();
}

void job(const char *) {
    stopAsked = false;
    st = (uint8_t)State::Starting;
    app().invalidate();
    nscan = hal::wifiScan(scan, SCAN);   // before the hotspot: the page lists the networks around
    snprintf(sh.ssid, sizeof sh.ssid, "FEIYU-%04X", hal::chipTail());
    snprintf(sh.pass, sizeof sh.pass, "%08u", (unsigned)(hal::random32() % 100000000u));
    sh.clients = 0, sh.last[0] = 0;
    changed = false;
    // the hotspot first, then the lend: what it keeps while it is up (its interface, its DHCP) is
    // made outside the region, so the region comes back whole once the rest is closed
    bool up = hal::apStart(sh.ssid, sh.pass, sh.ip, sizeof sh.ip);
    if (up) lendTls();
    if (!up || !hal::webStart(handle, nullptr)) {
        st = (uint8_t)State::Failed;
        memset(sh.pass, 0, sizeof sh.pass);
        hal::webStop();
        hal::apStop();
        reclaimTls();
        wifi::hold(false);
        logs::put(logs::ERR, "setup: the hotspot did not start");
        app().invalidate();
        return;
    }
    logs::put(logs::OUT, "setup: hotspot %s on %s", sh.ssid, sh.ip);
    st = (uint8_t)State::On;
    lastRequest = hal::ms();
    app().invalidate();
    while (!stopAsked && hal::ms() - lastRequest < IDLE_MS) {
        hal::webPoll();
        int c = hal::apClients();
        if (c != sh.clients) sh.clients = c, app().invalidate();
        os::sleepMs(5);
    }
    hal::webStop();
    hal::apStop();
    memset(sh.pass, 0, sizeof sh.pass);
    // something saved: a clean start with it (D58): the heap whole again, Wi-Fi and the keys read
    // anew; nothing saved: the region back, no restart
    if (changed) {
        st = (uint8_t)State::Restarting;
        app().invalidate();
        logs::put(logs::OUT, "setup: settings saved: restarting");
        restartSoon();   // on the desktop it returns: joined as below
    }
    reclaimTls();
    wifi::hold(false);
    st = (uint8_t)State::Joining;
    app().invalidate();
    char why[112];
    if (!wifi::connect(why, sizeof why)) logs::put(logs::OUT, "setup: Wi-Fi after setup: %s", why);
    st = (uint8_t)State::Off;
    app().invalidate();
}

}  // namespace

const char *stateName(State s) {
    static const char *const N[] = {"off", "starting", "on", "joining", "restarting", "failed"};
    return N[(int)s];
}

void start() {
    State s = state();
    if (s == State::Starting || s == State::On) return;
    // a join under way (up to 12 s for each saved network) gives up now and none starts: the hotspot
    // opens at once, even while a wrong network is tried again and again (D57)
    wifi::hold(true);
    if (!tasks::feiyu(job, "")) st = (uint8_t)State::Failed, wifi::hold(false);
}

// closing shows at once (the screen, and the desktop harness, which waits for the setup once it is no
// longer serving the page)
void closing() {
    stopAsked = true;
    uint8_t on = (uint8_t)State::On;
    st.compare_exchange_strong(on, (uint8_t)State::Joining);
}

void stop() { closing(); }

State state() { return (State)st.load(); }
const Shown &shown() { return sh; }

void joinCode(char *out, int cap) {
    // WIFI:T:WPA;S:<ssid>;P:<password>;; (neither has a character to escape: FEIYU-XXXX, digits)
    snprintf(out, cap, "WIFI:T:WPA;S:%s;P:%s;;", sh.ssid, sh.pass);
}

void pageUrl(char *out, int cap) { snprintf(out, cap, "http://%s/", sh.ip[0] ? sh.ip : "192.168.4.1"); }

void handle(const hal::WebReq &rq, hal::WebRes &res, void *) {
    lastRequest = hal::ms();
    const char *p = rq.path, *body = rq.body ? rq.body : "";
    bool post = !strcmp(rq.method, "POST");
    char a[wifi::SSID_LEN + 8], b[limits::SECRET + 2], why[112];   // b: one more, so a longer key is seen
    if (!post && (!strcmp(p, "/") || !strcmp(p, "/index.html"))) {
        res.body = PAGE, res.len = sizeof PAGE - 1;
        return;
    }
    if (!post && !strcmp(p, "/api/state")) return state(res);
    if (post && !strcmp(p, "/api/wifi")) {
        field(body, "ssid", a, sizeof a);
        field(body, "password", b, sizeof b);
        bool good = wifi::save(a, b, why, sizeof why);
        memset(b, 0, sizeof b);
        if (good) {
            char m[64];
            snprintf(m, sizeof m, tr("Wi-Fi %.32s 已保存", "Wi-Fi %.32s saved"), a);
            note(m);
            changed = true;
        }
        return ok(res, good, why);
    }
    if (post && !strcmp(p, "/api/forget")) {
        field(body, "ssid", a, sizeof a);
        bool good = wifi::forget(a);
        if (good) {
            char m[64];
            snprintf(m, sizeof m, tr("Wi-Fi %.32s 已删除", "Wi-Fi %.32s removed"), a);
            note(m);
            changed = true;
        }
        return ok(res, good, "no such network");
    }
    if (post && !strcmp(p, "/api/key")) {
        field(body, "id", a, sizeof a);
        field(body, "value", b, sizeof b);
        const Key *k = nullptr;
        for (auto &e : KEYS)
            if (!strcmp(e.id, a)) k = &e;
        size_t n = strlen(b);
        bool good = false;
        if (!k) snprintf(why, sizeof why, "unknown key");
        else if (n > (size_t)limits::SECRET) snprintf(why, sizeof why, tr("密钥最长 %d 个字符", "A key is %d characters at most"), limits::SECRET);
        else if (n < 16 || strchr(b, ' ')) snprintf(why, sizeof why, "%s", tr("这不像一个密钥（16 个字符以上，不含空格）", "That is not a key (16 characters or more, no spaces)"));
        else {
            fs::Result r = fs::setSecret(k->secret, b, n);
            good = r.ok();
            if (!good) snprintf(why, sizeof why, "%s", r.why);
        }
        memset(b, 0, sizeof b);
        if (good) {
            char m[64];
            snprintf(m, sizeof m, tr("%s 密钥已保存", "%s key saved"), k->label());
            note(m);
            changed = true;
        }
        return ok(res, good, why);
    }
    if (post && !strcmp(p, "/api/scan")) {
        nscan = hal::wifiScan(scan, SCAN);
        return ok(res, true);
    }
    if (post && !strcmp(p, "/api/done")) {
        note(tr("手机点了完成", "The phone said done"));
        closing();
        return ok(res, true);
    }
    // anything else (a phone's connectivity check, a mistyped address): the page (captive portal)
    static char to[40];
    pageUrl(to, sizeof to);
    res.code = 302, res.body = to;
}

}  // namespace fy::setup
