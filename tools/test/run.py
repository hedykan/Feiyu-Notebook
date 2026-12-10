#!/usr/bin/env python3
"""Desktop scenarios for the notebook (docs/04 §1, the desktop tier): the harness with scripted
replies (nb fake) instead of the network, each scenario on a fresh card, checked from the card's
files and the console. Every check names the intents it stands for (docs/03).

    python3 tools/test/run.py            the scenarios
    python3 tools/test/run.py --accept   the acceptance (G-11): features done with keys alone
"""
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.path.join(ROOT, "build", "notebook-desktop")
WORK = os.path.join(ROOT, "build", "test")
results = []   # (ok, intents, what, detail)


def check(ok, intents, what, detail=""):
    results.append((bool(ok), intents, what, detail))
    print(("PASS" if ok else "FAIL"), intents, what, "" if ok else detail)


class Card:
    def __init__(self, name):
        self.dir = os.path.join(WORK, name)
        if os.path.isdir(self.dir):
            shutil.rmtree(self.dir)
        os.makedirs(os.path.join(self.dir, "card", "feiyu-notebook", "tmp"))
        self.out = ""

    def path(self, p):   # a file tree path ("/saves/nb/x") on the desktop card
        return os.path.join(self.dir, "card", "feiyu-notebook", p.lstrip("/"))

    def put(self, p, data):
        f = self.path(p)
        os.makedirs(os.path.dirname(f), exist_ok=True)
        with open(f, "wb") as h:
            h.write(data.encode() if isinstance(data, str) else data)

    def reply(self, name, items):
        self.put("/tmp/" + name, json.dumps({"items": items}, ensure_ascii=False))
        return "/tmp/" + name

    def wav(self, name, seconds, freq=440):
        n = int(16000 * seconds)
        pcm = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * freq * i / 16000))) for i in range(n))
        hdr = b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 1, 1, 16000, 32000, 2, 16)
        self.put("/tmp/" + name, hdr + b"data" + struct.pack("<I", len(pcm)) + pcm)
        return "/tmp/" + name

    def run(self, script):
        p = subprocess.run([BIN], input=script.encode(), cwd=self.dir, capture_output=True, timeout=300,
                           env=dict(os.environ, FY_CARD="card"))
        self.out = p.stdout.decode("utf-8", "replace")
        return self.out

    def read(self, p):
        try:
            with open(self.path(p), encoding="utf-8") as h:
                return h.read()
        except FileNotFoundError:
            return None

    def entries(self):
        out = self.run("nb list\n")
        rows = {}
        for line in out.splitlines():
            if line.startswith("NB entry "):
                kv = dict(re.findall(r"(\w+)=(\S*)", line))
                rows[int(kv["seq"])] = kv
        return rows

    def page(self, script=""):
        out = self.run(script + "wait 100\nread /sys/page\n")
        lines = []
        for l in out.splitlines():   # a long line goes on in lines starting "+ "
            if l.startswith("| {"):
                lines.append(l[2:])
            elif l.startswith("+ ") and lines:
                lines[-1] += l[2:]
        return [json.loads(l) for l in lines]

    def vault(self):
        """every file of the vault: relative path -> text"""
        base = self.path("/saves/nb")
        files = {}
        for d, _, names in os.walk(base):
            for n in names:
                f = os.path.join(d, n)
                with open(f, encoding="utf-8") as h:
                    files[os.path.relpath(f, base)] = h.read()
        return files


DATE = "nb date 2026-12-08 18:32:05\n"


def obsidian_problems(card):
    """G-02: the vault as Obsidian reads it"""
    v = card.vault()
    bad = []
    blocks = {}
    for rel, text in v.items():
        if rel.startswith("日志/"):
            for b in re.findall(r"^### .* \^(\d{8}-\d{6})$", text, re.M):
                if (rel, b) in blocks:
                    bad.append(f"{rel}: block ^{b} twice")
                blocks[(rel, b)] = True
    for rel, text in v.items():
        if not rel.startswith("笔记/"):
            continue
        m = re.match(r"---\n(.*?)\n---\n", text, re.S)
        if not m:
            bad.append(f"{rel}: no frontmatter")
            continue
        keys = {}
        for line in m.group(1).splitlines():
            k, _, val = line.partition(": ")
            keys[k] = val
        for k in ("创建", "来源", "分类", "标签", "整理"):
            if k not in keys:
                bad.append(f"{rel}: frontmatter lacks {k}")
        if not re.fullmatch(r"\[[^\[\]]*\]", keys.get("标签", "")):
            bad.append(f"{rel}: 标签 is not a list: {keys.get('标签')}")
        for target in re.findall(r"\[\[([^\]]+)\]\]", text):
            path, _, block = target.partition("#^")
            if path + ".md" not in v:
                bad.append(f"{rel}: link to a missing file {target}")
            elif block and (path + ".md", block) not in blocks:
                bad.append(f"{rel}: link to a missing block {target}")
        for line in text.splitlines():
            if line.startswith("- [") and not line.startswith("- [[") and not re.match(r"- \[ \] \S", line):
                bad.append(f"{rel}: a todo not in - [ ] form: {line}")
    return bad


def snapshot(card):
    return {k: v for k, v in card.vault().items()}


def prefix_kept(before, after):
    """G-04: every file written before is the start of what it is now"""
    return [k for k, v in before.items() if k not in after or not after[k].startswith(v)]


# ---------------------------------------------------------------------------------------- scenarios
def s_split():
    c = Card("split")
    said = "今天三件事：收件箱要按天分组；明天给物业打电话问停车位；对了刚看到一句话『少即是多』"
    w = c.wav("a.wav", 1.0)
    r = c.reply("r.json", [
        {"to": "新建", "title": "收件箱按天分组", "category": "项目", "tags": ["肥鱼笔记本"], "body": "收件箱要按天分组。", "todos": [], "related": []},
        {"to": "新建", "title": "给物业打电话", "category": "待办", "tags": [], "body": "给物业打电话问停车位。",
         "todos": [{"text": "给物业打电话问停车位", "date": "2026-12-09"}], "related": []},
        {"to": "新建", "title": "少即是多", "category": "摘录", "tags": ["句子"], "body": "刚看到一句话：『少即是多』", "todos": [], "related": []}])
    c.run(DATE + f"nb fake asr {said}\nnb fake llm {r}\nnb inject {w}\nawait nb\n")
    e = c.entries().get(1, {})
    check(e.get("state") == "d", "G-14 G-05", "a recording with three things is organised", str(e))
    v = c.vault()
    notes = sorted(k for k in v if k.startswith("笔记/"))
    check(notes == ["笔记/待办/给物业打电话.md", "笔记/摘录/少即是多.md", "笔记/项目/收件箱按天分组.md"], "G-14", "three notes, one per thing, each in its category", str(notes))
    check("『少即是多』" in v.get("笔记/摘录/少即是多.md", ""), "G-14", "the quote is kept word for word")
    check("- [ ] 给物业打电话问停车位 📅 2026-12-09" in v.get("笔记/待办/给物业打电话.md", ""), "G-02", "the todo is an Obsidian task with its date")
    log = v.get("日志/2026-12/2026-12-08.md", "")
    check(log.count(said) == 1, "G-03", "the words are in the day's log once, as said", log)
    check("### 18:32 · 语音 ^20261208-183205" in log, "G-02 G-03", "the log block is marked for links")
    top = sorted({k.split("/")[0] for k in v})
    check(top == ["分类.md", "日志", "笔记"], "G-01", "the vault holds only the table, logs and notes", str(top))
    check(not any("agent" in k or k.endswith(".pcm") for k in v), "G-01", "nothing of the inbox is in the vault")
    p = obsidian_problems(c)
    check(not p, "G-02", "the vault opens in Obsidian as it is", "; ".join(p))
    check(not any("新建《" in t or "按住侧键" in t for t in v.values()), "G-10", "no line of hers in notes or logs")
    return c


def s_same_thing():
    c = s_split()
    before = snapshot(c)
    r1 = c.reply("r1.json", [{"to": "收件箱按天分组", "title": "", "category": "", "tags": [], "body": "每天一个折叠块，最新的在上面。", "todos": [], "related": []}])
    r2 = c.reply("r2.json", [{"to": "收件箱按天分组", "title": "", "category": "", "tags": [], "body": "空的那天不显示。",
                              "todos": [{"text": "试一下折叠块", "date": ""}], "related": ["少即是多"]}])
    c.run("nb date 2026-12-08 20:15:02\nnb type 收件箱那个再补一句，每天一个折叠块\n"
          f"nb fake llm {r1}\nawait nb\nnb date 2026-12-08 20:40:00\nnb type 还有空的那天不显示\nnb fake llm {r2}\nawait nb\n")
    after = c.vault()
    note = after.get("笔记/项目/收件箱按天分组.md", "")
    check(note.count("## 补充 · ") == 2, "G-14", "two more pieces about one thing end in that one note", note)
    check("来源：[[日志/2026-12/2026-12-08#^20261208-201502]]" in note, "G-03", "each added piece links to its own words")
    check(sorted(k for k in after if k.startswith("笔记/")) == sorted(k for k in before if k.startswith("笔记/")), "G-14", "no new note for the same thing")
    kept = prefix_kept(before, after)
    check(not kept, "G-04", "what was written before is the start of every file (only added to)", str(kept))
    log = after.get("日志/2026-12/2026-12-08.md", "")
    check("补充到 [[笔记/项目/收件箱按天分组]]" in log, "G-03", "the log says where its words went")
    check("- [[笔记/摘录/少即是多]]" in note, "G-02", "a related note from the list is linked")
    check(not obsidian_problems(c), "G-02", "still opens in Obsidian", "; ".join(obsidian_problems(c)))


def s_checks():
    c = s_split()
    before = snapshot(c)
    bad = c.reply("bad.json", [{"to": "新建", "title": "缺正文", "category": "想法", "tags": [], "body": "", "todos": [], "related": []}])
    fixed = c.reply("fix.json", [{"to": "一篇不存在的笔记", "title": "表外分类的一条", "category": "随便造的类", "tags": ["a b", "c,d"],
                                  "body": "## 模型加的标题\n正文第一段。\n---\n正文第二段。", "todos": [{"text": "", "date": "明天"}],
                                  "related": ["不存在", "收件箱按天分组"]}])
    c.run(DATE + f"nb type 测试校验\nnb fake llm {bad}\nawait nb\n")
    e = c.entries().get(2, {})
    check(e.get("state") == "o" and e.get("tries") == "1", "G-07 G-09", "a reply missing a body is sent back and counted", str(e))
    check(not prefix_kept(before, c.vault()) and len(c.vault()) == len(before) + 0, "G-07", "a refused reply writes no note")
    c.run(f"nb fake llm {fixed}\nnb run\nawait nb\n")
    v = c.vault()
    note = v.get("笔记/未分类/表外分类的一条.md")
    check(note is not None, "G-09 G-14", "a category not in the table becomes 未分类; a 'to' not in the list makes a new note", str(sorted(v)))
    note = note or ""
    check("## 模型加的标题" not in note and "模型加的标题" in note and "\n---\n正文" not in note, "G-09", "headings and rules the model added come out as plain text", note)
    check("[[笔记/项目/收件箱按天分组]]" in note and "不存在" not in note, "G-09", "only related notes from the list are kept")
    check("标签: [ab, cd]" in note, "G-02 G-09", "tags are made YAML-safe", note)
    check("- [ ]" not in note, "G-09", "a todo without words is dropped")
    check(not os.path.isdir(c.path("/saves/nb/笔记/随便造的类")), "G-14", "the model cannot make a category")


def s_bare_todo():
    # what the device's model did with a one-line todo: no body, the words in todos only
    c = s_split()
    r = c.reply("todo.json", [{"to": "新建", "title": "买猫粮", "category": "待办", "tags": [], "body": "",
                               "todos": [{"text": "买猫粮", "date": "2026-12-09"}], "related": []}])
    c.run(DATE + f"nb type 明天买猫粮\nnb fake llm {r}\nawait nb\n")
    e = c.entries().get(2, {})
    check(e.get("state") == "d", "G-07 G-09", "a bare todo (no body) is organized, not sent back", str(e))
    note = c.vault().get("笔记/待办/买猫粮.md") or ""
    check("- [ ] 买猫粮 📅 2026-12-09" in note and "\n---\n\n## 待办" in note, "G-04", "the note is its todo list alone", note)
    # and a new note without a title: named after the start of what it says, not sent back
    r = c.reply("untitled.json", [{"to": "新建", "title": "", "category": "生活", "tags": [], "body": "周末去海边走走。顺便买束花",
                                   "todos": [], "related": []}])
    c.run(DATE + f"nb type 周末去海边走走\nnb fake llm {r}\nawait nb\n")
    e = c.entries().get(3, {})
    check(e.get("state") == "d" and "笔记/生活/周末去海边走走.md" in c.vault(), "G-07 G-09",
          "a new note the model left untitled is named after its first words", str(e) + " " + str(sorted(c.vault())))


def s_fail_three():
    c = s_split()
    before = snapshot(c)
    c.put("/tmp/x1.json", "not json at all")
    c.put("/tmp/x2.json", '{"items":[]}')
    c.put("/tmp/x3.json", '{"items":[{"title":"没有去处","category":"想法","body":"正文"}]}')
    c.run(DATE + "nb type 这条会失败\nnb fake llm /tmp/x1.json\nawait nb\nnb fake llm /tmp/x2.json\nnb run\nawait nb\n"
          "nb fake llm /tmp/x3.json\nnb run\nawait nb\nnb run\nawait nb\n")
    e = c.entries().get(2, {})
    check(e.get("state") == "f" and e.get("tries") == "3", "G-07", "three failed attempts: failed, visible in the inbox, not tried again", str(e))
    v = c.vault()
    check("这条会失败" in v.get("日志/2026-12/2026-12-08.md", ""), "G-03", "a failed entry's words are still in the log")
    check(sorted(k for k in v if k.startswith("笔记/")) == sorted(k for k in before if k.startswith("笔记/")), "G-07", "failures leave no note behind")
    page = c.page("go inbox\n")
    check(any(n.get("key") == "inbox.2" and "失败" in n.get("label", "") for n in page), "G-07", "the inbox shows the failure")


def s_rollback():
    c = s_split()
    before = snapshot(c)
    c.put("/saves/nb/笔记/知识", "a file where a folder should be: writing into it fails")
    r = c.reply("r.json", [
        {"to": "新建", "title": "回滚一", "category": "想法", "tags": [], "body": "一", "todos": [], "related": []},
        {"to": "收件箱按天分组", "title": "", "category": "", "tags": [], "body": "二", "todos": [], "related": []},
        {"to": "新建", "title": "回滚三", "category": "知识", "tags": [], "body": "三", "todos": [], "related": []}])
    c.run(DATE + f"nb type 写到一半失败\nnb fake llm {r}\nawait nb\n")
    e = c.entries().get(2, {})
    check(e.get("state") == "o" and e.get("tries") == "1", "G-07", "a write failing half way counts as a failed attempt", str(e))
    v = c.vault()
    check("笔记/想法/回滚一.md" not in v, "G-07", "the note made before the failure is taken away")
    check(v.get("笔记/项目/收件箱按天分组.md") == before.get("笔记/项目/收件箱按天分组.md"), "G-07 G-04", "the note added to is cut back to what it was")


def s_offline_order():
    c = Card("offline")
    w = [c.wav(f"w{i}.wav", 0.6) for i in range(5)]
    c.run(DATE + "".join(f"nb inject {x}\n" for x in w) + "await nb\n")
    e = c.entries()
    check(len(e) == 5 and all(x["state"] == "a" for x in e.values()), "G-05", "without a network five recordings wait in the inbox", str(e))
    script = ""
    for i in range(5):
        r = c.reply(f"r{i}.json", [{"to": "新建", "title": f"第{i + 1}条", "category": "想法", "tags": [], "body": f"内容{i + 1}", "todos": [], "related": []}])
        script += f"nb fake asr 第{i + 1}条录音\nnb fake llm {r}\nnb run\nawait nb\n"
    c.run(DATE + script)
    e = c.entries()
    check(len(e) == 5 and all(x["state"] == "d" for x in e.values()), "G-05", "once there is a network they are all organised, nobody pressing anything", str(e))
    log = c.vault().get("日志/2026-12/2026-12-08.md", "")
    order = [int(x) for x in re.findall(r"第(\d)条录音", log)]
    check(order == [1, 2, 3, 4, 5], "G-05", "in the order they were said", str(order))


def s_pieces():
    c = Card("pieces")
    w = [c.wav(f"p{i}.wav", 0.8) for i in range(3)]
    r = c.reply("r.json", [{"to": "新建", "title": "三段", "category": "想法", "tags": [], "body": "三段话", "todos": [], "related": []}])
    c.run(DATE + "nb piece 1000\n" + f"nb inject {' '.join(w)}\n" + "nb fake asr 第一段。\nnb fake asr 第二段。\nnb fake asr 第三段。\n"
          f"nb fake llm {r}\nnb run\nawait nb\n")
    e = c.entries().get(1, {})
    check(e.get("segs") == "3" and e.get("ms") == "2400", "G-06", "a long recording is cut into pieces (1 s here, 2 min on the device)", str(e))
    check(c.read("/agent/nb/000001.text") == "第一段。第二段。第三段。", "G-06", "the pieces' words joined in order, none lost or twice", str(c.read("/agent/nb/000001.text")))
    check(e.get("state") == "d", "G-06", "and organised")


def s_keys_record():
    c = Card("record")
    c.run(DATE + "nbkey g0 down\nwait 1500\nnbkey g0 up\nawait nb\nnbkey hold on\nkey tab\nwait 1200\nnbkey hold off\nawait nb\nkey tab\nawait nb\n")
    out = c.out
    e = c.entries()
    check(len(e) == 2 and all(x["state"] == "a" and int(x["ms"]) >= 900 for x in e.values()), "G-11", "holding G0 or Tab records; letting go keeps it", str(e))
    check("NB rec dropped" in out, "G-11", "a tap is not kept (录音太短)")
    page = c.page("nbkey hold on\nkey tab\nwait 300\n")
    check(any(n.get("key") == "rec.state" for n in page), "G-10 G-11", "the recording sheet shows while held")


# ---------------------------------------------------------------------------------------- 肥鱼 (scripted DeepSeek)
def sse(step):
    """one scripted model reply: ("sh", "nb note 1") is a tool call, a plain string a spoken reply"""
    def chunk(delta, finish=None):
        c = {"id": "x", "object": "chat.completion.chunk", "model": "scripted",
             "choices": [{"index": 0, "delta": delta, **({"finish_reason": finish} if finish else {})}]}
        return "data: " + json.dumps(c, ensure_ascii=False) + "\n\n"
    out = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n"
    if isinstance(step, tuple):
        a = step[1] if isinstance(step[1], dict) else {"command": step[1]}   # ("edit", {path, old, new}) or ("sh", "nb ...")
        args = json.dumps({"why": "测试", **a}, ensure_ascii=False)
        out += chunk({"tool_calls": [{"index": 0, "id": "call_0", "type": "function", "function": {"name": step[0], "arguments": ""}}]})
        for i in range(0, len(args), 12):
            out += chunk({"tool_calls": [{"index": 0, "function": {"arguments": args[i:i + 12]}}]})
        out += chunk({}, "tool_calls")
    else:
        out += chunk({"content": step}) + chunk({}, "stop")
    return out + "data: [DONE]\n\n"


def her(card, name, steps):
    """her replies, one per request, in a directory for FY_NET; the script starts with her key"""
    d = os.path.join(card.dir, name)
    os.makedirs(d, exist_ok=True)
    for i, st in enumerate(steps, 1):
        if isinstance(st, dict):   # a plain JSON reply (the search API)
            b = json.dumps(st, ensure_ascii=False).encode()
            st_ = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n" % len(b) + b.decode()
        else:
            st_ = sse(st)
        with open(os.path.join(d, f"{i}.http"), "w", encoding="utf-8") as h:
            h.write(st_)
    return d


def talk_run(card, net, script):
    p = subprocess.run([BIN], input=('secret set deepseek.key "sk-scripted"\n' + script).encode(), cwd=card.dir,
                       capture_output=True, timeout=300, env=dict(os.environ, FY_CARD="card", **({"FY_NET": net} if net else {})))
    card.out = p.stdout.decode("utf-8", "replace")
    return card.out


def says(out):
    return [l[4:] for l in out.splitlines() if l.startswith("SAY ")]


def s_her_note():
    # a voice note goes to her; she notes it (nb note) and says what became of it
    c = Card("her_note")
    w = c.wav("a.wav", 1.0)
    r = c.reply("r.json", [{"to": "新建", "title": "买牛奶", "category": "待办", "tags": [], "body": "",
                            "todos": [{"text": "买牛奶", "date": "2026-12-09"}], "related": []}])
    net = her(c, "net", [("sh", "nb note 1"), "记下了：新建《买牛奶》。"])
    out = talk_run(c, net, DATE + f"nb fake asr 明天买牛奶\nnb fake llm {r}\nnb inject {w}\nawait nb\n")
    e = c.entries().get(1, {})
    check("NB given seq=1" in out, "G-15", "a voice entry is handed to 肥鱼", out[-600:])
    check(e.get("state") == "d" and "笔记/待办/买牛奶.md" in c.vault(), "G-15 G-14", "she notes it with nb note: logged and organised", str(e))
    check(any("记下了" in x for x in says(out)), "G-10 G-15", "and says so", str(says(out)))
    win = c.read("/agent/window.jsonl") or ""
    check("[语音 条目=1 说于 18:32" in win, "G-15", "her question carries the entry and when it was said", win[:300])
    reqs = re.findall(r"NETREQ \d+ .*", out)
    check(len(reqs) == 2 and all("json=ok" in q for q in reqs), "G-15", "two requests, both well-formed JSON", str(reqs))
    home = [n.get("label", "") for n in c.page("wait 300\ngo feiyu\nwait 300\n") if n.get("key", "").startswith("feiyu.")]
    check(any(x in home for x in ("你：明天买牛奶", "你（语音）：明天买牛奶")) and not any("条目=" in x for x in home) and any(x.startswith("肥鱼：记下了") for x in home), "G-15 G-10",
          "her page shows what was said (without the entry's head) and her reply", str(home))


def s_guide():
    # what is not set up shows on the home page's line (D53), until it is; sys help / check / set
    c = Card("guide")
    def status(script=""):
        nodes = c.page(script + "go home\nwait 300\nwait 300\n")
        return next((n.get("label", "") for n in nodes if n.get("key") == "today.status"), None)
    check(status() == "Fn+S 去设置：先连 Wi-Fi、填两个密钥", "G-26", "a new card: the home line says Fn+S, Wi-Fi and the keys", str(status()))
    c.run('secret set wifi.ssid "测试网络"\nsecret set wifi.password "pw-test-only"\n')
    check(status() == "Fn+S 去设置：填两个密钥", "G-26", "Wi-Fi saved: the keys are what is left")
    c.run('secret set deepseek.key "sk-test-only"\n')
    check(status() == "Fn+S 去设置：缺通义千问密钥（语音转文字）", "G-26", "one key: says which one is missing", str(status()))
    nodes = c.page("go settings\nwait 300\n")
    labels = {n.get("key"): n.get("label", "") for n in nodes}
    check(labels.get("settings.llmkey") == "DeepSeek 密钥：已填" and labels.get("settings.asrkey") == "通义千问密钥：没填", "G-26",
          "settings shows whether each key is filled", str(labels))
    out = c.run("wait 300\nsys check\n")
    check("| DeepSeek 密钥（整理、对话、搜索）：已填" in out and "| 通义千问密钥（语音转文字）：没填" in out and "OK needs-setup" in out, "G-27",
          "sys check: which keys are filled, and that something is left", out[-500:])
    check("测试网络" not in out and "sk-test-only" not in out and "pw-test-only" not in out, "G-27", "sys check never gives a network's name or a key")
    c.run('secret set qwen.key "sk-test-only"\n')
    st = status()
    check(st is not None and not st.startswith("Fn+S"), "G-26", "all set: the line is hers again", str(st))
    out = c.run("sys help\nsys help 密钥\nsys help 二维码\n")
    check("OK topics=11" in out and "| 密钥：两个密钥是什么、去哪填" in out, "G-27", "sys help lists the topics", out[:400])
    check("qwen.key" in out and "| （联网）" in out, "G-27", "sys help <topic>, or a word in it", out[-600:])
    out = c.run("sys set brightness 3\nsys set\nsys set wifi.password x\nsys set qwen.key x\n")
    check("OK brightness=3" in out and "| brightness=3（0～10）" in out, "G-27", "sys set changes a plain setting and lists them")
    check(out.count("ERR refused") == 2, "G-27", "Wi-Fi and keys are refused (the person fills them in)", out[-400:])
    net = her(c, "net", [("sh", "sys check"), "都设置好了。"])
    out = talk_run(c, net, DATE + "wait 2500\nask 设置好了吗\nawait nb\nwait 500\n")
    win = c.read("/agent/window.jsonl") or ""
    check("OK ready" in win, "G-27", "she runs sys check (a front command, from her task)", win[-400:])


def s_organise_net():
    # organising over the (scripted) network (docs/11): the request is sent as it is built, the reply
    # lands over the words; a 500 first (its body elsewhere), the retry sends the same words again
    c = Card("organise_net")
    items = [{"to": "新建", "title": "买猫粮", "category": "待办", "tags": [], "body": "",
              "todos": [{"text": "买猫粮", "date": "2026-12-09"}], "related": []}]
    d = os.path.join(c.dir, "net")
    os.makedirs(d, exist_ok=True)
    err = json.dumps({"error": {"message": "busy"}}).encode()
    ok = json.dumps({"choices": [{"message": {"content": json.dumps({"items": items}, ensure_ascii=False)}}]}, ensure_ascii=False).encode()
    for i, (st, b) in enumerate((("500 Internal Server Error", err), ("200 OK", ok)), 1):
        with open(os.path.join(d, f"{i}.http"), "wb") as h:
            h.write(b"HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n" % (st.encode(), len(b)) + b)
    out = talk_run(c, d, DATE + "nb type 明天买猫粮，\"两袋\"\nawait nb\n")
    reqs = re.findall(r"NETREQ \d+ .*", out)
    check(len(reqs) == 2 and all("length=ok" in q and "json=ok" in q for q in reqs), "G-14", "the request is sent as it is built: its length and JSON are right, twice", str(reqs))
    e = c.entries().get(1, {})
    check(e.get("state") == "d" and "笔记/待办/买猫粮.md" in c.vault(), "G-14", "the retry after a 500 organises it (the words were not overwritten)", str(e) + out[-400:])


def s_her_open():
    # words to her ("打开…"): dropped from the notes, and the note opened on screen
    c = s_split()
    before = snapshot(c)
    w = c.wav("b.wav", 1.0)
    net = her(c, "net", [("sh", "nb drop [语音 条目=2] 打开收件箱那篇"), ("sh", "nb find 收件箱"), ("sh", "nb open 笔记/项目/收件箱按天分组.md"), "打开了。"])
    out = talk_run(c, net, DATE + f"nb fake asr 打开收件箱那篇\nnb inject {w}\nawait nb\nwait 300\nread /sys/page\n")
    e = c.entries().get(2, {})
    check(e.get("state") == "d" and e.get("her") == "1", "G-15", "an instruction to her is not noted (nb drop)", str(e))
    her_did = c.read("/agent/nb/000002.her") or ""
    check("> nb find 收件箱" in her_did and "> nb open 笔记/项目/收件箱按天分组.md" in her_did and "肥鱼：打开了。" in her_did
          and "nb drop" not in her_did, "G-24", "what she did with it is kept beside the entry (D39)", her_did)
    rows = [n.get("label", "") for n in c.page("nb show inbox\nwait 300\n") if n.get("key", "").startswith("inbox.2")]
    check(rows and rows[0] == "对肥鱼 打开收件箱那篇", "G-24", "the inbox lists the words said to her, marked 对肥鱼", str(rows))
    body = next((n.get("label", "") for n in c.page("nb show inbox\nwait 300\nkey enter\nwait 400\n") if n.get("key") == "text.body"), "")
    check("对肥鱼" in body and "打开收件箱那篇" in body and "—— 肥鱼做了 ——" in body and "肥鱼：打开了。" in body,
          "G-24", "the entry page shows the words, then what she did", body[:400])
    check("打开收件箱那篇" not in c.vault().get("日志/2026-12/2026-12-08.md", ""), "G-15 G-03", "and not in the day's log")
    check(not prefix_kept(before, c.vault()) and len(c.vault()) == len(before), "G-04", "the vault is as it was")
    win = c.read("/agent/window.jsonl") or ""
    check("笔记/项目/收件箱按天分组.md｜" in win, "G-15", "nb find gives her the note's path and start", win[-400:])
    nodes = []
    for l in out.splitlines():
        if l.startswith("| {"):
            try:
                nodes.append(json.loads(l[2:]))
            except ValueError:
                pass
    title = next((n.get("label", "") for n in nodes if n.get("key") == "text.title"), "")
    check("收件箱按天分组" in title, "G-15 G-11", "nb open shows the note on screen", title)


def s_her_web():
    # a question about the world: she searches (nb web, DeepSeek's search API) and answers from it
    c = Card("her_web")
    hits = {"results": [{"rerank_score": 2.1, "title": "上海天气预报\n今天", "url": "https://example.com/sh",
                         "snippet": "x", "summary": "上海今天多云，8 到 14 度。" * 20},
                        {"title": "第二条", "url": "https://example.com/2", "summary": "第二条摘要"}]}
    net = her(c, "net", [("sh", "nb web 上海 今天 天气"), hits, "上海今天多云，8 到 14 度。"])
    out = talk_run(c, net, DATE + "wait 2500\nask 上海今天天气怎么样\nawait nb\nwait 500\n")
    reqs = re.findall(r"NETREQ \d+ (\S+ \S+)", out)
    check(len(reqs) == 3 and "/v1/tools/search" in reqs[1], "G-16", "nb web goes to DeepSeek's search API", str(reqs) + out[-500:])
    win = c.read("/agent/window.jsonl") or ""
    check("1. 上海天气预报 今天｜https://example.com/sh｜上海今天多云" in win and "2. 第二条｜https://example.com/2｜第二条摘要" in win,
          "G-16", "she gets one line per result: title, address, summary", win[-600:])
    check(win.count("上海今天多云，8 到 14 度。") < 20, "G-16", "a long summary is cut")
    check(any("多云" in x for x in says(out)), "G-16 G-10", "and answers from it", str(says(out)))


def s_her_tick():
    # on a note, she is asked to tick a todo: she edits the note, the note page shows it ticked (D28)
    c = s_split()
    rel = "笔记/待办/给物业打电话.md"
    old = "- [ ] 给物业打电话问停车位 📅 2026-12-09"
    net = her(c, "net", [("edit", {"path": "/saves/nb/" + rel, "old": old, "new": "- [x] 给物业打电话问停车位 📅 2026-12-09 ✅ 2026-12-08"}), "勾好了。"])
    out = talk_run(c, net, DATE + f"wait 2500\nnb open {rel}\nwait 400\nask 把这条勾掉\nawait nb\nwait 600\nread /sys/page\n")
    note = c.read("/saves/nb/" + rel) or ""
    check("- [x] 给物业打电话问停车位 📅 2026-12-09 ✅ 2026-12-08" in note and old not in note, "G-15 G-17", "she ticks the todo in the note", note[-300:])
    win = c.read("/agent/window.jsonl") or ""
    check("用户在看：笔记 /saves/nb/" + rel in win, "G-15", "her question says which note the person is on", win[:400])
    check("界面语言：中文" in win, "G-20", "and the language to answer in")
    body = ""
    for l in out.splitlines():
        if l.startswith("| {") and '"text.body"' in l:
            body = l
    check("[x] 给物业打电话问停车位" in body or "[x] 给物业" in out.split("read /sys/page")[-1], "G-17", "the note page shows it ticked (read again)", body[:300])


def s_her_todos():
    # nb todos: the todos not ticked, as the home page has them, for her (D42)
    c = s_split()
    c.put("/saves/nb/笔记/生活/周末.md", "---\n分类: 生活\n---\n- [ ] 买菜\n- [x] 洗车 ✅ 2026-12-07\n- [ ] 交电费 📅 2026-12-08\n")
    with open(c.path("/agent/nb/index.txt"), "a", encoding="utf-8") as h:
        h.write("生活\t周末\t买菜\n")
    out = c.run("nb todos\n")
    lines = [l for l in out.splitlines() if "｜" in l and not l.startswith(">")]
    check(lines == ["2026-12-08｜交电费｜笔记/生活/周末.md", "2026-12-09｜给物业打电话问停车位｜笔记/待办/给物业打电话.md", "无日期｜买菜｜笔记/生活/周末.md"],
          "G-15 G-17", "nb todos: dated first, earliest first, then the undated; ticked ones left out", str(lines) + out[-300:])
    check("todos=3" in out, "G-15", "and the count")
    win = ""
    net = her(c, "net", [("sh", "nb todos"), "今天要交电费（已过期），还要给物业打电话。"])
    talk_run(c, net, DATE + "wait 2500\nask 今天有什么要做的\nawait nb\nwait 300\n")
    win = c.read("/agent/window.jsonl") or ""
    check("2026-12-08｜交电费｜笔记/生活/周末.md" in win, "G-15", "she gets them when asked what is to do", win[-400:])


def s_her_undecided():
    # she answers without deciding: the entry is noted all the same (nothing said is lost)
    c = Card("her_undecided")
    w = c.wav("a.wav", 1.0)
    r = c.reply("r.json", [{"to": "新建", "title": "周末爬山", "category": "生活", "tags": [], "body": "周末去爬山。", "todos": [], "related": []}])
    net = her(c, "net", ["好的。"])
    c_out = talk_run(c, net, DATE + f"nb fake asr 周末去爬山\nnb fake llm {r}\nnb inject {w}\nawait nb\n")
    e = c.entries().get(1, {})
    check(e.get("state") == "d" and e.get("logged") == "1" and "笔记/生活/周末爬山.md" in c.vault(), "G-15 G-05",
          "what she left undecided is noted by default", str(e) + c_out[-300:])


def s_her_offline():
    # no Wi-Fi: she says so at once, the entry is logged and waits to be organised like any other (G-05)
    c = Card("her_offline")
    w = c.wav("a.wav", 1.0)
    r = c.reply("r.json", [{"to": "新建", "title": "离线一条", "category": "想法", "tags": [], "body": "离线时说的。", "todos": [], "related": []}])
    out = talk_run(c, None, DATE + f"nb fake asr 离线时说的\nnb fake llm {r}\nnb inject {w}\nawait nb\n")
    e = c.entries().get(1, {})
    check(e.get("state") == "d" and "笔记/想法/离线一条.md" in c.vault(), "G-05 G-15", "she cannot be reached: the entry is noted", str(e))
    check(any("未联网，联网后我会开始处理" in x for x in says(out)), "G-10", "and she says why", str(says(out)))


def s_ask_offline():
    # asked with no network: she says she will start once online, and does, without being asked again (D40)
    c = Card("ask_offline")
    net = her(c, "net", ["在的，有什么事？"])
    out = talk_run(c, net, DATE + "net off\nwait 2500\nask 你在吗\nwait 800\nnet on\nwait 22000\nwait 800\n")
    s = says(out)
    check(len(s) == 2 and "未联网，联网后我会开始处理" in s[0] and s[1] == "在的，有什么事？", "G-10", "kept offline, answered once online", str(s) + out[-400:])
    log = c.read("/agent/chat.log") or ""
    check(log.count("你在吗") == 1, "G-10", "the question is in her chat once", log[-400:])


def s_her_pose():
    # 大肥鱼's pose follows what she does (D46): her step, the inbox's work, the network
    c = Card("her_pose")
    def pose(arg=""):
        m = re.findall(r"OK pose=(\w+)", c.run("wait 300\nnb pose " + arg + "\n"))
        return m[-1] if m else None
    steps = [("第 2 步 · sh nb web 今天天气", "walk"), ("第 1 步 · read /saves/nb/笔记/a.md", "read"), ("第 1 步 · sh nb find 爬山", "read"),
             ("第 1 步 · sh nb todos", "read"), ("第 3 步 · edit /saves/nb/笔记/a.md", "work"), ("第 2 步 · sh nb note 3", "work"),
             ("第 2 步 · sh nb show home", "wave"), ("第 4 步 · 已暂停", "sit"), ("第 1 步 · 思考", "think")]
    got = [(p, pose(p)) for p, _ in steps]
    check(all(g == w for (_, g), (_, w) in zip(got, steps)), "G-25", "each kind of step has its pose", str(got))
    idle = pose()
    check(idle in ("idle", "sit", "wave", "hop", "float", "rice", "sleep"), "G-25", "idle, she plays (sit / wave / hop ...)", str(idle))
    m = re.findall(r"OK pose=(\w+)", c.run(DATE + "net off\nwait 2500\nask 你在吗\nwait 800\nnb pose\n"))
    check(m[-1:] == ["sleep"], "G-25", "a question waiting for the network: asleep", str(m))


# ---------------------------------------------------------------------------------------- acceptance
def accept():
    c = s_split()
    nodes = c.page("go inbox\n")
    check(any(n.get("key") == "inbox.1" for n in nodes), "G-11", "the inbox lists the entry")
    # type a note with keys alone
    c.run(DATE + "go inbox\nwait 200\nkey n\n" + "".join(f"key {ch}\n" for ch in "hello") + "key enter\nawait nb\n")
    e = c.entries().get(2, {})
    check(e.get("src") == "k" and e.get("logged") == "1", "G-11", "N, typing, Enter: a typed note is taken down and logged", str(e))
    # open the result, then a note
    nodes = c.page("go inbox\nwait 300\nkey down\nkey enter\n")
    body = next((n.get("label", "") for n in nodes if n.get("key") == "text.body"), "")
    check("笔记/项目/收件箱按天分组" in body and "原文" in body, "G-11", "Enter on an entry shows its words and notes", body[:200])
    rowl = next((n.get("label", "") for n in c.page("go inbox\nwait 300\n") if n.get("key") == "inbox.1"), "")
    check(not re.match(r"\d\d-\d\d", rowl) and re.match(r"(\d\d-\d\d \d\d:\d\d|#1) · ", body), "G-11", "the lists show no time; the entry page does", rowl[:40] + " | " + body[:40])
    nodes = c.page("go inbox\nwait 300\nkey down\nkey enter\nwait 300\nkey 1\n")
    body = next((n.get("label", "") for n in nodes if n.get("key") == "text.body"), "")
    check("收件箱要按天分组" in body and "---" in body, "G-11", "a number key opens that note", body[:200])
    # back from the note: the entry again (its own words, not the note's), then the inbox
    nodes = c.page("go inbox\nwait 300\nkey down\nkey enter\nwait 300\nkey 1\nwait 300\nkey back\nwait 300\n")
    title = next((n.get("label", "") for n in nodes if n.get("key") == "text.title"), "")
    body = next((n.get("label", "") for n in nodes if n.get("key") == "text.body"), "")
    check(title.startswith("第") and "原文" in body and "---" not in body, "G-11", "` from a note goes back to its entry, showing the entry", title + " | " + body[:120])
    nodes = c.page("go inbox\nwait 300\nkey down\nkey enter\nwait 300\nkey 1\nwait 300\nkey back\nwait 300\nkey back\nwait 300\n")
    check(any(n.get("key", "").startswith("inbox.") for n in nodes), "G-11", "and ` again goes back to the inbox")
    # the vault's folders down to a note
    nodes = c.page("go inbox\nkey o\nwait 200\nkey down\nkey down\nkey enter\nwait 200\nkey enter\nwait 200\nkey enter\n")
    title = next((n.get("label", "") for n in nodes if n.get("key") == "text.title"), "")
    check(title.endswith(".md"), "G-11", "O, folders, Enter: a note opens from the vault", str([n.get("key") for n in nodes]))
    # a new category with keys alone
    nodes = c.page("go inbox\nkey o\nwait 200\nkey c\nwait 200\nkey n\nkey A\nkey I\nkey enter\nwait 300\n")
    cats = [n.get("label") for n in nodes if n.get("key", "").startswith("cats.") and n.get("role") == "item"]
    check("AI" in cats and "- AI" in (c.read("/saves/nb/分类.md") or ""), "G-11 G-14", "C, N, a name, Enter: a category is added", str(cats))
    # the keys help and home
    nodes = c.page("go inbox\nkey fn+h\n")
    check(any(n.get("key") == "keys" for n in nodes), "G-11", "Fn+H shows the page's keys")
    nodes = c.page("go dir\nkey fn+m\n")
    check(any(n.get("key") == "today.status" for n in nodes), "G-11", "Fn+M goes back to the home page (今天)")
    # the home page: I / O / N open the pages, ` comes back down to her
    for k, want in (("i", "inbox."), ("o", "dir."), ("n", "type")):
        nodes = c.page(f"wait 300\nkey {k}\nwait 300\n")
        check(any(n.get("key", "").startswith(want) for n in nodes), "G-11", f"{k.upper()} on the home page opens {want.rstrip('.')}",
              str([n.get("key") for n in nodes])[:200])
    nodes = c.page("wait 300\nkey i\nwait 300\nkey down\nkey enter\nwait 300\nkey back\nwait 300\nkey back\nwait 300\n")
    check(any(n.get("key") == "today.status" for n in nodes), "G-11", "` page by page back down to 今天")
    # 今天: the todos not ticked, Enter opens the note
    nodes = c.page("wait 300\n")
    todo = [n.get("label", "") for n in nodes if n.get("key", "").startswith("today.todo.")]
    check(any("给物业打电话问停车位" in t and "2026-12-09" in t for t in todo), "G-17", "今天 lists the todos not ticked, with their dates", str(todo))
    nodes = c.page("wait 300\nkey enter\nwait 400\n")
    title = next((n.get("label", "") for n in nodes if n.get("key") == "text.title"), "")
    check("给物业打电话" in title, "G-17", "Enter on a todo opens its note", title)
    # her page: Tab tapped opens it over the page you are on, tapped again closes it; words said end on it
    tap = "key tab\nwait 300\n"   # pressed and let go at once: a tap
    nodes = c.page("go inbox\nwait 300\n" + tap)
    check(any(n.get("key") == "feiyu.status" for n in nodes), "G-18", "Tab tapped on the inbox opens her page", str([n.get("key") for n in nodes])[:200])
    nodes = c.page("go inbox\nwait 300\n" + tap + tap)
    check(any(n.get("key", "").startswith("inbox.") for n in nodes) and not any(n.get("key") == "feiyu.status" for n in nodes),
          "G-18", "tapped again it closes, the inbox is there as it was")
    # let go, the recording ends its last chunk, closes the microphone and writes it: ~0.45 s on the device
    out = c.run("go inbox\nwait 300\nnbkey hold on\nkey tab\nwait 1200\nnbkey hold off\nwait 1000\nread /sys/page\n")
    check('"feiyu.status"' in out and "NB rec done" in out, "G-18", "held, it records; let go, her page shows what she does")
    check("NB rec dropped" in c.run(DATE + "go inbox\nwait 300\n" + tap) and "录音太短" not in c.run("nb status\n"), "G-18", "a tap is not a recording and says nothing")
    # portrait: the arrows turn with the screen (left edge down: , is down, / up, ; left, . right)
    def selected(nodes):
        items = [n for n in nodes if n.get("key", "").startswith("inbox.") and n.get("role") == "item"]
        return next((i for i, n in enumerate(items) if "selected" in str(n.get("flags", "")) or n.get("selected")), None), len(items)
    nodes = c.page("nb tilt 1 0\nwait 1200\ngo inbox\nwait 300\nkey left\nwait 100\n")
    check(selected(nodes)[0] == 1, "G-16 G-11", "portrait: the left arrow key (now pointing down) moves down the list", str(selected(nodes)))
    nodes = c.page("nb tilt 1 0\nwait 1200\ngo inbox\nwait 300\nkey down\nwait 100\n")
    check(selected(nodes)[0] == 0, "G-16 G-11", "portrait: the down arrow key (now pointing right) does not", str(selected(nodes)))
    s_keys_record()
    s_portrait()
    s_settings()
    s_wake()
    s_links()


def s_settings():
    # settings (D30), the phone setup (D31), English (D32)
    c = s_split()
    def route(out):
        m = re.findall(r'\| \{"route":"(\w+)"', out)
        return m[-1] if m else ""
    def label(out, key):
        m = re.findall(r'"key":"' + re.escape(key) + r'","role":"\w+","label":"([^"]*)"', out)
        return m[-1] if m else ""
    out = c.run("go inbox\nwait 300\nkey fn+s\nwait 300\nread /sys/page\n")
    check(route(out) == "settings" and "中文" in label(out, "settings.lang"), "G-19", "Fn+S on any page opens settings", route(out))
    out = c.run("wait 300\nkey fn+s\nwait 200\nkey enter\nwait 300\nkey back\nwait 400\nread /sys/page\n")
    todo = label(out, "today.todo.0")
    check('"lang":"en"' in out and " due 2026-12-09" in todo and "收件箱" not in out.split("read /sys/page")[-1].split('"today.status"')[0], "G-20",
          "English: the pages' words change at once (what was taken down earlier keeps its words)", todo)
    out = c.run("wait 300\nkey fn+s\nwait 200\nkey down\nkey down\nkey right\nwait 200\nread /sys/page\n")
    check(label(out, "settings.light").endswith("8 / 10"), "G-19", "brightness: right turns it up", label(out, "settings.light"))
    out = c.run("wait 300\nkey fn+s\nwait 200\nkey down\nkey enter\nwait 200\nread /sys/page\n")
    check("锁横屏" in label(out, "settings.turn") or "跟着重力" in label(out, "settings.turn"), "G-19 G-16", "the screen's turn changes there too", label(out, "settings.turn"))
    phone = "wait 300\nkey fn+s\nwait 200\nkey down\nkey down\nkey down\nkey enter\nwait 800\n"
    out = c.run(phone + "read /sys/page\nphone req GET /api/state\nwait 300\nphone stop\nwait 500\n")
    check(label(out, "phone.join").startswith("WIFI:T:WPA;S:FEIYU-") and "192.168.4.1" in label(out, "phone.url"), "G-21",
          "the phone page shows the hotspot's code and the page's address", label(out, "phone.join")[:40])
    check('"lang":"zh"' in out and "DeepSeek（整理、对话、搜索）" in out and "PixelLab" not in out, "G-21 G-20", "the phone page asks for the notebook's two keys, in its language")
    out = c.run(phone + "read /sys/page\nkey up\nwait 200\nread /sys/page\nphone stop\nwait 500\n")
    codes = re.findall(r'"key":"phone.code","role":"\w+","label":"(\w+)"', out)
    check(len(codes) >= 2 and codes[0] == "join" and codes[-1] == "page", "G-21", "one code at a time: the hotspot's first, ;. turns to the page's (D56)", str(codes))
    out = c.run(phone + "key back\nwait 600\nphone status\nread /sys/page\n")
    check("PHONE state=on" not in out and route(out) == "settings", "G-21", "` closes the hotspot, back to settings", route(out))
    out = c.run(phone + "key fn+m\nwait 600\nphone status\n")
    check("PHONE state=on" not in out, "G-21", "leaving it any way (Fn+M) closes the hotspot too")
    out = c.run(phone + "phone req POST /api/done\nwait 800\nread /sys/page\n")
    check(route(out) == "settings", "G-21", "done on the phone takes the page away", route(out))
    check("RESTART" not in out, "G-21", "nothing saved: no restart (D58)")
    out = c.run(phone + 'phone req POST /api/wifi ssid=TestNet&password=12345678\nwait 3000\nphone req POST /api/done\nwait 6000\n')
    check("RESTART" in out, "G-21", "a network saved, then done: the device restarts with it (D58)", " / ".join(l for l in out.splitlines() if "PHONE" in l or "ok" in l)[-300:])
    out = c.run("wait 300\nkey fn+s\nwait 200\nkey enter\nwait 200\nkey down\nkey down\nkey down\nkey enter\nwait 800\nphone req GET /api/state\nwait 300\nkey back\nwait 300\nkey up\nkey up\nkey up\nkey enter\nwait 300\nread /sys/page\n")
    check('"lang":"en"' in out and "DeepSeek (notes, answers, search)" in out, "G-21 G-20", "in English the phone page is English")
    check("中文" in label(out, "settings.lang"), "G-19", "and back to 中文")


def s_wake():
    # the screen off (config sleep): G0 wakes it and records at once; a recording keeps it on (D34)
    c = Card("wake")
    out = c.run("set sleep 30s\nwait 31000\nread /sys/status\nnbkey g0 down\nwait 300\nread /sys/status\nnbkey g0 up\nwait 500\n")
    st = re.findall(r"screen (on|off)", out)
    check(st[:1] == ["off"], "G-11", "the screen goes off after the sleep time", str(st))
    check(st[1:2] == ["on"] and "NB rec start" in out, "G-11", "G0 pressed while it is off: the screen on and recording", str(st))
    out = c.run("set sleep 30s\nnbkey g0 down\nwait 31000\nread /sys/status\nnbkey g0 up\nwait 500\n")
    st = re.findall(r"screen (on|off)", out)
    check(st[:1] == ["on"], "G-11", "a recording longer than the sleep time keeps the screen on", str(st))


def s_links():
    # the reading page (D43): a cursor on one line, up / down move it, on a [[link]] it is chosen, Enter follows,
    # ` / Del go back through them;
    # who links here is listed at the end (D38); H goes home but types on a typing page (D36)
    c = s_split()
    c.put("/saves/nb/笔记/项目/周计划.md", "---\n分类: 项目\n---\n# 周计划\n\n先 [[给物业打电话]]，再读 [[笔记/摘录/少即是多]]。\n\n- [[不存在的一篇]]\n")
    with open(c.path("/agent/nb/index.txt"), "a", encoding="utf-8") as h:
        h.write("项目\t周计划\t先给物业打电话\n")
    def page(out):
        lines = []
        for l in out.splitlines():   # a long line goes on in lines starting "+ "
            if l.startswith("| {"):
                lines.append(l[2:])
            elif l.startswith("+ ") and lines:
                lines[-1] += l[2:]
        return [json.loads(l) for l in lines]
    def last(out, key):
        v = ""
        for n in page(out):
            if n.get("key") == key:
                v = n.get("label", "")
        return v
    open_ = "wait 300\nnb open 笔记/项目/周计划.md\nwait 500\n"
    def walk(n, then=""):   # the cursor down n lines, then whatever follows
        return open_ + "key down\n" * n + "wait 100\nread /sys/page\n" + then
    out = c.run(walk(0))
    check(last(out, "text.cursor") == "0" and last(out, "text.link") == "", "G-22", "the cursor starts on the first line, no link chosen", last(out, "text.cursor"))
    out = c.run(open_ + "".join("key down\nwait 50\nread /sys/page\n" for _ in range(7)))
    curs = [n.get("label") for n in page(out) if n.get("key") == "text.cursor"]
    check(curs == [str(i) for i in range(1, 8)], "G-22", "up and down move the cursor one line at a time (D43)", str(curs))
    out = c.run(walk(4))
    check(last(out, "text.link") == "", "G-22", "on a line without a link nothing is chosen", last(out, "text.link"))
    out = c.run(walk(5) + "key enter\nwait 800\nread /sys/page\n")
    title, body = last(out, "text.title"), last(out, "text.body")
    check(title == "给物业打电话.md", "G-22", "on a link line Enter follows its link, given by its title alone", title)
    check("被提到" in body and "[[笔记/项目/周计划]]" in body, "G-23", "the note lists who links to it", body[-120:])
    check("被提到" not in (c.read("/saves/nb/笔记/待办/给物业打电话.md") or ""), "G-23", "and that list is not written into the file")
    out = c.run(walk(4, "key enter\nwait 300\nread /sys/page\n"))
    check(last(out, "text.title") == "周计划.md", "G-22", "Enter on a line without a link stays", last(out, "text.title"))
    out = c.run(walk(5, "key right\nwait 100\nread /sys/page\nkey right\nwait 100\nread /sys/page\n"))
    picks = [n.get("label") for n in page(out) if n.get("key") == "text.link"]
    check(picks == ["给物业打电话", "笔记/摘录/少即是多", "给物业打电话"], "G-22", "two links on one line: left / right switch between them", str(picks))
    out = c.run(walk(5, "key right\nkey enter\nwait 800\nread /sys/page\n"))
    check(last(out, "text.title") == "少即是多.md", "G-22", "a link with its folders opens too", last(out, "text.title"))
    out = c.run(walk(5, "key enter\nwait 800\nkey back\nwait 500\nread /sys/page\nkey back\nwait 500\nread /sys/page\n"))
    titles = [n.get("label") for n in page(out) if n.get("key") == "text.title"]
    curs = [n.get("label") for n in page(out) if n.get("key") == "text.cursor"]
    check(titles[-2:-1] == ["周计划.md"] and curs[-2:-1] == ["5"], "G-22", "` goes back to the note it came from, the cursor where it was", str(titles[-3:]) + str(curs[-3:]))
    check(not any(n.get("key") == "text.title" for n in page(out.split("read /sys/page")[-1])), "G-22", "then leaves the page")
    out = c.run(walk(5, "key enter\nwait 800\nkey del\nwait 500\nread /sys/page\n"))
    check(last(out, "text.title") == "周计划.md", "G-22", "Del goes back too (D43)", last(out, "text.title"))
    out = c.run(walk(5, "key enter\nwait 800\nkey down\nkey down\nkey enter\nwait 800\nread /sys/page\n"))   # ---, 创建, then 来源
    check(last(out, "text.title").startswith("2026-12-") and "^" in last(out, "text.body"), "G-22", "the source link opens the day's log", last(out, "text.title"))
    out = c.run(open_ + "key down\n" * 9 + "wait 100\nread /sys/page\nkey enter\nwait 800\nread /sys/page\n")
    check(last(out, "text.link") == "不存在的一篇" or "没有这篇" in last(out, "text.body"), "G-22", "a link further down: the cursor reaches it", last(out, "text.link"))
    check("没有这篇" in last(out, "text.body"), "G-22", "a link to nothing says so", last(out, "text.body")[:40])
    c.put("/saves/nb/笔记/摘录/长段.md", "很长的一段" * 80 + "\n下一行\n")
    long_ = "wait 300\nnb open 笔记/摘录/长段.md\nwait 500\n"
    out = c.run(long_ + "key down\nwait 50\nread /sys/page\n" + "key down\n" * 60 + "wait 50\nread /sys/page\n")
    curs = [n.get("label") for n in page(out) if n.get("key") == "text.cursor"]
    check(curs[:1] == ["0"] and curs[-1:] == ["1"], "G-22", "a line taller than the screen: down scrolls through it, then the next line (D43)", str(curs))
    out = c.run("wait 300\ngo inbox\nwait 300\nkey h\nwait 300\nread /sys/page\n")
    check(any(n.get("key") == "today.status" for n in page(out)), "G-11", "H goes home from any page")
    out = c.run("wait 300\nkey n\nwait 300\nkey h\nkey i\nwait 200\nread /sys/page\n")
    check(last(out, "type.input").endswith("hi") and not any(n.get("key") == "today.status" for n in page(out)), "G-11", "but on the typing page H is a letter", last(out, "type.input"))


def s_portrait():
    # portrait (D24): the left edge down for half a second turns the screen; Fn+R locks it; flat it stays
    c = Card("portrait")
    def state(out):
        m = re.findall(r"OK imu=\S+ right=\S+ top=\S+ mode=(\d) portrait=(\d)", out)
        return m[-1] if m else None
    out = c.run("nb tilt 1 0\nwait 300\nnb tilt 1 0\n")
    check(state(out) == ("0", "0"), "G-16", "a brief tilt does not turn the screen", str(state(out)))
    out = c.run("nb tilt 1 0\nwait 900\nnb tilt 1 0\n")
    check(state(out) == ("0", "1"), "G-16", "the left edge held down turns it to portrait", str(state(out)))
    nodes = c.page("nb tilt 1 0\nwait 900\n")
    check(any(n.get("key") == "today.status" for n in nodes), "G-16", "the home page in portrait")
    nodes = c.page("nb tilt 1 0\nwait 900\ngo inbox\nwait 300\nkey '\nwait 300\n")
    check(any(n.get("key") == "feiyu.status" for n in nodes), "G-16 G-18", "portrait: ' (the keyboard's right half) opens her page like Tab")
    nodes = c.page("nb tilt 1 0\nwait 900\ngo inbox\nwait 300\nkey o\nwait 300\nkey del\nwait 300\n")
    check(any(n.get("key", "").startswith("inbox.") for n in nodes), "G-16 G-11", "portrait: Del goes back like `")
    out = c.run("nb tilt 1 0\nwait 900\nnb tilt 0 0\nwait 900\nnb tilt 0 0\n")
    check(state(out) == ("0", "1"), "G-16", "lying flat it stays as it is", str(state(out)))
    out = c.run("nb tilt 0 0\nkey fn+r\nwait 300\nkey fn+r\nwait 300\nnb tilt 0 1\nwait 900\nnb tilt 0 1\n"
                "reboot\nnb tilt\nnb tilt 0 0\nkey fn+r\nwait 300\nnb tilt\n")
    st = re.findall(r"OK imu=\S+ right=\S+ top=\S+ mode=(\d) portrait=(\d)", out)
    check(len(st) == 6 and st[2] == ("2", "1"), "G-16", "Fn+R twice: locked in portrait, gravity no longer turns it", str(st))
    check(len(st) == 6 and st[3] == ("2", "1"), "G-16", "the lock is kept over a reboot (NVS)", str(st))
    check(len(st) == 6 and st[5] == ("0", "0"), "G-16", "Fn+R again: gravity again, and flat is landscape", str(st))


def main():
    if not os.path.exists(BIN):
        sys.exit("build the harness first: make desktop")
    if "--accept" in sys.argv:
        accept()
    else:
        for s in (s_split, s_same_thing, s_checks, s_bare_todo, s_fail_three, s_rollback, s_offline_order, s_pieces, s_keys_record,
                  s_guide, s_organise_net, s_her_note, s_her_open, s_her_web, s_her_tick, s_her_todos, s_her_undecided, s_her_offline, s_ask_offline, s_her_pose):
            print("==", s.__name__)
            s()
    bad = [r for r in results if not r[0]]
    print(f"\n{len(results) - len(bad)}/{len(results)} passed")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
