#!/usr/bin/env python3
"""Fail when code built into the app would ship without its licence.

Every package copies licenses/ and THIRD_PARTY.md next to the app (scripts/package-*.sh,
scripts/package-windows.ps1, snap/snapcraft.yaml and the install rules of cmake/qt-app.cmake),
and notbit's COPYING by name. The MIT and BSD licences of the libraries checked here ask that
their notices go with every copy, binaries included: each licence text in licenses/ must hold
the one in the library's sources, and THIRD_PARTY.md must name the library and the version built.

Every directory of third_party/ and every library fetched with FetchContent must have an entry
in SHIPPED, so that nothing new is built in without a licence that ships.

The macOS, Windows and AppImage packages also carry Qt's own build of FFmpeg (LGPL 2.1 or later),
which Qt Multimedia's media plugin brings: licenses/ffmpeg.txt must name that FFmpeg and the Qt
the packages are built with (release.yml's QT_VERSION, so a new Qt asks for a new look), hold the
LGPL 2.1, and the release must attach that FFmpeg's source.

Usage: check-third-party-licences.py SECP256K1_SOURCE_DIR MINIUPNPC_SOURCE_DIR
CMake passes the directories it builds the two from: the submodules, or the fetched releases.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

# Where the licence of each vendored or fetched component ships from.
SHIPPED = {
    "chess.js": "licenses/chess.js.txt",
    "coolname": "licenses/coolname.txt",
    "miniupnp": "licenses/miniupnpc.txt",  # the submodule in third_party/
    "miniupnpc": "licenses/miniupnpc.txt",  # its FetchContent name
    "miniz": "licenses/miniz.txt",
    "notbit": "third_party/notbit/COPYING",  # the packages copy it as notbit.txt
    "qrcodegen": "licenses/qrcodegen.txt",
    "quickjs": "licenses/quickjs.txt",
    "secp256k1": "licenses/secp256k1.txt",
    "swagger-ui": "licenses/swagger-ui.txt",
    "utf8proc": "licenses/utf8proc.txt",
}


def read(path):
    return path.read_text(encoding="utf-8") if path.is_file() else ""


def words(text):
    return " ".join(text.split())


def comment_notice(path):
    """The licence comment at the top of a C++ file, without its comment marks."""
    text = read(path)
    if not text.startswith("/*") or "*/" not in text:
        return ""
    lines = text[2 : text.index("*/")].splitlines()
    return "\n".join(re.sub(r"^\s*\*\s?", "", line) for line in lines)


def ffmpeg_problems(third_party):
    notice = read(ROOT / "licenses" / "ffmpeg.txt")
    workflow = read(ROOT / ".github" / "workflows" / "release.yml")
    if not notice.strip():
        return ["licenses/ffmpeg.txt, the licence of the FFmpeg in the packages, is missing"]
    problems = []
    for part in ("GNU LESSER GENERAL PUBLIC LICENSE", "Version 2.1, February 1999",
                 "END OF TERMS AND CONDITIONS"):
        if part not in notice:
            problems.append(f"licenses/ffmpeg.txt lacks the LGPL 2.1 ({part!r})")
    qt = re.search(r'QT_VERSION: "(\d+\.\d+\.\d+)"', workflow)
    if not qt:
        problems.append("release.yml does not say which Qt the packages are built with")
    elif f"Qt {qt.group(1)}" not in notice:
        problems.append(f"licenses/ffmpeg.txt does not name Qt {qt.group(1)}, whose FFmpeg ships")
    version = re.search(r"\bFFmpeg (\d+\.\d+(?:\.\d+)?)\b", notice)
    if not version:
        return problems + ["licenses/ffmpeg.txt does not say which FFmpeg ships"]
    if f"FFmpeg {version.group(1)}" not in third_party:
        problems.append(f"THIRD_PARTY.md does not name FFmpeg {version.group(1)}")
    if f"ffmpeg-{version.group(1)}.tar.xz" not in workflow:
        problems.append(f"release.yml does not attach ffmpeg-{version.group(1)}.tar.xz, its source")
    return problems


def main(argv):
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    secp256k1, miniupnpc = (pathlib.Path(arg) for arg in argv[1:])
    problems = []

    built_in = {path.name for path in (ROOT / "third_party").iterdir() if path.is_dir()}
    for cmake in [ROOT / "CMakeLists.txt", *sorted((ROOT / "cmake").glob("*.cmake"))]:
        built_in.update(re.findall(r"FetchContent_Declare\(\s*([\w-]+)", read(cmake)))
    for name in sorted(built_in):
        if name not in SHIPPED:
            problems.append(
                f"{name} is built in, but SHIPPED does not say where its licence ships from")
        elif not read(ROOT / SHIPPED[name]).strip():
            problems.append(f"{SHIPPED[name]}, the licence of {name}, is missing")

    qrcodegen = ROOT / "third_party" / "qrcodegen" / "qrcodegen.hpp"
    chessjs = ROOT / "third_party" / "chess.js"
    quickjs = ROOT / "third_party" / "quickjs"
    utf8proc = ROOT / "third_party" / "utf8proc"
    for shipped, source, notice in (
        ("licenses/chess.js.txt", chessjs / "LICENSE", read(chessjs / "LICENSE")),
        ("licenses/qrcodegen.txt", qrcodegen, comment_notice(qrcodegen)),
        ("licenses/quickjs.txt", quickjs / "LICENSE", read(quickjs / "LICENSE")),
        ("licenses/secp256k1.txt", secp256k1 / "COPYING", read(secp256k1 / "COPYING")),
        ("licenses/miniupnpc.txt", miniupnpc / "miniupnpc" / "LICENSE",
         read(miniupnpc / "miniupnpc" / "LICENSE")),
        ("licenses/utf8proc.txt", utf8proc / "LICENSE.md", read(utf8proc / "LICENSE.md")),
    ):
        if not notice.strip():
            problems.append(f"no licence found in {source}")
        elif words(notice) not in words(read(ROOT / shipped)):
            problems.append(f"{shipped} does not hold the licence in {source}")

    names = ["qrcodegen"]
    release = re.search(r"secp256k1/archive/refs/tags/v(\d+\.\d+\.\d+)\.tar",
                        read(ROOT / "CMakeLists.txt"))
    if release:
        names.append(f"libsecp256k1 {release.group(1)}")
    else:
        problems.append("CMakeLists.txt does not say which release of libsecp256k1 it builds")
    release = re.search(r"miniupnpc_(\d+)_(\d+)_(\d+)\.tar", read(ROOT / "cmake" / "qt-app.cmake"))
    if release:
        names.append("miniupnpc " + ".".join(release.groups()))
    else:
        problems.append("cmake/qt-app.cmake does not say which release of miniupnpc it builds")
    header = read(utf8proc / "utf8proc.h")
    parts = [re.search(rf"#define UTF8PROC_VERSION_{part} (\d+)", header)
             for part in ("MAJOR", "MINOR", "PATCH")]
    if all(parts):
        names.append("utf8proc " + ".".join(found.group(1) for found in parts))
    else:
        problems.append("third_party/utf8proc/utf8proc.h does not say which utf8proc is built")
    qjs_readme = read(quickjs / "README.md")
    qjs_ver = re.search(r"Version:\s*quickjs-ng\s+(\d+\.\d+\.\d+)", qjs_readme)
    if qjs_ver:
        names.append("quickjs-ng " + qjs_ver.group(1))
    else:
        problems.append("third_party/quickjs/README.md does not say which quickjs-ng is built")
    chess_readme = read(chessjs / "README.md")
    chess_ver = re.search(r"Version:\s*chess\.js\s+(\d+\.\d+\.\d+)", chess_readme)
    if chess_ver:
        names.append("chess.js " + chess_ver.group(1))
    else:
        problems.append("third_party/chess.js/README.md does not say which chess.js is built")
    third_party = read(ROOT / "THIRD_PARTY.md")
    problems += [f"THIRD_PARTY.md does not name {name}"
                 for name in names if name not in third_party]
    problems += ffmpeg_problems(third_party)

    for problem in problems:
        print(problem, file=sys.stderr)
    if not problems:
        print("PASS: the libraries built into the app ship with their licences")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
