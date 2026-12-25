import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import title_build_data


class TitleRevisionTest(unittest.TestCase):
    def prepare(self, root):
        data = {'title': {'generated_dir': 'generated', 'name': '@REVISION@'}, 'build': {}}
        title_build_data.prepare(data, root, root / 'build', 'release')
        return data['title']['name']

    def test_builds_on_a_pc_without_git(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {'PATH': tmp}), \
                mock.patch.object(title_build_data.subprocess, 'run', side_effect=FileNotFoundError):
            self.assertEqual(self.prepare(Path(tmp)), 'nogit')

    def test_builds_from_a_source_copy(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {'GIT_CEILING_DIRECTORIES': str(Path(tmp).parent)}):
            self.assertEqual(self.prepare(Path(tmp)), 'nogit')


if __name__ == '__main__':
    unittest.main()
