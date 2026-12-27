#!/usr/bin/env python3
"""A new shard is loaded once by the compiler, under its staged name, before the game can see it (macOS)."""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import compile_overlays  # noqa: E402


class FirstLoadBeforePublication(unittest.TestCase):
    def publish(self, platform: str) -> list[str]:
        order: list[str] = []
        real_replace = os.replace

        def compile_stub(_c_path, staged, *_args, **_kwargs):
            Path(staged).write_bytes(b'library')
            return True

        def load(path):
            order.append('load ' + ('staged' if '.tmp.' in path else 'final'))
            raise OSError('not a real library')

        def replace(source, target):
            order.append('publish')
            real_replace(source, target)

        with tempfile.TemporaryDirectory() as directory, \
                mock.patch.object(compile_overlays, '_compile_dll_direct', compile_stub), \
                mock.patch.object(compile_overlays.sys, 'platform', platform), \
                mock.patch('ctypes.CDLL', load), \
                mock.patch.object(compile_overlays.os, 'replace', replace):
            self.assertTrue(compile_overlays.compile_dll(
                'shard.c', os.path.join(directory, 'shard.so'), []))
        return order

    def test_macos_loads_the_staged_file_first(self):
        self.assertEqual(self.publish('darwin'), ['load staged', 'publish'])

    def test_other_systems_publish_without_loading(self):
        self.assertEqual(self.publish('linux'), ['publish'])


if __name__ == '__main__':
    unittest.main()
