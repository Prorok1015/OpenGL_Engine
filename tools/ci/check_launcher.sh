#!/usr/bin/env bash
# Installs a small package with SnakeLauncher.exe into a folder with a Cyrillic name (#226): a good package, a damaged
# one, one of another version and one over an installed version. Then starts its window and checks that it stays.
#
#   tools/ci/check_launcher.sh <SnakeLauncher.exe>
set -euo pipefail

launcher="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
root="$work/Версии редактора"
python="$(command -v python3 || command -v python)"
fail() { echo "::error::launcher: $*"; exit 1; }

pack() { # <zip> <version in the package>
	"$python" - "$1" "$2" <<'PY'
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as package:
    package.writestr(f'Snake/{sys.argv[2]}/bin/editor.exe', os.urandom(100000))
    package.writestr(f'Snake/{sys.argv[2]}/README.txt', b'readme')
PY
}
install() { # <zip> <sha256> <tag>
	"$launcher" --install-file "$(cygpath -w "$1")" --sha256 "$2" --tag "$3" --root "$(cygpath -w "$root")" >"$work/out.txt"
}
sum() { sha256sum "$1" | cut -d' ' -f1; }
only() { # <expected names>: what is in the folder, hidden files too
	local now
	now="$(ls -A "$root" | sort | tr '\n' ' ')"
	[ "$now" = "$1 " ] || fail "expected '$1' in the folder, found '$now'"
}

pack "$work/good.zip" v0.4.0
good="$(sum "$work/good.zip")"
install "$work/good.zip" "$good" v0.4.0 || fail "a good package: $(cat "$work/out.txt")"
[ -f "$root/v0.4.0/bin/editor.exe" ] && [ -f "$root/v0.4.0/README.txt" ] || fail "the version is not whole"
only v0.4.0

head -c 1000 "$work/good.zip" >"$work/cut.zip"
cmp -s "$work/good.zip" "$work/cut.zip" && fail "the damaged package is a good one"
if install "$work/cut.zip" "$good" v0.4.1; then fail "a damaged package was installed"; fi
grep -q "SHA-256" "$work/out.txt" || fail "a damaged package: $(cat "$work/out.txt")"
only v0.4.0

if install "$work/cut.zip" "$(sum "$work/cut.zip")" v0.4.1; then fail "a package that does not unpack was installed"; fi
grep -q "does not unpack" "$work/out.txt" || fail "a package that does not unpack: $(cat "$work/out.txt")"
only v0.4.0

if install "$work/good.zip" "$good" v0.4.1; then fail "a package of another version was installed"; fi
grep -q "holds no editor" "$work/out.txt" || fail "a package of another version: $(cat "$work/out.txt")"
only v0.4.0

if install "$work/good.zip" "$good" v0.4.0; then fail "a version was installed twice"; fi
[ -f "$root/v0.4.0/bin/editor.exe" ] || fail "the installed version is gone"
only v0.4.0

"$launcher" &
window=$!
sleep 8
kill -0 "$window" 2>/dev/null || fail "the window closed by itself"
kill "$window"
echo "launcher: ok"
