#!/usr/bin/env bash
# Installs small packages with SnakeLauncher.exe into a folder with a Cyrillic name (#226): a good one, a damaged one, one of
# another version and one over an installed version. Removes a version: not while it runs, not with a project of the person in
# it. Then starts the window, checks that it stays, and starts it again right after it is closed.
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
    package.write(os.path.join(os.environ['SYSTEMROOT'], 'System32', 'PING.EXE'), f'Snake/{sys.argv[2]}/bin/editor.exe')
    package.writestr(f'Snake/{sys.argv[2]}/bin/filler', os.urandom(100000))
    package.writestr(f'Snake/{sys.argv[2]}/projects/sandbox/project.snkproj', b'{}')
    package.writestr(f'Snake/{sys.argv[2]}/README.txt', b'readme')
PY
}
install() { # <zip> <sha256> <tag>
	"$launcher" --install-file "$(cygpath -w "$1")" --sha256 "$2" --tag "$3" --root "$(cygpath -w "$root")" >"$work/out.txt"
}
remove() { # <tag>
	"$launcher" --remove "$1" --root "$(cygpath -w "$root")" >"$work/out.txt"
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
only ".download-v0.4.1.zip v0.4.0"

if install "$work/good.zip" "$good" v0.4.1; then fail "a package of another version was installed"; fi
grep -q "holds no editor" "$work/out.txt" || fail "a package of another version: $(cat "$work/out.txt")"
only ".download-v0.4.1.zip v0.4.0"
pack "$work/next.zip" v0.4.1
install "$work/next.zip" "$(sum "$work/next.zip")" v0.4.1 || fail "a good package after a bad one: $(cat "$work/out.txt")"
only "v0.4.0 v0.4.1"

if install "$work/good.zip" "$good" v0.4.0; then fail "a version was installed twice"; fi
[ -f "$root/v0.4.0/bin/editor.exe" ] || fail "the installed version is gone"

"$root/v0.4.1/bin/editor.exe" -n 60 127.0.0.1 >/dev/null &
editor=$!
sleep 1
if remove v0.4.1; then fail "a running version was removed"; fi
grep -q "is its editor running" "$work/out.txt" || fail "a running version: $(cat "$work/out.txt")"
[ -f "$root/v0.4.1/README.txt" ] || fail "a refused remove took files"
only "v0.4.0 v0.4.1"
kill "$editor"
wait "$editor" || true
sleep 1
remove v0.4.1 || fail "remove: $(cat "$work/out.txt")"
only v0.4.0

mkdir "$root/v0.4.0/Моя игра"
echo '{}' >"$root/v0.4.0/Моя игра/project.snkproj"
if remove v0.4.0; then fail "a project of the person was removed"; fi
grep -q "Моя игра" "$work/out.txt" || fail "the project is not named: $(cat "$work/out.txt")"
[ -f "$root/v0.4.0/Моя игра/project.snkproj" ] || fail "the project is gone"

rm "$root/v0.4.0/bin/editor.exe"
if install "$work/good.zip" "$good" v0.4.0; then fail "a damaged version was installed over"; fi
rm -r "$root/v0.4.0/Моя игра"
remove v0.4.0 || fail "a damaged version: $(cat "$work/out.txt")"
install "$work/good.zip" "$good" v0.4.0 || fail "a damaged version again: $(cat "$work/out.txt")"
only v0.4.0

"$launcher" &
window=$!
sleep 8
kill -0 "$window" 2>/dev/null || fail "the window closed by itself"
kill "$window"
wait "$window" || true
"$launcher" &
window=$!
sleep 5
kill -0 "$window" 2>/dev/null || fail "the second start did nothing"
kill "$window"
echo "launcher: ok"
