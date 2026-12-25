"""Make the batch files a build generates readable from any folder (Windows).

CMake's Ninja generator moves long custom commands into .bat files and writes
them as UTF-8, but cmd.exe decodes a batch file with the code page of the
console it runs in (437, 866, ...). A toolchain or project under a folder such
as C:\\Users\\<Cyrillic name> then turns into a path that does not exist, and
the build stops with "The system cannot find the path specified."

Build children inherit this process's console, so giving that console the
UTF-8 code page once, before the first build, fixes every generated file.

Python steps have the same problem in the other direction: into a pipe they
print in the legacy code page, so the paths they report back arrive as "????".
They are told to print UTF-8, which is what their callers read.
"""
from __future__ import annotations

import atexit
import os
import subprocess
import sys

CP_UTF8 = 65001


def _attach_hidden_console(kernel32) -> bool:
    """Give a process without a console one that never shows a window.

    AllocConsole would flash a window, and children started with
    CREATE_NO_WINDOW would each get a new console with the old code page. Borrow
    the invisible console of a short-lived child instead: it lives on while
    this process is attached to it.
    """
    cmd = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "cmd.exe")
    try:
        # It prints once its console exists, then waits for stdin to close.
        child = subprocess.Popen(
            [cmd, "/d", "/c", "echo ready& set /p _="],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW)
    except OSError:
        return False
    try:
        child.stdout.readline()
        return bool(kernel32.AttachConsole(child.pid))
    finally:
        child.stdin.close()
        child.stdout.close()
        child.wait()


def use_utf8_console() -> bool:
    """Put this process's console, and so its children's, in UTF-8.

    Python children print UTF-8 into pipes from here on, on every platform.
    Returns True when batch files are read as UTF-8 too. Safe to call
    repeatedly. A console shared with the user's shell gets its code pages back
    when this process exits.
    """
    os.environ["PYTHONIOENCODING"] = "utf-8:replace"
    if sys.platform != "win32":
        return True
    import ctypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    if not kernel32.GetConsoleOutputCP() and not _attach_hidden_console(kernel32):
        return False
    before = kernel32.GetConsoleCP(), kernel32.GetConsoleOutputCP()
    if before == (CP_UTF8, CP_UTF8):
        return True
    if not (kernel32.SetConsoleCP(CP_UTF8) and kernel32.SetConsoleOutputCP(CP_UTF8)):
        return False
    atexit.register(kernel32.SetConsoleCP, before[0])
    atexit.register(kernel32.SetConsoleOutputCP, before[1])
    return True
