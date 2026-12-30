#!/usr/bin/env python3
"""Builds a game project as a browser page (#2281), docs/guides/publish-web.md.

    build_game.py --project <folder of project.snkproj> [--id com.studio.game] [--pack <game>.pak] [--serve]

The page is <project>/build/web/site: put the whole folder on a site. Nothing is published by this script.
<project>/web.json holds what the page needs to know: "id" names the storage of the players' saves and must never change,
"title", and "level", the start level when it is not the project's. The first run writes it from --id.
Needs CMake 3.27+, Ninja and an activated Emscripten SDK (EMSDK). The engine is built once, into build/web-release of
these sources, and again when they change.
"""
import argparse
import functools
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ENGINE = Path(__file__).resolve().parents[2]
ENGINE_BUILD = ENGINE / "build" / "web-release"
ID = re.compile(r"[A-Za-z0-9_.-]+")


def fail(text):
    sys.exit(f"build_game: {text}")


def run(*command, cwd=None):
    print("+", *command, flush=True)
    if subprocess.run([str(part) for part in command], cwd=cwd).returncode != 0:
        fail(f"'{command[0]} {command[1]}' failed, see above")


def read_object(path):
    try:
        value = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as error:
        fail(f"{path} cannot be read: {error}")
    if not isinstance(value, dict):
        fail(f"{path} holds no JSON object")
    return value


def settings_of(project, manifest, asked_id):
    path = project / "web.json"
    if path.is_file():
        settings = read_object(path)
        if asked_id and asked_id != settings.get("id"):
            fail(f"{path} has the id '{settings.get('id')}', not '{asked_id}': with another one the players lose their saves")
    else:
        if not asked_id:
            fail(f"{path} is missing: give the game an id once, --id com.studio.game. It names the storage of the saves: no other "
                 "game may have it, and it must never change")
        settings = {"id": asked_id, "title": manifest.get("name") or project.name}
    if not ID.fullmatch(str(settings.get("id", ""))):
        fail(f"{path}: 'id' is letters, digits, '.', '-' and '_'")
    unknown = set(settings) - {"id", "title", "level"}
    if unknown:
        fail(f"{path}: unknown {', '.join(sorted(unknown))}")
    for name in ("title", "level"):
        if not isinstance(settings.get(name) or "", str):
            fail(f"{path}: '{name}' is not a text")
    if not path.is_file():
        path.write_text(json.dumps(settings, ensure_ascii=False, indent=4) + "\n", encoding="utf-8")
        print(f"{path} is written: keep it with the project")
    return settings


def cached_flags():
    preset = next(p for p in json.loads((ENGINE / "CMakePresets.json").read_text(encoding="utf-8"))["configurePresets"]
                  if p["name"] == "web-release")
    return [f"-D{name}={preset['cacheVariables'][name]}" for name in ("CMAKE_C_FLAGS", "CMAKE_CXX_FLAGS", "CMAKE_EXE_LINKER_FLAGS")]


def build(project, settings, pack, emsdk, engine_options):
    run("cmake", "--preset", "web-release", *engine_options, cwd=ENGINE)
    run("cmake", "--build", ENGINE_BUILD, "--target", "snk_sdk")
    folder = project / "build" / "web"
    # Of the module's old name, if it was renamed.
    for page in (folder / "cmake").glob("*_dev.html"):
        page.unlink()
    run("cmake", "-S", project / "code", "-B", folder / "cmake", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DSNK_SHIPPING=ON",
        f"-DCMAKE_TOOLCHAIN_FILE={emsdk}/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake",
        f"-Dsnake_sdk_DIR={ENGINE_BUILD.as_posix()}/snake_sdk", *cached_flags(),
        f"-DSNK_WEB_ID={settings['id']}", f"-DSNK_WEB_TITLE={settings.get('title') or ''}", f"-DSNK_WEB_LEVEL={settings.get('level') or ''}",
        f"-DSNK_WEB_PROJECT={project.as_posix()}", f"-DSNK_WEB_PACK={pack.as_posix() if pack else ''}")
    run("cmake", "--build", folder / "cmake")
    shutil.rmtree(folder / "notices", ignore_errors=True)
    run("cmake", "--install", ENGINE_BUILD, "--component", "notices", "--prefix", folder / "notices")
    return folder


def write_notices(notices, file):
    """One file with the texts of the licences, as edt::package_game writes it: a player gets them and not only their names."""
    texts = sorted(path for path in (notices / "licenses").rglob("*") if path.is_file())
    if not texts:
        fail(f"no licence texts in {notices}")

    def text_of(path):
        text = path.read_bytes()
        return text if text.endswith(b"\n") else text + b"\n"

    with file.open("wb") as out:
        out.write(text_of(notices / "THIRD_PARTY_NOTICES.md") + b"\n# Texts of the licences\n")
        for path in texts:
            out.write(f"\n## {path.relative_to(notices).as_posix()}\n\n```text\n".encode() + text_of(path) + b"```\n")


def collect(folder):
    pages = sorted((folder / "cmake").glob("*_dev.html"))
    if len(pages) != 1:
        fail(f"{len(pages)} pages in {folder / 'cmake'}: the project must make one game with snk_add_game_host")
    name = pages[0].name.removesuffix("_dev.html")
    site = folder / "site"
    shutil.rmtree(site, ignore_errors=True)
    site.mkdir(parents=True)
    for suffix in (".js", ".wasm", ".data"):
        shutil.copy2(folder / "cmake" / (name + suffix), site)
    shutil.copy2(folder / "cmake" / f"{name}.html", site / "index.html")
    write_notices(folder / "notices", site / "THIRD_PARTY_NOTICES.md")
    # Beside the site, not in it: this one takes settings from its address.
    dev = folder / "dev"
    shutil.rmtree(dev, ignore_errors=True)
    shutil.copytree(site, dev)
    shutil.copy2(pages[0], dev / "index.html")
    return site


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--id", help="for the first run: the id of the game, written to web.json")
    parser.add_argument("--pack", type=Path, help="the pack of `editor --headless --project <folder> --trust-project --package --cook-only`")
    parser.add_argument("--serve", action="store_true", help="then show the page on http://localhost:8080")
    parser.add_argument("--engine-option", action="append", default=[], metavar="-DNAME=VALUE", help="passed to CMake for the engine")
    args = parser.parse_args()

    project = args.project.resolve()
    if not (project / "project.snkproj").is_file():
        fail(f"no project.snkproj in {project}")
    if not (project / "code" / "CMakeLists.txt").is_file():
        fail(f"no code/CMakeLists.txt in {project}: the project needs a game module, as a new project of the editor has")
    if args.pack and not args.pack.is_file():
        fail(f"no pack {args.pack}")
    emsdk = os.environ.get("EMSDK")
    if not emsdk or not Path(emsdk, "upstream", "emscripten").is_dir():
        fail("EMSDK is not set: install the Emscripten SDK and run its emsdk_env script (docs/guides/publish-web.md)")

    settings = settings_of(project, read_object(project / "project.snkproj"), args.id)
    site = collect(build(project, settings, args.pack.resolve() if args.pack else None, Path(emsdk).as_posix(), args.engine_option))
    size = sum(file.stat().st_size for file in site.iterdir())
    print(f"The page is {site}, {size / 1048576:.1f} MB before the server compresses it")
    if args.serve:
        handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(site))
        print("http://localhost:8080 - Ctrl+C to stop")
        try:
            http.server.ThreadingHTTPServer(("127.0.0.1", 8080), handler).serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
