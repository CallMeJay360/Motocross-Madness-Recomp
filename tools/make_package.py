"""Builds the portable package from a clean build and refuses if anything banned is in it.

usage: make_package.py <clean build folder> <SDK git checkout> <setup window build folder> <out folder>

The clean build folder holds sdk/ and game/ built away from any personal folder.
"""
import getpass
import json, os, re, shutil, subprocess, sys, zipfile
from pathlib import Path

PROJECT = Path(__file__).resolve().parent.parent
NAME = "Motocross Madness"
REDIST = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Redist\MSVC")

BANNED_SUFFIXES = {".xex", ".package", ".toc", ".avatar", ".avataranimation", ".pdb", ".obj",
                   ".log", ".ilk", ".pch", ".image", ".iso"}
BANNED_NAMES = {"recomp_settings.ini", "motocross_manifest.local.toml"}
BANNED_FOLDERS = {"generated", "out", "user", "logs", "launcher_logs", "save_backup", "assets",
                  "avatar_data", "data", "shader_cache", ".git", "__pycache__"}


def banned(package: Path):
    """Every reason this package must not ship."""
    who = getpass.getuser()
    texts = [f"Users\\{who}", f"Users/{who}"]
    patterns = [t.encode() for t in texts] + [t.encode("utf-16-le") for t in texts]
    problems = []
    for file in sorted(p for p in package.rglob("*") if p.is_file()):
        rel = file.relative_to(package)
        if file.suffix.lower() in BANNED_SUFFIXES or file.name.lower() in BANNED_NAMES:
            problems.append(f"banned file: {rel}")
        # src/avatar is our own code; the player's unpacked files live in data/.
        folders = {p.lower() for p in rel.parts[:-1]}
        if folders & BANNED_FOLDERS:
            problems.append(f"banned folder: {rel}")
        if file.name.upper().startswith("FFFE07DF"):
            problems.append(f"system update file: {rel}")
        content = file.read_bytes()
        if content[:4] in (b"XEX2", b"LIVE", b"PIRS", b"CON "):
            problems.append(f"Xbox 360 program or package: {rel}")
        lower = content.lower()
        if any(p.lower() in lower for p in patterns):
            problems.append(f"a path from this computer: {rel}")
        if file.suffix in (".cpp", ".h") and b"DEFINE_REX_FUNC(sub_" in content:
            problems.append(f"translated game code: {rel}")
    return problems


def copy(source: Path, target: Path):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


# github.com/elripalda/RecompLauncher, docs/DEVELOPERS.md.
RECOMPLAUNCHER = {
    "$schema": "https://recomplauncher.com/schema/recomplauncher.json",
    "format": 1,
    "repo": "CallMeJay360/Motocross-Madness-Recomp",
    "inputs": [
        {"id": "game", "label": "Your Motocross Madness (XBLA) game file",
         "help": "The downloaded game file, title ID 58410B0F.",
         "formats": [{"type": "file"}]},
        {"id": "system_update", "role": "other",
         "label": "Your Xbox 360 system update, unpacked",
         "help": "The folder with FFFE07DF00000002 and FFFE07DF00000006 (2.0.13604.0 or 17559).",
         "formats": [{"type": "folder"}]},
    ],
    "prepare": {
        "program": [f"{NAME}.exe"],
        "args": ["--prepare", "--game={input:game}", "--system-update={input:system_update}"],
        "label": "Unpacking your game",
        "done": ["{install}/data/installed"],
        "keeps_copy": True,
    },
    "start": {
        "program": ["game/motocross.exe"],
        "args": ["--title.game_root={install}/data/assets", "--ui.fullscreen=false",
                 "--ui.window_width=1280", "--ui.window_height=720"],
    },
    "folders": {"game": [{"path": "{install}/data"}], "logs": [{"path": "{install}/game/logs"}]},
    "saves": ["{install}/game/user", "{install}/game/recomp_settings.ini",
              "{install}/Your Avatar/avatar.bin"],
}

LICENCE_INTRO = """Licences of this port and of the work it uses. See CREDITS.md for who made what.

LGPL libraries
--------------
FFmpeg is part of game/rexkernel.dll. libmspack is game/moto_mspack.dll and part of
game/rexfilesystem.dll. Their source is offered with every release (FFmpeg: the "FFmpeg source"
download; libmspack: source/thirdparty/libmspack), and the rest needed to rebuild those files is
the ReXGlue SDK v0.15.0 with source/patches. You may change these libraries, replace the DLLs with
your builds, and reverse engineer them to debug your changes.

NVIDIA parts
------------
The game includes NVIDIA's DLSS (NGX) interface and, adapted, HBAO+. "This software contains
source code provided by NVIDIA Corporation." NVIDIA's parts and a DLSS DLL you add remain
NVIDIA's property. By using them you agree to their licences
below or at their source: you may use them only as part of this program, and may not reverse
engineer, decompile or disassemble them, sell them or pass them on by themselves. They are
provided without warranty. The program also includes FXAA 3.11 by Timothy Lottes (NVIDIA).
"""


def section(name: str, body: str) -> str:
    return f"\n{'=' * 70}\n{name}\n{'=' * 70}\n\n{body}\n"


def sdk_patch(sdk: Path) -> bytes:
    git = lambda *a: subprocess.run(["git", "-C", str(sdk), *a], capture_output=True).stdout
    patch = git("diff", "--binary", "HEAD")
    for name in git("ls-files", "--others", "--exclude-standard").decode().splitlines():
        if not name.startswith("out/"):
            patch += git("diff", "--binary", "--no-index", "/dev/null", name)
    return patch


def main():
    build, sdk, setup, out = map(Path, sys.argv[1:5])
    package = out / NAME
    if package.exists():
        shutil.rmtree(package)

    copy(setup / f"{NAME}.exe", package / f"{NAME}.exe")
    linux = setup / f"{NAME} Setup"
    if linux.exists():
        copy(linux, package / linux.name)
    (package / "Set Up Launcher.bat").write_text(f'@start "" "%~dp0{NAME}.exe" --setup\n')
    (package / "Your Avatar").mkdir()
    (package / "Your Avatar" / "Read me.txt").write_text(
        "Your rider\n\n"
        "avatar.bin in this folder is the avatar of Rider 1. It appears after your first start.\n"
        "A newer system update (17559) has no ready-made rider, so one is made up at random.\n\n"
        "To use your own: close the game, replace avatar.bin with your Xbox 360 avatar file (the\n"
        "1000-byte avatar description, not a whole profile) and keep the name avatar.bin.\n"
        "Delete avatar.bin and data/avatar/manifest.bin to get a new rider.\n")
    copy(PROJECT / "setup_app" / "README.md", package / "README.md")
    copy(PROJECT / "CREDITS.md", package / "CREDITS.md")

    # The game program and what it loads.
    game = package / "game"
    copy(build / "game" / "out" / "motocross.exe", game / "motocross.exe")
    for dll in (build / "game" / "out").glob("*.dll"):
        # Players who want DLSS fetch NVIDIA's DLL themselves (README.md).
        if dll.name != "nvngx_dlss.dll":
            copy(dll, game / dll.name)
    for crt in sorted(REDIST.glob("*/x64/Microsoft.VC*.CRT"))[-1:]:
        for dll in crt.glob("*.dll"):
            copy(dll, game / dll.name)
    (game / "motocross.toml").write_text(
        "# Motocross Madness recomp settings (loaded at startup)\n\n"
        "[ui]\ntitle = \"Motocross Madness\"\n\n"
        "[kernel]\n# Full game instead of the XBLA trial.\nlicense_mask = 1\n\n"
        "[log]\nlevel = \"info\"\n\n"
        "[gpu.xenos]\n# Some of the game's textures use fetch constants marked invalid.\n"
        "allow_invalid_fetch_constants = true\n")

    # How RecompLauncher sets the game up and starts it. In the release only, not the repository.
    (package / "recomplauncher.json").write_text(json.dumps(RECOMPLAUNCHER, indent=2) + "\n",
                                                 encoding="utf-8")

    # Licences.
    third = PROJECT / "thirdparty"
    vendor = sdk / "thirdparty"
    licences = {
        "Motocross Madness Recomp (this port)": PROJECT / "LICENSE",
        "ReXGlue SDK": sdk / "LICENSE",
        "AMD FidelityFX SDK (FSR 3.1)": third / "FidelityFX-SDK" / "LICENSE.txt",
        "NVIDIA DLSS": third / "NVIDIA-DLSS" / "LICENSE.txt",
        "NVIDIA HBAO+": third / "HBAOPlus" / "LICENSE.txt",
        "XenosRecomp": third / "XenosRecomp" / "LICENSE.md",
        "DirectX Shader Compiler": third / "DXC" / "LICENSE-LLVM.txt",
        "DirectX Shader Compiler (MIT parts)": third / "DXC" / "LICENCE-MIT.txt",
        "Avatar code (Kixenia)": PROJECT / "src" / "avatar" / "LICENSE.kixenia",
        "libmspack (LGPL 2.1)": vendor / "libmspack" / "libmspack" / "COPYING.LIB",
        "FFmpeg (LGPL 2.1 or later)": vendor / "FFmpeg" / "COPYING.LGPLv2.1",
        "excrypt": vendor / "excrypt" / "LICENSE",
        "toml++": vendor / "tomlplusplus" / "LICENSE",
        "xxHash": vendor / "xxHash" / "LICENSE",
        "spdlog": vendor / "spdlog" / "LICENSE",
        "SIMDe": vendor / "simde" / "COPYING",
        "Vulkan headers": vendor / "Vulkan-Headers" / "LICENSE.md",
        "Vulkan Memory Allocator": vendor / "VulkanMemoryAllocator" / "LICENSE.txt",
        "glslang": vendor / "glslang" / "LICENSE.txt",
        "Dear ImGui": sdk / "thirdparty" / "imgui" / "LICENSE.txt",
        "SDL 3": sdk / "thirdparty" / "sdl3" / "LICENSE.txt",
    }
    licences["{fmt}"] = third / "fmt" / "LICENSE"
    licences["AMD FidelityFX Super Resolution 1"] = third / "FidelityFX-FSR" / "ffx_fsr1.h"
    text = LICENCE_INTRO
    for name, source in licences.items():
        body = source.read_text(encoding="utf-8", errors="replace")
        if source.suffix == ".h":  # the licence is the comment at the top
            start = body.index("// Copyright (c)")
            body = body[start:body.index("\n//---", start)]
        text += section(name, body)
    # Licences that sit inside a source file: from one marker to another.
    for name, file, start, end in (
            ("TLSF", "tlsf/tlsf.h", "** Two Level", "*/"),
            ("RenderDoc API header", "renderdoc/renderdoc_app.h", " * The MIT", " ****"),
            ("stb_image", "stb/stb_image.h", "This software is available under 2", "*/"),
            ("DXBC checksum (AMD)", "dxbc/DXBCChecksum.h", "// Copyright", "//===")):
        body = (vendor / file).read_text(encoding="utf-8", errors="replace")
        begin = body.rindex(start) if name == "stb_image" else body.index(start)
        text += section(name, body[begin:body.index(end, begin)].rstrip())
    (package / "LICENSE.txt").write_text(text, encoding="utf-8")

    # Our code, configuration and build scripts. No binaries and nothing generated.
    source = package / "source"
    for name in ("CMakeLists.txt", "CMakePresets.json", "motocross_manifest.toml"):
        copy(PROJECT / name, source / name)
    for folder in ("src", "setup_app", "thirdparty", "tools"):
        for file in (PROJECT / folder).rglob("*"):
            skip = (not file.is_file() or "__pycache__" in file.parts
                    or file.suffix.lower() in (".dll", ".lib", ".exe", ".pyc", ".log")
                    or file.name in ("unlock_gear.py", "unpack_test.cpp", "steam_test.cpp",
                                      "update_test.cpp"))
            # NVIDIA's SDK may not be passed on by itself: only where to get it, and its license.
            if "NVIDIA-DLSS" in file.parts and file.name not in ("SOURCE.txt", "LICENSE.txt"):
                skip = True
            if not skip:
                copy(file, source / file.relative_to(PROJECT))
    copy(PROJECT / "LICENSE", source / "LICENSE")
    mspack = sdk / "thirdparty" / "libmspack" / "libmspack"
    for name in ("lzxd.c", "lzx.h", "mspack.h", "readbits.h", "readhuff.h", "system.h"):
        copy(mspack / "mspack" / name, source / "thirdparty" / "libmspack" / name)
    copy(mspack / "COPYING.LIB", source / "thirdparty" / "libmspack" / "COPYING.LIB")
    (source / "patches").mkdir(parents=True, exist_ok=True)
    (source / "patches" / "rexglue-sdk-v0.15.0.patch").write_bytes(sdk_patch(sdk))

    problems = banned(package)
    if problems:
        print("NOT PACKAGED:\n  " + "\n  ".join(problems))
        sys.exit(1)
    # FFmpeg's source, to be uploaded beside the release (LGPL).
    ffmpeg = sdk / "thirdparty" / "FFmpeg"
    with zipfile.ZipFile(out / "FFmpeg source.zip", "w", zipfile.ZIP_DEFLATED) as z:
        for file in sorted(ffmpeg.rglob("*")):
            if file.is_file() and ".git" not in file.parts:
                z.write(file, f"FFmpeg/{file.relative_to(ffmpeg).as_posix()}")
    archive = out / f"{NAME}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for file in sorted(p for p in package.rglob("*") if p.is_file()):
            info = zipfile.ZipInfo.from_file(file, f"{NAME}/{file.relative_to(package).as_posix()}")
            info.compress_type = zipfile.ZIP_DEFLATED
            if file.name == f"{NAME} Setup":  # stays runnable after unzipping on Linux
                info.external_attr = 0o100755 << 16
                info.create_system = 3
            z.writestr(info, file.read_bytes())
    print(f"packaged {archive} ({archive.stat().st_size / 1e6:.0f} MB)")


if __name__ == "__main__":
    main()
