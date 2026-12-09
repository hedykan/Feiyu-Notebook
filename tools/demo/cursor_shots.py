"""Screenshots of the reading page's cursor (D43), for review: build/cursor-*.png"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import readme_shots as r  # noqa: E402

t = r.t
c = t.Card("cursor")
c.put("/saves/nb/笔记/项目/周计划.md", "---\n分类: 项目\n---\n# 周计划\n\n先 [[给物业打电话]]，再读 [[笔记/摘录/少即是多]]。\n\n- [ ] 准备水和雨衣\n- [[不存在的一篇]]\n")
open_ = r.DATE + "wait 2500\nnb open 笔记/项目/周计划.md\nwait 500\n"
for name, keys, portrait in [("plain", "key down\n" * 3, False), ("link", "key down\n" * 5, False),
                             ("second", "key down\n" * 5 + "key right\n", False),
                             ("portrait", "nb tilt 1 0\nwait 900\n" + "key left\n" * 5, True)]:
    ppm = os.path.join(c.dir, name + ".ppm")
    out = c.run(open_ + keys + f"wait 200\nshot {ppm}\n")
    if "SHOT" not in out:
        sys.exit(name + ": no shot\n" + out[-400:])
    os.makedirs("build", exist_ok=True)
    r.png(ppm, f"build/cursor-{name}.png", portrait)
    print("wrote", name)
