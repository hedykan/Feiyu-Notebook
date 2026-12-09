# 发布

三个渠道，同一个镜像：GitHub Release（hedykan/Feiyu-Notebook）、M5Burner 桌面端、M5Burner 网页版（burner.m5stack.com）。商店简介在 `tools/m5burner.json`（中英双语），每版的更新说明在 `docs/releases/<版本>.md`（中英双语；「## 下载哪个文件」之前的部分会被上传脚本截下来填进商店的版本说明）。

## 发布前

1. `firmware/notebook/src/core/version.h` 的 `FY_VERSION` 改成新版本号（设置页显示）。
2. 写 `docs/releases/<版本>.md`，预览商店里显示的文字：`node -e "import('./tools/release_notes.mjs').then(m => console.log(m.changeLog('<版本>')))"`。
3. `make test`、`make accept` 全过；`make flash` 后实机验证改到的地方。

## 步骤

```sh
# 1. 提交（作者 hedykan <hedykan@outlook.com>）、打标签、推送
git commit -m "..." && git tag <版本> && git push origin main <版本>

# 2. 镜像：去掉本机路径后编译、切 0x0 镜像、gitleaks + 黑名单 + $HOME 检查
export PATH=$HOME/.local/bin:$PATH
PUBLISH_DENYLIST=<私有名单文件> make release VERSION=<版本>     # build/release/<版本>/

# 3. GitHub Release
gh release create <版本> --repo hedykan/Feiyu-Notebook --title "肥鱼笔记本 <版本>" \
  --notes-file docs/releases/<版本>.md build/release/<版本>/*.bin build/release/<版本>/SHA256SUMS.txt

# 4. M5Burner 桌面端：第一次用 upload（带封面 assets/m5burner-cover.png，make m5burner-cover 生成），之后用 version
node tools/m5burner.mjs upload <版本> build/release/<版本>/feiyu-notebook-<版本>-cardputer-adv.bin assets/m5burner-cover.png
node tools/m5burner.mjs share <fid> <版本>        # 分享码：下载回来比对 sha256 再公开
node tools/m5burner.mjs publish <fid> <版本> on

# 5. M5Burner 网页版：第一次 upload … public，之后 version … public（公开要审核，list 里 PENDING = 待审）
node tools/m5burner_web.mjs upload <版本> build/release/<版本>/feiyu-notebook-<版本>-cardputer-adv.bin assets/m5burner-cover.png public
node tools/m5burner_web.mjs list
```

登录：`node tools/m5burner.mjs login`、`node tools/m5burner_web.mjs login`（密码隐藏输入，token 存 `~/.config/feiyuos/`，权限 600，和 FeiyuOS 共用同一个 M5Stack 账号）。
