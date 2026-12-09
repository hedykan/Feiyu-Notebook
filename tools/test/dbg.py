import sys; sys.argv=["run.py"]
sys.path.insert(0,"tools/test")
import run
c = run.s_split()
print(repr((c.read("/agent/nb/index.txt") or "")[:400]))
for n in c.page("wait 1500\nkey down\nwait 500\n"): print(n.get("key"), "|", n.get("label","")[:80])
out = c.run("go inbox\nwait 300\nkey tab\nwait 300\nread /sys/page\nkey tab\nwait 300\nread /sys/page\n")
print("\n".join(l for l in out.splitlines() if "NB" in l or '"route"' in l))
