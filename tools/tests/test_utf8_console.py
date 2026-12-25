"""Batch files written in UTF-8 must run from folders outside the code page.

CMake writes its helper .bat files in UTF-8 and cmd.exe reads them in the
console's code page (mstan/psxrecomp#1133: a Cyrillic Windows user name). Each
case runs in a child process, because the console is process-wide state.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
CHILD = r'''
import ctypes, subprocess, sys
sys.path.insert(0, sys.argv[1])
k = ctypes.WinDLL("kernel32")
if sys.argv[3] == "legacy": k.SetConsoleCP(437); k.SetConsoleOutputCP(437)
if sys.argv[3] == "none": assert not k.GetConsoleOutputCP()
if sys.argv[4] == "fix":
    from utf8_console import use_utf8_console
    assert use_utf8_console() and use_utf8_console()
    assert not ctypes.WinDLL("user32").IsWindowVisible(k.GetConsoleWindow())
    assert k.GetConsoleCP() == k.GetConsoleOutputCP() == 65001
flags = 0 if k.GetConsoleOutputCP() else subprocess.CREATE_NO_WINDOW
sys.exit(subprocess.run(["cmd", "/d", "/c", sys.argv[2]], creationflags=flags,
                        capture_output=True).returncode)
'''


@unittest.skipUnless(sys.platform == 'win32', 'cmd.exe code pages are Windows only')
class Utf8ConsoleTest(unittest.TestCase):
    def run_batch(self, console, fix):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / 'Пользователь'
            folder.mkdir()
            (folder / 'ok.txt').write_text('x')
            batch = Path(tmp) / 'step.bat'
            batch.write_bytes(f'@type "{folder}\\ok.txt" || exit /b 7\r\n'.encode('utf-8'))
            flags = subprocess.DETACHED_PROCESS if console == 'none' else subprocess.CREATE_NO_WINDOW
            return subprocess.run([sys.executable, '-c', CHILD, str(TOOLS), str(batch), console, fix],
                                  creationflags=flags, capture_output=True, text=True)

    def test_legacy_code_page_breaks_the_batch_file(self):
        self.assertEqual(self.run_batch('legacy', 'no').returncode, 7)

    def test_inherited_console(self):
        r = self.run_batch('legacy', 'fix')
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_process_without_a_console(self):
        r = self.run_batch('none', 'fix')
        self.assertEqual(r.returncode, 0, r.stderr)


class Utf8ChildOutputTest(unittest.TestCase):
    def test_python_step_reports_its_path_intact(self):
        code = ('import subprocess, sys; sys.path.insert(0, sys.argv[1]);'
                'from utf8_console import use_utf8_console; use_utf8_console();'
                'r = subprocess.run([sys.executable, "-c", "print(chr(0x41f) + chr(0x44c))"],'
                ' capture_output=True); sys.exit(r.stdout.decode("utf-8").strip() != chr(0x41f) + chr(0x44c))')
        env = {k: v for k, v in os.environ.items() if k not in ('PYTHONUTF8', 'PYTHONIOENCODING')}
        r = subprocess.run([sys.executable, '-c', code, str(TOOLS)], env=env, capture_output=True, text=True,
                           creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
