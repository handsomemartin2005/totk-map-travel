"""Build a standalone TotK PC Recomp module with the player's local files."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.request import urlopen

PACKAGE = Path(__file__).resolve().parent
MODULE = "map-travel"
EXECUTABLE = "totk-map-travel"
REVISION = "afae80c908ab9fc9cdbafa9ed5295c946d80aa21"
UPSTREAM_HASHES = {'runtime/ov_input.c': 'fcdd754bd23fb8db198b59f38f6930ddd644207345aa9ee6140af999c6157693', 'runtime/ui/menu.cpp': 'ec62453ae52735c3a686925ebd746749d216b599e0c83dc8734528b60c5c2b47', 'runtime/ui/fonts/Roboto-Medium.ttf': '8559132c89ad51d8a2ba5b171887a44a7ba93776e205f553573de228e64b45f8'}


def upstream(path):
    # Read the unchanged MIT-licensed runtime sources at the installed build's revision.
    url = f"https://raw.githubusercontent.com/valentderah/totk-pc-recomp/{REVISION}/{path}"
    with urlopen(url, timeout=30) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != UPSTREAM_HASHES[path]:
        raise ValueError(f"Unexpected upstream contents: {path}")
    return data


def open_font_line():
    return "\n        if (i == 2) mod_ui_glyphs(b);"


def insert(source, marker, text):
    if source.count(marker) != 1:
        raise ValueError(f"Unexpected source layout at {marker!r}")
    return source.replace(marker, marker + text)


def build(SOURCE, build):
    KIT = SOURCE / 'build-kit'
    WORK = SOURCE / 'build-cache/work'
    with (SOURCE / "exefs/main").open("rb") as game:
        game.seek(64)
        if game.read(20).hex() != "9b4e43650501a4d4489b4bbfdb740f26af3cf850":
            raise ValueError("Requires TotK 1.2.1")
    rel = Path(os.path.relpath(build, KIT)).as_posix()
    recipe = (WORK / "build/build.ninja").read_text()
    recipe = recipe.replace("builddir = ../build-cache/work/build", f"builddir = {rel}")
    target = rel + "/totk.exe"
    recipe = recipe.replace("../build-cache/work/build/totk.exe", target)
    recipe = recipe.replace('-Xlinker "--Map=$builddir/totk.map"', "")
    archive = build / "libtotkrt.a"
    runtime_archive = KIT / "runtime/libtotkrt.a"
    if not archive.exists() or runtime_archive.stat().st_mtime_ns > archive.stat().st_mtime_ns:
        shutil.copy2(runtime_archive, archive)
        subprocess.run([KIT / "llvm/bin/llvm-ar.exe", "d", archive, "menu.o", "ov_input.o"], check=True)
    recipe = recipe.replace("runtime/libtotkrt.a", rel + "/libtotkrt.a")

    sites = {"0228": {"7001afa438": "mod_map_guide(c);", "7001afaec0": "mod_map_accept(c);"},
             "0155": {"7000ec24f4": "mod_map_frame(c);"}}
    for chunk, hooks in sites.items():
        name = "main_" + chunk
        source = (WORK / f"gen/main/{name}.c").read_text()
        source = insert(source, '#include "cpu.h"', '\n#include "hooks.h"')
        for address, call in hooks.items():
            source = insert(source, f"void f_{address}(Cpu *c) {{", "\n    " + call)
        path = build / (name + ".c")
        if not path.exists() or path.read_text() != source:
            path.write_text(source)
        original_src = "../build-cache/work/gen/main/" + name + ".c"
        original_obj = "../build-cache/work/build/obj/main/" + name + ".o"
        recipe = recipe.replace(original_src, rel + "/" + path.name)
        recipe = recipe.replace(original_obj, rel + "/" + name + ".o")
    # Stock objects are already built. Treat them as inputs so rebuilding the
    # test executable never rewrites the original installation's object cache.
    retained = []
    skip_rule = False
    for line in recipe.splitlines():
        if line.startswith("build "):
            skip_rule = line.startswith("build ../build-cache/work/build/obj/")
        elif skip_rule and line and not line[0].isspace():
            skip_rule = False
        if not skip_rule:
            retained.append(line)
    recipe = "\n".join(retained) + "\n"
    hid = upstream("runtime/ov_input.c").decode("utf-8")
    hid = insert(hid, '#include "input.h"', '\n#include "hooks.h"')
    hid = insert(hid, "        quicksave_guest(c);", "\n        mod_pad(c, &s.buttons);")
    (build / "ov_input.c").write_text(hid, encoding="utf-8")
    menu = upstream("runtime/ui/menu.cpp").decode("utf-8")
    menu = insert(menu, '#include "ui/option_rows.h"', '\n#include "mod_ui.h"')
    menu = menu.replace("!g_perf_mode && !toast_live()", "!g_perf_mode && !toast_live() && !mod_overlay_active()")
    menu = insert(menu, "    toast_draw(t, scale);", "\n    if (!open) mod_ui_draw(t->width, t->height, scale);")
    menu = insert(menu, '        b.AddText(ui_text_in("en", kCjk[i].name));',
                  open_font_line())
    (build / "menu.cpp").write_text(menu, encoding="utf-8")
    fonts = build / "fonts"
    fonts.mkdir(exist_ok=True)
    (fonts / "Roboto-Medium.ttf").write_bytes(upstream("runtime/ui/fonts/Roboto-Medium.ttf"))
    shutil.copytree(PACKAGE / "src", build, dirs_exist_ok=True)
    recipe += f"""
rule cc_mod_cpp
  command = llvm/bin/clang++.exe -std=c++20 $rtflags -MMD -MF $out.d -c $in -o $out
  deps = gcc
  depfile = $out.d
build {rel}/menu.o: cc_mod_cpp {rel}/menu.cpp
build {rel}/ov_input.o: cc_rt {rel}/ov_input.c
build {rel}/hooks.o: cc_rt {rel}/hooks.c
"""
    recipe = recipe.replace(f"build {target}: link_lib ", f"build {target}: link_lib {rel}/menu.o {rel}/ov_input.o {rel}/hooks.o ")
    manifest = build / "build.ninja"
    manifest.write_text(recipe)
    subprocess.run([KIT / "bin/ninja.exe", "-f", manifest, target], cwd=KIT, check=True)
    return build / "totk.exe"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game_dir", type=Path)
    parser.add_argument("--build-only", type=Path, metavar="OUTPUT_EXE",
                        help="Build to this path without generating assets or installing a launcher")
    args = parser.parse_args()
    game = args.game_dir.resolve(strict=True)
    kit = game / "build-kit"
    if not (kit / "VERSION").read_text().strip().endswith("+afae80c9"):
        parser.error("This module requires Windows Recomp 0.5.0+afae80c9 and a 1.2.1 build cache.")
    if not (game / "build-cache/work/build/build.ninja").is_file():
        parser.error("Build the original game with its Recomp build kit first.")
    output = args.build_only.resolve() if args.build_only else game / (EXECUTABLE + ".exe")
    if output == game / "totk.exe":
        parser.error("Choose a separate executable path.")
    with tempfile.TemporaryDirectory(prefix=MODULE+"-", dir=game / "build-cache/work") as directory:
        binary = build(game, Path(directory))
        if not args.build_only:
            install_assets(game, kit)
        output.parent.mkdir(parents=True, exist_ok=True)
        if output.drive.casefold() == binary.drive.casefold():
            binary.replace(output)
        else:
            with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as temp:
                stage = Path(temp.name)
            try:
                shutil.copy2(binary, stage)
                stage.replace(output)
            finally:
                stage.unlink(missing_ok=True)
    if not args.build_only:
        install_launcher(game)
    print("Built", output)


def install_assets(game, kit):
    output = game / "totk-mod-data" / MODULE
    output.mkdir(parents=True, exist_ok=True)
    bundled_python = kit / "python/python.exe"
    subprocess.run([bundled_python, str(PACKAGE / "assets.py"), str(game), str(output), MODULE], check=True)


def install_launcher(game):
    profile = game / ("profile-" + EXECUTABLE)
    if not profile.exists():
        config = (game / "totk.ini").read_text(encoding="utf-8-sig")
        match = re.search(r"(?im)^\s*profile_dir\s*=\s*([^#;\r\n]+)", config)
        source = game / (match[1].strip() if match else "profile")
        if (source / "save").is_dir():
            with tempfile.TemporaryDirectory(dir=game, prefix="mod-profile-") as directory:
                staged = Path(directory) / "profile"
                shutil.copytree(source / "save", staged / "save")
                if (source / "account.uid").is_file():
                    shutil.copy2(source / "account.uid", staged)
                staged.replace(profile)
        else:
            profile.mkdir()
    launcher = game / ("Start-" + EXECUTABLE + ".cmd")
    launcher.write_text(
        '@echo off\nsetlocal\ncd /d "%~dp0" || exit /b 1\n'
        f'set "TOTK_PROFILE_DIR=%~dp0{profile.name}"\n'
        f'"%~dp0{EXECUTABLE}.exe" %*\nexit /b %errorlevel%\n', encoding="ascii")
    print("Launch with", launcher)


if __name__ == "__main__":
    main()
