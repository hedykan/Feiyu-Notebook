#!/usr/bin/env bash
# Release images from a `make release` build directory, checked before upload.
#
#   tools/release_images.sh <build-dir> <out-dir> <version>
#
#   feiyu-notebook-<version>-cardputer-adv.bin  install and upgrade, flash at 0x0: bootloader, partition
#                                               table and app, cut at the end of the app (the vault, the
#                                               keys and the Wi-Fi are on the TF card, not touched)
#   SHA256SUMS.txt
#
# Fails when gitleaks, $PUBLISH_DENYLIST (a file of patterns: private hostnames, addresses, names; optional)
# or $HOME match anything in the image.
set -euo pipefail
build=${1:?usage: tools/release_images.sh <build-dir> <out-dir> <version>}
out=${2:?}
version=${3:?}
name=$(basename "$(ls "$build"/*.ino.bin | head -1)" .ino.bin)
app="$build/$name.ino.bin"
merged="$build/$name.ino.merged.bin"
full="$out/feiyu-notebook-$version-cardputer-adv.bin"

rm -rf "$out"
mkdir -p "$out"
app_size=$(stat -c %s "$app")
head -c $((0x10000 + app_size)) "$merged" > "$full"
cmp <(tail -c "$app_size" "$full") "$app"
cmp <(head -c "$(stat -c %s "$build/$name.ino.bootloader.bin")" "$full") "$build/$name.ino.bootloader.bin"
cmp <(tail -c +$((0x8000 + 1)) "$full" | head -c "$(stat -c %s "$build/$name.ino.partitions.bin")") \
    "$build/$name.ino.partitions.bin"

text=$(mktemp -d)
trap 'rm -rf "$text"' EXIT
command -v gitleaks >/dev/null || { echo "gitleaks not installed" >&2; exit 1; }
# gitleaks skips binary files: scan the text inside the image instead.
strings -n 8 "$full" > "$text/image.txt"
gitleaks dir --no-banner --exit-code 0 --report-format json --report-path "$text/report.json" "$text" >/dev/null 2>&1
# The TLS library carries PEM markers to recognise key formats; a marker with no base64 body is not a key.
python3 - "$text/report.json" <<'PY'
import json, re, sys
findings = json.load(open(sys.argv[1])) or []
real = []
for f in findings:
    body = re.sub(r"-----(BEGIN|END)[^-]*-----", " ", f.get("Secret") or f.get("Match") or "")
    marker_only = f.get("RuleID") == "private-key" and not re.search(r"[A-Za-z0-9+/=]{40,}", body)
    print(f"gitleaks: {f.get('RuleID')}: {'library PEM marker, no key body' if marker_only else 'LEAK'}")
    if not marker_only:
        real.append(f)
sys.exit(1 if real else 0)
PY
hits=0
if [ -n "${PUBLISH_DENYLIST:-}" ]; then
  while read -r pattern; do
    case "$pattern" in ''|'#'*) continue ;; esac
    n=$(strings -n 6 "$full" | grep -cE -- "$pattern" || true)
    hits=$((hits + n))
  done < "$PUBLISH_DENYLIST"
fi
n=$(strings -n 6 "$full" | grep -cF -- "$HOME" || true)
hits=$((hits + n))
[ "$hits" -eq 0 ] || { echo "private strings in the image: $hits (denylist or \$HOME)" >&2; exit 1; }
(cd "$out" && sha256sum ./*.bin | sed 's# \./# #' > SHA256SUMS.txt)
ls -l "$out" | awk 'NR > 1 {print $5, $9}'
echo "release image ready: $out"
