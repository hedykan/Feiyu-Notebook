# Feiyu Notebook (肥鱼笔记本)

![Feiyu Notebook](assets/cover.png)

English · [中文](README.md)

> "Modern notes are dead. If you wonder who killed them, picture the big fat fish dancing on their grave, and not stopping even when the network goes down. Perhaps that is the truth. Introducing Feiyu Notebook. Available now from FEIYU Technology." (just kidding)

A pocket voice notebook for the **M5Stack Cardputer ADV**. The TF card is an Obsidian vault (plain Markdown). Hold the side key G0 or Tab and tell 大肥鱼, "the big fat fish" (the community nickname of DeepSeek, the model behind her), whatever is on your mind: an idea, a todo, a line you just read, several things in one breath. She turns the recording into text, appends the words to the day's log, then splits them into separate notes: something new gets a new note, something you mentioned before is added to its note. It records offline too, and catches up once it is online.

Put the card in a computer and open it with Obsidian as it is: nothing to convert.

> Status: prototype. Everything runs on the device; the acceptance criteria are in [03-原型意图](docs/03-原型意图.md). The documentation is in Chinese for now.

## What it does

| | |
|:--|:--|
| **Say it, it is kept** | Hold G0 / Tab, talk, let go. The recording goes to the inbox first, then is transcribed, logged and organised into notes |
| **One breath, several notes** | "Three things today: …; …; …" becomes three notes, each in its category; todos are Obsidian Tasks (`- [ ] … 📅 date`) |
| **Nothing said is lost** | Your words stay word for word in `日志/<year-month>/<date>.md` (the log); every note links back to its block there |
| **Today** | The home page lists the todos not ticked (dated ones first) and the latest inbox entries |
| **Talk to her** | Tap Tab for her page: ask her to find a note, open one, tick a todo, add one, list what is to do, search the web. Open the inbox entry to see what she did |
| **Links** | In a note ↑↓ choose a `[[link]]`, Enter follows it (a title, a path, or a block in a log), `` ` `` goes back step by step; the notes that mention this one are listed at the end |
| **Offline** | Recording, typing, reading, links and settings need no network; asked while offline she says she will start once online, and does |
| **Landscape / portrait** | Stand it up and the screen turns, the keys move to the keyboard's right half; Fn+R locks the direction |
| **Phone setup** | In Settings (Fn+S) scan a QR code: the phone joins the device's hotspot and a web page takes the Wi-Fi and the keys, no typing on the small keyboard |
| **English / 中文** | The screens and her answers follow the language in Settings |

## Screenshots

Made with the desktop build and made-up notes (`tools/demo/readme_shots.py`); the device shows the same.

| Today | Inbox |
|:--:|:--:|
| ![Today](assets/shots/en/today.png) | ![Inbox](assets/shots/en/inbox.png) |
| **Words to her: what was said, what she did** | **Her page** |
| ![Entry](assets/shots/en/entry.png) | ![Her page](assets/shots/en/feiyu.png) |
| **A note, a link chosen** | **Settings** |
| ![Note](assets/shots/en/note.png) | ![Settings](assets/shots/en/settings.png) |

| Portrait: today | Portrait: a note |
|:--:|:--:|
| ![Portrait today](assets/shots/en/today-portrait.png) | ![Portrait note](assets/shots/en/note-portrait.png) |

The vault's own names stay Chinese in every language: the folders `日志` (logs) and `笔记` (notes), the category table `分类.md`, and the note properties (`创建` created, `来源` source, `分类` category, `标签` tags, `整理` organised by).

## Keys

| On any page | |
|:--|:--|
| Hold G0 / Tab (portrait: `'`) | Talk to her; let go to keep it |
| Tap G0 / Tab (portrait: `'`) | Open / close her page |
| `` ` `` (portrait: Del) | Back |
| H / Fn+M | Home (Today); while typing H is just h |
| I / O / N | Inbox / Notes / Type a note |
| Fn+S | Settings |
| Fn+R | Landscape / portrait / follow gravity |
| Fn+H | The keys of this page |

## On the card

```
/feiyu-notebook/saves/nb/ ← the vault: open it with Obsidian
  分类.md                 ← the category table she files by; edit it as you like
  日志/2026-12/2026-12-09.md
  笔记/<category>/<title>.md
/feiyu-notebook/agent/nb/ ← the inbox (recordings, transcripts, states), outside the vault
```

## Download

- [GitHub Releases](https://github.com/hedykan/FeiyuNotebook/releases): flash the firmware at 0x0 (`esptool --chip esp32s3 write_flash 0x0 feiyu-notebook-<version>-cardputer-adv.bin`), install and upgrade alike, the TF card untouched
- M5Burner: search "Feiyu Notebook"

## The two keys

The firmware holds no keys; enter them on the phone setup page after the first boot (Fn+S → "Phone setup"). Both are needed:

| Key | For | Where |
|:--|:--|:--|
| DeepSeek | organising notes, answers, web search | [DeepSeek Platform](https://platform.deepseek.com) → API Keys → Create API key |
| Qwen (Alibaba Cloud Model Studio, 百炼) | speech to text (qwen3-asr-flash) | [Model Studio console, mainland China](https://bailian.console.aliyun.com) → API-KEY (top right) → Create |

- Both are pay-as-you-go: the account needs a balance (or a new user's free quota); without one the device reports that the call failed.
- **Qwen must be a mainland-China Model Studio key**: the firmware calls `dashscope.aliyuncs.com`. A key from Alibaba Cloud International (Singapore, `dashscope-intl`) does not work there, and speech recognition fails. Support for the international endpoint is planned.
- A key is shown once: copy it straight into the setup page. It is kept in plain text in `/feiyu-notebook/secrets/` on the TF card, so do not lend the card.

## Build and flash

Needs [arduino-cli](https://arduino.github.io/arduino-cli/) with the M5Stack ESP32 boards; the desktop build also needs SDL2 and the M5GFX sources.

```sh
make firmware                     # build the firmware
make flash PORT=/dev/ttyACM0      # flash the Cardputer ADV
make desktop && make test         # desktop build + scenario tests (scripted replies, no network)
make accept                       # key acceptance: every key of every page answers
```

`ESP32_LIBS` and `M5GFX` in the `Makefile` point at local library folders; set them for your machine.

After the first boot press Fn+S for Settings → "Phone setup": scan the first code to join the device's hotspot, the second to open the setup page, then enter the Wi-Fi, a DeepSeek key (notes, answers, search) and a Qwen key (speech to text, qwen3-asr-flash); where to get them: "The two keys" above.

## Documents (Chinese)

| Document | About |
|:--|:--|
| [02-原型设计](docs/02-原型设计.md) | The three parts (inbox → assistant → vault), data formats, flow |
| [03-原型意图](docs/03-原型意图.md) | Acceptance criteria G-01…G-24 |
| [04-测试方案](docs/04-测试方案.md) | Desktop scenarios, key acceptance, device corpus |
| [05-肥鱼Agent](docs/05-肥鱼Agent.md) | Her commands and prompt |
| [06](docs/06-首页与交互重做.md) · [07](docs/07-肥鱼页与笔记操作（草案）.md) · [08](docs/08-设置页、手机扫码、英文界面（草案）.md) · [09](docs/09-链接跳转、反向链接、回主页键（草案）.md) | Screen designs, round by round |
| [decisions](docs/decisions.md) | Decision log D0… |

## Related

- [FeiyuOS (肥鱼 OS)](https://github.com/hedykan/FeiyuOS): a small AI operating layer for the same device; the same 大肥鱼.

## Licence

[MIT](LICENSE). Third-party parts (TLSF, the Fusion Pixel font, the pinyin dictionary) keep their own licences, see [licenses/](licenses/README.md).
