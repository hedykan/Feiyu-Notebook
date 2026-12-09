"""Screenshots of 大肥鱼 at the bottom right of the pages (D45), for review: build/her-*.png"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import readme_shots as r  # noqa: E402

t = r.t
c = t.Card("her")
body = "---\n分类: 项目\n---\n# 周计划\n\n" + "".join(f"- [ ] 第 {i} 件事：整理 [[笔记/摘录/少即是多]]\n" for i in range(1, 13))
c.put("/saves/nb/笔记/项目/周计划.md", body)
c.put("/saves/nb/笔记/项目/读书.md", "读书笔记\n")
start = r.DATE + "wait 2500\n"
shots = [("boot", "", False), ("read", "nb open 笔记/项目/周计划.md\nwait 500\nkey down\nkey down\n", False),
         ("read-low", "nb open 笔记/项目/周计划.md\nwait 500\n" + "key down\n" * 9, False),
         ("read-end", "nb open 笔记/项目/周计划.md\nwait 500\n" + "key down\n" * 30, False),
         ("dir", "nb show dir\nwait 400\n", False),
         ("settings", "nb show settings\nwait 300\n", False),
         ("read-portrait", "nb tilt 1 0\nwait 900\nnb open 笔记/项目/周计划.md\nwait 500\n", True)]
os.makedirs("build", exist_ok=True)
for name, keys, portrait in shots:
    ppm = os.path.join(c.dir, name + ".ppm")
    if name == "boot":   # the first second
        script = f"wait 300\nshot {ppm}\n"
    else:
        script = start + keys + f"wait 200\nshot {ppm}\n"
    out = c.run(script)
    if "SHOT" not in out:
        sys.exit(name + ": no shot\n" + out[-400:])
    r.png(ppm, f"build/her-{name}.png", portrait)
    print("wrote", name)
