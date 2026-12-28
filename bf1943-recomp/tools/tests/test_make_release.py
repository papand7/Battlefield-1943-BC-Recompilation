"""Synthetic clean Windows staging test, without any game data or binaries."""
import os
import pathlib
import tempfile
import unittest
from unittest.mock import patch
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import make_release

class WindowsPackageTest(unittest.TestCase):
    def test_clean_windows_package_and_missing_tool(self):
        with tempfile.TemporaryDirectory(prefix='bf clean staging ') as d:
            root = pathlib.Path(d) / 'repo' / 'bf1943-recomp'
            bc = root.parent / 'bfbc1-recomp'
            bc.mkdir(parents=True)
            (root / 'build/xenia_shaders').mkdir(parents=True)
            for x in ('XenonRecomp/XenonRecomp/XenonRecomp.exe',
                      'XenonRecomp/XenonAnalyse/XenonAnalyse.exe', 'xex_dump.exe'):
                tool = root / 'build/recomp-tools' / x
                tool.parent.mkdir(parents=True, exist_ok=True)
                tool.write_text('fixture')
            out = os.path.join(d, 'stage')
            with patch.object(make_release, 'ROOT', str(root)), \
                 patch.object(make_release, 'BC_ROOT', str(bc)), \
                 patch.object(make_release.os, 'name', 'nt'):
                make_release.stage(out)
                for name in ('XenonRecomp.exe', 'XenonAnalyse.exe', 'xex_dump.exe'):
                    self.assertTrue(os.path.isfile(os.path.join(out, 'src', 'tools', 'bin', name)), name)
                self.assertFalse(os.path.exists(os.path.join(out, 'src-bfbc1', 'generated')))
                os.remove(os.path.join(str(root), 'build', 'recomp-tools', 'xex_dump.exe'))
                with self.assertRaisesRegex(SystemExit, 'xex_dump.exe'):
                    make_release.stage(out)

if __name__ == '__main__':
    unittest.main()
