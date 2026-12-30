#!/usr/bin/env bash
# Checks the Windows release package the way a user gets it (#223):
#
#   tools/ci/check_windows_package.sh <Snake-*-windows-x64.zip> <Snake-*-windows-x64-debug.zip> <debug-targets dir>
#
# 0. The Debug package was built with the same configuration-independent targets files as the Release one (the
#    debug archive only adds *-debug.cmake files, which pair with the Release package's snake_sdk_*Targets.cmake).
# 1. The debug archive unpacks over the main one without replacing any of its files.
# 2. The layout: the editor, the model decoder and the model import DLL beside them (#1108), snk_engine.dll and the Debug
#    snk_engined.dll, PDBs, the MSVC runtime, the SDK; the static font rasterizer and FreeType that snk::game_host links (#1721).
# 3. editor.exe and snk_engine.dll need no DLL outside the package but Windows' own (check_windows_deps.sh); the model
#    decoder loads none of user32, gdi32, opengl32, snk_engine or the model import DLL (--deny, #1077).
# 4. tests/package_consumer builds and runs against snk::engine and snk::engine_static, Debug and Release.
# 5. The project template's game module builds against the package (Release, and DebugGame on the Release engine), and
#    its shipping executable (preset `shipping`, #592): game.exe with the static engine, built only (tests/static_game
#    runs a host), needing no snk_engine.dll nor any other DLL but Windows' own and the MSVC runtime. Its modules, its
#    executable and the sandbox's module hold Russian text, whose bytes are checked as they compile (#1900).
# 6. editor.exe runs from the unpacked folder: --headless (a null window and the null renderer, no GL context, #452)
#    opens projects/sandbox, loads a level and exits with 0. That proves the DLLs resolve and the config, the engine
#    resources (res_core/) and the project are found; it does not draw anything (hosted runners have no GPU). A first
#    run, with import/decoder_sandbox required and the folder readable by AppContainers as Program Files is, decodes the
#    level's model with the shipped decoder in its container, where it is installed, without a copy (#1099). A last
#    run, without --config and from another working directory, takes config/editor.cfg next to bin/ (#160).
# 7. A project made from the template plays and saves in the unpacked editor, with its module (tools/ci/check_two_editors.py).
# 8. The unpacked editor migrates and packages a project of the template; the packaged game runs from a clean folder. It
#    packages the sandbox too, and that game plays the sandbox's sound level (#2212).
# Run from the repository root in an MSVC developer shell (cl, ninja, dumpbin, 7z on PATH).
set -euo pipefail

usage="usage: check_windows_package.sh <main zip> <debug zip> <debug-targets dir>"
main_zip="${1:?$usage}"
debug_zip="${2:?$usage}"
debug_targets="${3:?$usage}"
work="$(cygpath -m "${RUNNER_TEMP:-$PWD/.tmp}")/package_check"
rm -rf "$work"
mkdir -p "$work"

# ---- 1. unpack, the debug archive on top ----
7z x -y -o"${work}/main" "$main_zip" > /dev/null
7z x -y -o"${work}/debug" "$debug_zip" > /dev/null
roots=("${work}"/main/Snake/*)
[[ ${#roots[@]} -eq 1 && -d "${roots[0]}" ]] || { echo "::error::the main archive must hold exactly one Snake/<version>/"; exit 1; }
root="${roots[0]}"
ver="$(basename "$root")"
[[ -d "${work}/debug/Snake/${ver}" ]] || { echo "::error::the debug archive has no Snake/${ver}/"; exit 1; }
overlap="$(comm -12 <(cd "$root" && find . -type f | sort) <(cd "${work}/debug/Snake/${ver}" && find . -type f | sort))"
if [[ -n "$overlap" ]]; then
	echo "::error::the debug archive would replace files of the main one:"
	echo "$overlap"
	exit 1
fi
main_files="$(cd "$root" && find . -type f | sort)"
before="$(cd "$root" && tr '\n' '\0' <<< "$main_files" | xargs -0 sha256sum)"
7z x -y -o"${work}/main" "$debug_zip" > /dev/null
after="$(cd "$root" && tr '\n' '\0' <<< "$main_files" | xargs -0 sha256sum)"
if [[ "$before" != "$after" ]]; then
	echo "::error::unpacking the debug archive changed files of the main one"
	diff <(echo "$before") <(echo "$after") || true
	exit 1
fi
echo "Snake/${ver}: $(wc -l <<< "$main_files") files, the debug archive adds $(cd "${work}/debug/Snake/${ver}" && find . -type f | wc -l)"

# Sections 0-3 report every failure before the script stops, so one run also lists the DLL dependencies.
status=0

# ---- 0. the Debug and Release packages agree on everything but the per-configuration files ----
for f in snake_sdk_sharedTargets.cmake snake_sdk_staticTargets.cmake; do
	if ! cmp -s "${debug_targets}/${f}" "${root}/lib/cmake/snake_sdk/${f}"; then
		echo "::error::${f} of the Debug build differs from the Release package's: a definition or target depends on the configuration"
		diff "${debug_targets}/${f}" "${root}/lib/cmake/snake_sdk/${f}" | head -40 || true
		status=1
	fi
done

# ---- 2. layout ----
for f in bin/editor.exe bin/editor.pdb bin/snk_model_decoder.exe bin/snk_model_decoder.pdb \
	bin/snk_model_import_assimp.dll bin/snk_model_import_assimp.pdb bin/snk_font_rasterizer_freetype.dll bin/snk_font_rasterizer_freetype.pdb bin/snk_engine.dll bin/snk_engine.pdb bin/snk_engined.dll bin/snk_engined.pdb \
	bin/snk_editor_api.dll bin/snk_editor_api.pdb bin/snk_editor_apid.dll bin/snk_editor_apid.pdb \
	lib/snk/snk_editor_api.lib lib/snk/snk_editor_apid.lib include/snk/editor/edt_api.h \
	bin/vcruntime140.dll bin/vcruntime140_1.dll bin/msvcp140.dll lib/snk/snk_engine.lib lib/snk/snk_engined.lib \
	lib/snk/static/snk_font_rasterizer_freetype.lib lib/snk/static/snk_font_rasterizer_freetyped.lib \
	lib/snk/static/freetype.lib lib/snk/static/freetyped.lib \
	lib/snk/static/miniaudio.lib lib/snk/static/miniaudiod.lib lib/snk/static/vorbis_decoder.lib lib/snk/static/vorbis_decoderd.lib \
	lib/cmake/snake_sdk/snake_sdkConfig.cmake lib/cmake/snake_sdk/snake_sdk_sharedTargets.cmake \
	lib/cmake/snake_sdk/snake_sdk_staticTargets.cmake lib/cmake/snake_sdk/snake_sdk_sharedTargets-release.cmake \
	lib/cmake/snake_sdk/snake_sdk_sharedTargets-debug.cmake lib/cmake/snake_sdk/snake_sdk_staticTargets-release.cmake \
	lib/cmake/snake_sdk/snake_sdk_staticTargets-debug.cmake lib/cmake/snake_sdk/SnkGameHost.cmake \
	include/snk/game_host/game_host.h config/editor.cfg data/templates res_core \
	res_core/fonts/NotoSans-Regular.ttf res_core/fonts/OFL.txt \
	projects/sandbox/project.snkproj README.txt THIRD_PARTY_NOTICES.md include/snk; do
	if [[ ! -e "${root}/${f}" ]]; then echo "::error::the package has no ${f}"; status=1; fi
done
# #1390: the licence texts of the third-party table (cmake/third_party_notices.txt) are under licenses/<id>/.
python="$(command -v python3 || command -v python)" # Windows runners have only `python`
"$python" tools/ci/check_third_party_notices.py --installed "${root}" || status=1
# #219: the package is built with toolset 14.44 (windows-package.yml), the oldest MSVC a game module may use: the config
# records it and the README names it.
if ! grep -Fq 'set(SNK_MSVC_VERSION "1944")' "${root}/lib/cmake/snake_sdk/snake_sdkConfig.cmake"; then
	echo "::error::snake_sdkConfig.cmake does not record MSVC 1944 (SNK_MSVC_VERSION): the package was not built with toolset 14.44"; status=1
fi
if [[ ! -f "${root}/lib/cmake/snake_sdk/SnkMsvcCheck.cmake" ]]; then echo "::error::the package has no SnkMsvcCheck.cmake"; status=1; fi
if ! grep -q '14\.44' "${root}/README.txt"; then echo "::error::README.txt does not name the oldest MSVC (14.44)"; status=1; fi
# A game module may compile the installed headers without /utf-8, in the code page of the user's machine: a project older
# than #1900, or one that keeps its sources in another encoding.
python="$(command -v python3 || command -v python)" # Windows runners have only `python`
"$python" tools/ci/check_ascii_headers.py --installed "${root}/include/snk" || status=1
if ls "${root}/bin" | grep -Ei '^(vcruntime|msvcp|concrt|vccorlib)[0-9_]*d\.dll$'; then
	echo "::error::the debug MSVC runtime is not redistributable"; status=1
fi
# The decoder's test build has flags that sleep, allocate and start copies of itself: it is for the unit tests only.
if find "${root}" -iname 'snk_model_decoder_selftest*' | grep -q .; then
	echo "::error::the package holds the decoder's self-test build (snk_model_decoder_selftest)"; status=1
fi
# #1054: the editor copies the decoder with exactly the DLLs its .deps names (and the C/C++ runtime) when its AppContainer
# cannot read bin/: every name there must be a file beside it.
if [[ ! -f "${root}/bin/snk_model_decoder.deps" ]]; then
	echo "::error::the package has no bin/snk_model_decoder.deps"; status=1
else
	while IFS= read -r dll || [[ -n "${dll}" ]]; do
		dll="${dll%$'\r'}"
		[[ -z "${dll}" ]] && continue
		if [[ ! -f "${root}/bin/${dll}" ]]; then echo "::error::snk_model_decoder.deps names ${dll}, which is not in bin/"; status=1; fi
	done < "${root}/bin/snk_model_decoder.deps"
fi
ls -l "${root}/bin"

# ---- 3. dependencies ----
bash tools/ci/check_windows_deps.sh "${root}/bin" editor.exe snk_model_decoder.exe snk_model_import_assimp.dll snk_font_rasterizer_freetype.dll snk_engine.dll \
	snk_editor_api.dll || status=1
# #1077: the decoder imports no window, GDI, GL, engine or model import DLL directly (not what those DLLs load: #1054).
bash tools/ci/check_windows_deps.sh --deny user32.dll,gdi32.dll,opengl32.dll,snk_engine.dll,snk_engined.dll,snk_model_import_assimp.dll,snk_model_import_assimpd.dll,snk_font_rasterizer_freetype.dll,snk_font_rasterizer_freetyped.dll \
	"${root}/bin" snk_model_decoder.exe || status=1
[[ $status -eq 0 ]] || exit 1

# ---- 4. consumer, both engines, both configurations ----
header_check=ON
for config in Release Debug; do
	for engine in shared static; do
		dir="${work}/consumer-${engine}-${config}"
		echo "---- package_consumer: ${engine} engine, ${config}"
		cmake -S tests/package_consumer -B "$dir" -G Ninja "-DCMAKE_BUILD_TYPE=${config}" "-DCMAKE_PREFIX_PATH=${root}" \
			"-DSNK_CONSUMER_ENGINE=${engine}" "-DSNK_CONSUMER_HEADER_CHECK=${header_check}"
		cmake --build "$dir"
		"${dir}/package_consumer.exe"
		header_check=OFF
	done
done

# ---- 5. the project template's game module ----
proj="${work}/template_project"
cp -r Editor/data/templates/projects/empty "$proj"
export SNAKE_SDK_DIR="${root}/lib/cmake/snake_sdk"
# #1900: Russian text in the sources of every module; its bytes are checked by static_assert.
add_russian_text() {
	local src="$1" file
	shift
	cp tests/module_text/russian_text.h "$src/"
	for file in "$@"; do
		{ echo '#include "russian_text.h"'; cat "$src/$file"; } > "$src/$file.new"
		mv "$src/$file.new" "$src/$file"
	done
}
build_code() {
	local code="$1" preset="$2" build_log="${work}/build_code.log"
	(cd "$code" && cmake --preset "$preset" && cmake --build --preset "$preset") 2>&1 | tee "$build_log"
	if grep 'C4819' "$build_log"; then echo "::error::${code}, ${preset}: MSVC reads the sources in the machine's code page (#1900)"; exit 1; fi
}
add_russian_text "${proj}/code/src" game_module.cpp game_editor.cpp
# Report only: whether this machine's code page shows the fault without the flag at all.
echo "---- the same text without /utf-8, code page $(powershell -NoProfile -Command '[Text.Encoding]::Default.CodePage' | tr -d '\r')"
if (cd "${proj}/code/src" && cl -nologo -std:c++20 -Zs -TP russian_text.h); then
	echo "without /utf-8 the text is right on this machine: the checks below cannot fail here"
else
	echo "without /utf-8 the text is wrong on this machine, as expected"
fi
for preset in release debuggame; do
	build_code "${proj}/code" "$preset"
	if ! grep -qi 'snk_engine\.lib' "${proj}/build/${preset}/build.ninja"; then
		echo "::error::${preset}: the game module does not link the Release engine (snk_engine.lib)"; exit 1
	fi
done
ls -l "${proj}/build/bin"
test -f "${proj}/build/bin/game.dll"
test -f "${proj}/build/bin/game.pdb"
test -f "${proj}/build/bin/game_editor.dll"
test -f "${proj}/build/bin/game_editor.pdb"
# No pipe into grep -q: under pipefail an early exit of the reader fails the writer, and the check would pass.
if [[ -n "$(find "${proj}/build/bin" -maxdepth 1 \( -iname 'gamed.*' -o -iname 'game_editord.*' \) -print -quit)" ]]; then
	echo "::error::a module has a debug postfix"; exit 1
fi
# DebugGame (built last) names its PDB without a path (/PDBALTPATH, #435).
if grep -aqi 'bin[\/]game\.pdb' "${proj}/build/bin/game.dll"; then echo "::error::game.dll names its PDB by path"; exit 1; fi
if grep -aqi 'bin[\/]game_editor\.pdb' "${proj}/build/bin/game_editor.dll"; then echo "::error::game_editor.dll names its PDB by path"; exit 1; fi
echo "---- the template's shipping executable"
build_code "${proj}/code" shipping
ls -l "${proj}/build/shipping"
test -f "${proj}/build/shipping/game.exe"
# #594: its symbols beside it, named in the exe without a path.
test -f "${proj}/build/shipping/game.pdb"
if grep -aqi 'shipping[\\/]game\.pdb' "${proj}/build/shipping/game.exe"; then echo "::error::game.exe names its PDB by path"; exit 1; fi
# No snk_engine.dll lies next to it: an import of the shared engine fails here like any other non-Windows DLL.
bash tools/ci/check_windows_deps.sh --runtime-elsewhere "${proj}/build/shipping" game.exe
# #1179: nor the editor's decoder sandbox (AppContainer, userenv.dll).
bash tools/ci/check_windows_deps.sh --deny userenv.dll "${proj}/build/shipping" game.exe

echo "---- the sandbox's module"
sandbox="${work}/sandbox_project"
cp -r projects/sandbox "$sandbox"
add_russian_text "${sandbox}/code/src" ui_scene_module.cpp
build_code "${sandbox}/code" debuggame
test -f "${sandbox}/build/bin/sandbox_ui_scene.dll"

# ---- 6. editor.exe from the unpacked folder ----
log="${work}/editor_headless"
# #1099: the shipped decoder runs where it is, in its AppContainer, as from Program Files: containers may read and run
# what lies there (ALL APPLICATION PACKAGES), so the folder gets the same. Under `required` a decode without the
# container is refused (an error in the log), and no copy of the decoder may appear: the copy is made only when the
# decoder cannot run in place. First, so this run decodes the level's model itself.
if ! MSYS_NO_PATHCONV=1 icacls "$(cygpath -w "$root")" /grant "*S-1-15-2-1:(OI)(CI)RX" /T /Q; then
	echo "::error::cannot give ALL APPLICATION PACKAGES read and execute on the unpacked package"; exit 1
fi
copies="$(cygpath -u "${LOCALAPPDATA}")/snk/decoder/snk_model_decoder"
rm -rf "$copies"
rc=0
(cd "$root" && timeout 180 bin/editor.exe --config config/editor.cfg --headless --project projects/sandbox \
	--set editor/startup_level levels/smoke_level.desc editor/exit_after_level_loaded true \
	app/exit_after_frames 20000 app/headless_target_fps 1000 import/decoder_sandbox required \
	> "${log}_confined.stdout" 2> "${log}_confined.stderr") || rc=$?
tail -30 "${log}_confined.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe with the decoder sandbox required exited with ${rc} (124 = timed out)"; exit 1; fi
if ! grep -q "level loaded: .*smoke_level.desc" "${log}_confined.stderr"; then
	echo "::error::the packaged editor did not load the startup level with the decoder sandbox required"; exit 1
fi
# A decode cut off at exit leaves no error behind: the level must have settled.
if grep -q "loads still pending after" "${log}_confined.stderr"; then
	echo "::error::the startup level did not settle with the decoder sandbox required (#669)"; exit 1
fi
if grep -E '\[(error|critical)\]|cannot run in its sandbox|without OS isolation|without its system call filter' "${log}_confined.stderr"; then
	echo "::error::the packaged decoder did not run in its AppContainer"; exit 1
fi
if [[ -e "$copies" ]]; then
	echo "::error::the packaged decoder was copied to ${copies}: it did not run where it is installed"; exit 1
fi
# A confined decode logs nothing; the container's profile is made by the first confined start only.
if [[ ! -d "$(cygpath -u "${LOCALAPPDATA}")/Packages/snk.model_decoder" ]]; then
	echo "::error::no AppContainer profile snk.model_decoder: the decoder was never started confined"; exit 1
fi
rc=0
# 1000, not 0: "level loaded" waits up to scene/level_settle_seconds = 10 s for the loads the level started (#669).
(cd "$root" && timeout 180 bin/editor.exe --config config/editor.cfg --headless --project projects/sandbox \
	--set editor/startup_level levels/smoke_level.desc editor/exit_after_level_loaded true \
	app/exit_after_frames 20000 app/headless_target_fps 1000 > "${log}.stdout" 2> "${log}.stderr") || rc=$?
tail -30 "${log}.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe --headless exited with ${rc} (124 = timed out)"; exit 1; fi
if ! grep -q "level loaded: .*smoke_level.desc" "${log}.stderr"; then
	echo "::error::the packaged editor did not load the startup level"; exit 1
fi
if grep -q "loads still pending after" "${log}.stderr"; then echo "::error::the startup level did not settle (#669)"; exit 1; fi
if grep -E '\[(error|critical)\]' "${log}.stderr"; then echo "::error::errors in the packaged editor's log"; exit 1; fi
if grep -F "are still referenced:" "${log}.stderr"; then echo "::error::resources outlived their layer at shutdown (#657)"; exit 1; fi
# #160: without --config, from another working directory, the editor takes config/editor.cfg next to bin/.
rc=0
(cd "$work" && timeout 180 "${root}/bin/editor.exe" --headless --project "${root}/projects/sandbox" \
	--set editor/startup_level levels/smoke_level.desc editor/exit_after_level_loaded true \
	app/exit_after_frames 20000 app/headless_target_fps 1000 > "${log}_no_config.stdout" 2> "${log}_no_config.stderr") || rc=$?
tail -30 "${log}_no_config.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe without --config exited with ${rc} (124 = timed out)"; exit 1; fi
if ! grep -q "config: .*/config/editor.cfg" "${log}_no_config.stderr"; then
	echo "::error::editor.exe without --config did not take config/editor.cfg"; exit 1
fi
if ! grep -q "level loaded: .*smoke_level.desc" "${log}_no_config.stderr"; then
	echo "::error::the packaged editor without --config did not load the startup level"; exit 1
fi
if grep -E '\[(error|critical)\]' "${log}_no_config.stderr"; then echo "::error::errors in the log of editor.exe without --config"; exit 1; fi
# ---- 7. one project in the installed editor (#1813, PRJ06) ----
# The template's module built against the package's SDK, then Play, an edit and Save headless over MCP. The build tree's
# editor is not here: the two editors are compared by the Linux CI job.
"$python" tools/ci/check_two_editors.py --installed-prefix "$root" --build-with cmake --work "${work}/two_editors"
# ---- 8. the packaged game (#224) ----
# The unpacked editor makes a game of the template; its folder must run from anywhere, with no SDK variable and no DLL
# but its own and Windows'.
game_project="${work}/package_project"
cp -r Editor/data/templates/projects/empty "$game_project"
"$python" - "$game_project/project.snkproj" <<'PY'
import json, os, struct, sys
with open(sys.argv[1], encoding="utf-8") as handle:
    manifest = json.load(handle)
manifest["package"] = {"version": "1.2.3", "icon": "game.ico"}
# 32x32, all pixels one red.
image = struct.pack("<IiiHHIIiiII", 40, 32, 64, 1, 32, 0, 32 * 32 * 4, 0, 0, 0, 0) + b"\x20\x10\xe0\xff" * (32 * 32) + bytes(4 * 32)
with open(os.path.join(os.path.dirname(sys.argv[1]), "game.ico"), "wb") as handle:
    handle.write(struct.pack("<HHHBBBBHHII", 0, 1, 1, 32, 32, 0, 0, 1, 32, len(image), 22) + image)
with open(sys.argv[1], "w", encoding="utf-8") as handle:
    json.dump(manifest, handle, indent=4)
PY
# New Project stamps the engine's version and the editor gives the files their ids (EdtNewProjectCookTests); a copy of the
# template gets both from the migration, which reads the types of the built module.
(cd "${game_project}/code" && cmake --preset debuggame && cmake --build --preset debuggame)
# As a person starts it by a double click: no --config, another working directory (the engine's folder is then an absolute
# path with ".."), and no developer shell: the editor finds Visual Studio, CMake and its own SDK itself.
elsewhere="${work}/elsewhere"
mkdir -p "$elsewhere"
as_a_person() {
	local name keep=()
	for name in SYSTEMROOT SystemRoot SYSTEMDRIVE SystemDrive WINDIR windir COMSPEC ComSpec PATHEXT TEMP TMP USERNAME USERPROFILE APPDATA \
		LOCALAPPDATA PROGRAMDATA ProgramData ALLUSERSPROFILE PUBLIC PROGRAMFILES ProgramFiles 'ProgramFiles(x86)' ProgramW6432 \
		COMMONPROGRAMFILES CommonProgramFiles 'CommonProgramFiles(x86)' CommonProgramW6432 NUMBER_OF_PROCESSORS PROCESSOR_ARCHITECTURE OS; do
		if printenv "$name" > /dev/null; then keep+=("${name}=$(printenv "$name")"); fi
	done
	env -i "${keep[@]}" "PATH=/c/Windows/System32:/c/Windows:/c/Windows/System32/Wbem:/c/Windows/System32/WindowsPowerShell/v1.0" "$@"
}
rc=0
(cd "$elsewhere" && as_a_person /usr/bin/timeout 300 "${root}/bin/editor.exe" --headless --project "$game_project" \
	--trust-project --migrate > "${work}/package_migrate.stdout" 2> "${work}/package_migrate.stderr") || rc=$?
tail -40 "${work}/package_migrate.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe --migrate exited with ${rc}"; exit 1; fi
rc=0
(cd "$elsewhere" && as_a_person /usr/bin/timeout 1800 "${root}/bin/editor.exe" --headless --project "$game_project" \
	--trust-project --package --archive > "${work}/package.stdout" 2> "${work}/package.stderr") || rc=$?
tail -60 "${work}/package.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe --package exited with ${rc}"; exit 1; fi
packaged="${work}/clean/game"
mkdir -p "${work}/clean" "${work}/unpacked"
# The player gets the archive (#2285): what it unpacks to is the folder, and the game runs from that.
archive="${game_project}/build/package/Empty Project-1.2.3-windows.zip"
powershell -NoProfile -Command "Expand-Archive -LiteralPath '$(cygpath -w "$archive")' -DestinationPath '$(cygpath -w "${work}/unpacked")'"
diff -r "${game_project}/build/package/Empty Project" "${work}/unpacked/Empty Project"
mv "${work}/unpacked/Empty Project" "$packaged"
ls -l "$packaged"
test -f "${packaged}/Empty Project.pak"
if [[ -e "${game_project}/build/package/.snk-package-staging" ]]; then echo "::error::the staging folder was left"; exit 1; fi
version="$(powershell -NoProfile -Command "(Get-Item '$(cygpath -w "${packaged}/Empty Project.exe")').VersionInfo.FileVersion" | tr -d '\r')"
if [[ "$version" != "1.2.3.0" ]]; then echo "::error::the packaged exe says version '${version}', not 1.2.3.0"; exit 1; fi
pixel="$(powershell -NoProfile -Command "Add-Type -AssemblyName System.Drawing; [System.Drawing.Icon]::ExtractAssociatedIcon('$(cygpath -w "${packaged}/Empty Project.exe")').ToBitmap().GetPixel(16, 16).Name" | tr -d '\r')"
if [[ "$pixel" != "ffe01020" ]]; then echo "::error::the packaged exe does not show the project's icon (its pixel is '${pixel}')"; exit 1; fi
if find "$packaged" -iname 'snk_*.dll' -o -iname 'game*.dll' | grep -q .; then
	echo "::error::the packaged game carries the engine or a module as a DLL"; exit 1
fi
bash tools/ci/check_windows_deps.sh "$packaged" "Empty Project.exe"
rc=0
(cd "$packaged" && unset SNAKE_SDK_DIR && timeout 180 "./Empty Project.exe" --headless \
	--set game/exit_after_level_loaded true resource/user_path "${work}/clean/user") || rc=$?
if [[ $rc -ne 0 ]]; then echo "::error::the packaged game exited with ${rc} from a clean folder"; exit 1; fi
# The sandbox of the archive, as a person packages it (#2212).
sandbox_project="${work}/package_sandbox"
cp -r "${root}/projects/sandbox" "$sandbox_project"
rc=0
(cd "$elsewhere" && as_a_person /usr/bin/timeout 1800 "${root}/bin/editor.exe" --headless --project "$sandbox_project" \
	--trust-project --package > "${work}/package_sandbox.stdout" 2> "${work}/package_sandbox.stderr") || rc=$?
tail -60 "${work}/package_sandbox.stderr"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe --package exited with ${rc} on the sandbox"; exit 1; fi
sandbox_log="${work}/package_sandbox_sound.log"
bash tools/ci/check_packed_sound.sh "${sandbox_project}/build/package/Sandbox/Sandbox.exe" "${work}/clean/sandbox_user" "$sandbox_log"
if ! grep -q "module 'sandbox_ui_scene' loaded" "$sandbox_log"; then echo "::error::the packaged sandbox runs without its module"; exit 1; fi
# ---- 9. Cyrillic names (#2023) ----
bash tools/ci/check_windows_utf8.sh "$root" "$work" projects/sandbox "$packaged" "Empty Project"
echo "the package is complete"
