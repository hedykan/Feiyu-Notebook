# 肥鱼笔记本 Feiyu Notebook

![肥鱼笔记本](assets/cover.png)

[English](README.en.md) · 中文

> “现代笔记已经死了。如果您好奇是谁杀了现代笔记，请想象一下大肥鱼在它的坟头跳舞，并且在断网的时候也没有停下来的样子，或许那就是真相。隆重推出肥鱼笔记。FEIYU科技现已有售。”(bushi

跑在 **M5Stack Cardputer ADV** 上的随身语音笔记本。TF 卡就是一个 Obsidian 笔记库（纯 Markdown）：按住侧键 G0 或 Tab 对大肥鱼（DeepSeek）说一句话，灵感、待办、刚看到的一句话，一口气说好几件也行。她把录音转成文字，原文追加进当天的日志，再拆成一条条记进笔记：新的事新建一篇，说过的事补充到原来那篇。不联网也能记，联网后自动补做。

把卡插到电脑上，用 Obsidian 直接打开就能看，不需要任何转换。

> 状态：原型。功能都已在实机上跑通，验收标准见 [03-原型意图](docs/03-原型意图.md)。

## 能做什么

| | |
|:--|:--|
| **说一句就记下** | 按住 G0 / Tab 说话，松开即存。先进收件箱保住录音，再转写、写进日志、整理成笔记 |
| **一段话拆成几条** | 「今天三件事：…；…；…」会变成三篇笔记，各进各的分类；待办写成 Obsidian Tasks 格式（`- [ ] … 📅 日期`） |
| **原文不丢** | 原话一字不改留在 `日志/年-月/日期.md`，每篇笔记都链接回日志里的那一段 |
| **今天** | 首页列出没打钩的待办（有截止日期的在前）和收件箱最近几条 |
| **和她说话** | 轻点 Tab 打开肥鱼页：让她找笔记、打开某篇、给待办打钩、加一条、列出要做的事、联网搜索。她做了什么，打开收件箱里那条就能看到 |
| **链接跳转** | 笔记里 ↑↓ 选 `[[链接]]`，Enter 跳过去（标题、路径、日志里的某一段都行），`` ` `` 一层层退回；末尾列出「被提到」 |
| **离线可用** | 录音、打字记、浏览、链接跳转、设置都不用联网；断网时问她，她说「未联网，联网后我会开始处理」，联网后自己接着做 |
| **横屏 / 竖屏** | 立起来自动转竖屏，按键跟着换到键盘右半边；Fn+R 锁定方向 |
| **手机配网** | 设置页（Fn+S）里扫码：手机连上设备热点，在网页上填 Wi-Fi 和密钥，不用在小键盘上敲 |
| **中文 / English** | 界面和她的回答都跟着设置里的语言 |

## 截图

截图用桌面版和一组演示笔记生成（`tools/demo/readme_shots.py`），和实机画面一致。

| 今天 | 收件箱 |
|:--:|:--:|
| ![今天](assets/shots/today.png) | ![收件箱](assets/shots/inbox.png) |
| **对她说的话：原文和她做了什么** | **肥鱼页** |
| ![条目](assets/shots/entry.png) | ![肥鱼页](assets/shots/feiyu.png) |
| **笔记：选中链接** | **设置** |
| ![笔记](assets/shots/note.png) | ![设置](assets/shots/settings.png) |
| **English** | |
| ![English](assets/shots/today-en.png) | |

| 竖屏：今天 | 竖屏：笔记 |
|:--:|:--:|
| ![竖屏今天](assets/shots/today-portrait.png) | ![竖屏笔记](assets/shots/note-portrait.png) |

## 按键

| 任何页面 | 作用 |
|:--|:--|
| 按住 G0 / Tab（竖屏 `'`） | 对她说话，松开即存 |
| 轻点 G0 / Tab（竖屏 `'`） | 打开 / 关闭肥鱼页 |
| `` ` ``（竖屏 Del） | 返回上一层 |
| H / Fn+M | 回「今天」（打字时 H 就是字母 h） |
| I / O / N | 收件箱 / 笔记库 / 打字记 |
| Fn+S | 设置 |
| Fn+R | 横屏 / 竖屏 / 跟着重力 |
| Fn+H | 本页的按键说明 |

## 卡上的样子

```
/feiyu-notebook/saves/nb/ ← 笔记库，Obsidian 直接打开
  分类.md                 ← 分类表：她按它把每条归类，可以自己改
  日志/2026-12/2026-12-09.md
  笔记/<分类>/<标题>.md
/feiyu-notebook/agent/nb/ ← 收件箱（录音、转写、处理状态），不在笔记库里
```

## 下载

- [GitHub Releases](https://github.com/hedykan/FeiyuNotebook/releases)：固件写到 0x0（`esptool --chip esp32s3 write_flash 0x0 feiyu-notebook-<版本>-cardputer-adv.bin`），首次安装和升级相同，不动 TF 卡
- M5Burner：搜「Feiyu Notebook」

## 准备两个 Key

固件里不带任何 Key，第一次开机后在手机设置页填（Fn+S →「手机设置」）。两个都要：

| Key | 用来做什么 | 去哪申请 |
|:--|:--|:--|
| DeepSeek | 整理笔记、回答、联网搜索 | [DeepSeek 开放平台](https://platform.deepseek.com) → API Keys → 创建 API Key |
| 通义千问（阿里云百炼） | 语音转文字（qwen3-asr-flash） | [阿里云百炼控制台](https://bailian.console.aliyun.com) → 右上角 API-KEY → 创建 |

- 两个都按用量计费，账户里要有余额（或新用户的免费额度），没余额时设备会提示调用失败。
- **通义千问只支持中国内地的百炼**（固件请求的是 `dashscope.aliyuncs.com`）。阿里云国际站（新加坡）的 Key 在这个地址上用不了，语音会识别失败。
- Key 只显示一次，复制后直接填进设置页；它以明文存在 TF 卡的 `/feiyu-notebook/secrets/` 里，别把卡借给别人。

## 构建与刷写

需要 [arduino-cli](https://arduino.github.io/arduino-cli/)（M5Stack ESP32 板包）；桌面版另需 SDL2 和 M5GFX 源码。

```sh
make firmware                     # 编译固件
make flash PORT=/dev/ttyACM0      # 刷进 Cardputer ADV
make desktop && make test         # 桌面版 + 场景测试（假回复，不联网）
make accept                       # 按键验收：每页每个键都有反应
```

`Makefile` 里的 `ESP32_LIBS`、`M5GFX` 指向本地的库目录，按自己的环境改。

首次开机后按 Fn+S 打开设置 →「手机设置」：手机扫第一个码连上设备热点，扫第二个码打开设置网页，填 Wi-Fi、DeepSeek 密钥（整理、对话、搜索）和通义千问密钥（语音识别，qwen3-asr-flash），两个 Key 怎么申请见上面「准备两个 Key」。

## 文档

| 文档 | 内容 |
|:--|:--|
| [02-原型设计](docs/02-原型设计.md) | 三块怎么分（收件箱 → 助手 → 笔记库）、数据格式、流转 |
| [03-原型意图](docs/03-原型意图.md) | 验收标准 G-01～G-24 |
| [04-测试方案](docs/04-测试方案.md) | 桌面场景测试、按键验收、设备语料测试 |
| [05-肥鱼 Agent](docs/05-肥鱼Agent.md) | 她能用的命令、提示词 |
| [06](docs/06-首页与交互重做.md) · [07](docs/07-肥鱼页与笔记操作（草案）.md) · [08](docs/08-设置页、手机扫码、英文界面（草案）.md) · [09](docs/09-链接跳转、反向链接、回主页键（草案）.md) | 各轮界面设计 |
| [decisions](docs/decisions.md) | 决策账本 D0… |

## 相关项目

- [肥鱼 OS（FeiyuOS）](https://github.com/hedykan/FeiyuOS)：同一台设备上的 AI 小操作系统，大肥鱼形象同出一处。

## 许可证

[MIT](LICENSE)。第三方组件（TLSF、Fusion Pixel 字体、拼音词典）各自的许可见 [licenses/](licenses/README.md)。
