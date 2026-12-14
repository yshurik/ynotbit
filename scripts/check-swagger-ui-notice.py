#!/usr/bin/env python3
"""Fail when Swagger UI, built into the app for the API explorer, would ship without its licence.

The packages copy licenses/ and THIRD_PARTY.md next to the app (scripts/package-*.sh,
scripts/package-windows.ps1 and the install rules of cmake/qt-app.cmake). Swagger UI's Apache
License 2.0 asks that its licence and its NOTICE go with it, and its bundle carries the code of
other projects under their own licences (swagger-ui-bundle.js.LICENSE.txt).
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
VENDORED = ROOT / "third_party" / "swagger-ui"


def read(path):
    return path.read_text(encoding="utf-8") if path.exists() else ""


def main():
    problems = []
    shipped = read(ROOT / "licenses" / "swagger-ui.txt")
    for part in ("LICENSE", "NOTICE", "swagger-ui-bundle.js.LICENSE.txt"):
        if read(VENDORED / part).strip() not in shipped:
            problems.append(f"licenses/swagger-ui.txt lacks third_party/swagger-ui/{part}")
    version = re.search(r"`swagger-ui-dist` (\d+\.\d+\.\d+)", read(VENDORED / "README.md"))
    if not version:
        problems.append("third_party/swagger-ui/README.md does not say which version is vendored")
    elif f"Swagger UI {version.group(1)}" not in read(ROOT / "THIRD_PARTY.md"):
        problems.append(f"THIRD_PARTY.md does not name Swagger UI {version.group(1)}")
    for problem in problems:
        print(problem, file=sys.stderr)
    if not problems:
        print("PASS: Swagger UI ships with its licence and notices")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
