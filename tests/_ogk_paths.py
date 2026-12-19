"""Path helpers for test wrappers invoked by CTest.

CTest may pass Windows-style paths (e.g. D:/a/OGK-Agent/build/ogk_compare.exe)
to a POSIX/MSYS2 Python interpreter, which cannot open/execute them directly.
This module resolves an executable path by trying the raw path first and then a
MSYS2-style path (/drive/...) when the raw form is unavailable. It is
pathness-agnostic: on native Windows or POSIX systems the raw path is used.
"""

import os
import re
import sys


def _windows_to_msys(path):
    # Convert "D:/a/b" -> "/d/a/b" (MSYS2/Cygwin /drive mapping, lowercase).
    match = re.match(r"^([A-Za-z]):/(.*)$", path)
    if match:
        return "/{}/{}".format(match.group(1).lower(), match.group(2))
    return None


def resolve_executable(raw):
    """Return a path usable by the current interpreter to execute `raw`.

    Tries `raw` as-is; if that does not exist and a MSYS2 conversion exists and
    exists, returns the converted path. Always returns `raw` if neither exists
    (letting the OS produce the natural error).
    """
    if not raw:
        return raw
    if os.path.exists(raw):
        return raw
    converted = _windows_to_msys(raw)
    if converted and converted != raw and os.path.exists(converted):
        return converted
    return raw


def resolve_script(raw):
    """Resolve a Python script path the way CTest/interpreter needs it."""
    return resolve_executable(raw)


if __name__ == "__main__":
    # Utility: print the resolved path of argv[1] (for debugging/troubleshooting).
    if len(sys.argv) > 1:
        print(resolve_executable(sys.argv[1]))