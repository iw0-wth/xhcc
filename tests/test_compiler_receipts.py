"""Opt-in receipts against an already built SOURCEFINAL compiler; never builds.

XHCC_COMMAND may be a JSON argv prefix; otherwise XHCC_WASM selects the module.
The contract below is an isolated fixture token, not a user build-plan example.
Production callers must bind exact module, ABI, packages and effective flags.
"""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = hashlib.sha256(b'isolated compiler receipt test fixture v1').hexdigest()


class CompilerReceiptTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='compiler-receipt-', dir=ROOT/'build')
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)

    def rel(self, path):
        return path.relative_to(ROOT).as_posix()

    def fixture(self, name, data):
        path = self.directory/name
        path.write_bytes(data)
        return self.rel(path)

    def cc(self, *args, success=True):
        env = os.environ.copy()
        env['XHCC_OUTPUT_POLICY'] = 'no-replace'
        env['XHCC_TMPDIR'] = self.rel(self.directory)
        if env.get('XHCC_COMMAND'):
            command = json.loads(env['XHCC_COMMAND'])
        else:
            command = [env.get('WASMTIME') or shutil.which('wasmtime') or
                       r'C:\Program Files\Wasmtime\bin\wasmtime.exe', 'run', '--dir=.',
                       '--env', 'XHCC_OUTPUT_POLICY=no-replace', '--env',
                       'XHCC_TMPDIR='+self.rel(self.directory),
                       env.get('XHCC_WASM', str(ROOT/'build/wasm/xhcc.wasm')),
                       'arm-none-eabi-gcc']
        result = subprocess.run([*command, *args], cwd=ROOT, env=env,
                                capture_output=True, timeout=180)
        self.assertEqual(result.returncode == 0, success,
                         result.stdout.decode(errors='replace')+result.stderr.decode(errors='replace'))
        self.assertFalse(list(self.directory.glob('*.xhcc-tmp-*')))
        return result

    def paths(self, stem):
        return [self.rel(self.directory/(stem+suffix)) for suffix in ('.o', '.P', '.receipt')]

    def args(self, source, stem):
        obj, dep, receipt = self.paths(stem)
        return ['-c', source, '-o', obj, '-MMD', '-MF', dep,
                '--build-receipt', receipt, '--receipt-contract', CONTRACT]

    def test_success_real_headers_and_unchanged_object(self):
        header = self.fixture('local.h', b'#define VALUE 11\n')
        system = self.fixture('system.h', b'#define SYSTEM 3\n')
        source = self.fixture('ok.c', b'#include "local.h"\n#include <system.h>\nint f(void){return VALUE+SYSTEM;}\n')
        self.cc(*self.args(source, 'ok'), '-isystem', self.rel(self.directory))
        obj, dep, receipt = self.paths('ok')
        lines = (ROOT/receipt).read_text().splitlines()
        self.assertEqual(lines[0], 'XHRECEIPT1')
        self.assertIn('contract\t'+CONTRACT, lines)
        for kind, path in [('object', obj), ('dependency-file', dep),
                           ('source', source), ('input', header), ('input', system)]:
            digest = hashlib.sha256((ROOT/path).read_bytes()).hexdigest()
            self.assertIn(kind+'\t'+digest+'\t'+path, lines)
        self.assertNotIn(system, (ROOT/dep).read_text())  # MMD omission != receipt omission
        plain, plain_dep, _ = self.paths('plain')
        self.cc('-c', source, '-o', plain, '-MMD', '-MF', plain_dep,
                '-isystem', self.rel(self.directory))
        self.assertEqual((ROOT/obj).read_bytes(), (ROOT/plain).read_bytes())

    def test_failures_preserve_existing_files(self):
        source = self.fixture('bad.c', b'int broken( {\n')
        self.cc(*self.args(source, 'bad'), success=False)
        self.assertTrue(all(not (ROOT/p).exists() for p in self.paths('bad')))
        good = self.fixture('good.c', b'int f(void){return 2;}\n')
        obj, dep, receipt = self.paths('collision')
        (ROOT/receipt).write_bytes(b'user receipt sentinel')
        result = self.cc(*self.args(good, 'collision'), success=False)
        self.assertTrue((ROOT/obj).exists())
        self.assertTrue((ROOT/dep).exists())
        self.assertEqual((ROOT/receipt).read_bytes(), b'user receipt sentinel')
        self.assertIn(b'incomplete build', result.stderr)
        obj, dep, receipt = self.paths('dep-collision')
        (ROOT/dep).write_bytes(b'user dep sentinel')
        self.cc(*self.args(good, 'dep-collision'), success=False)
        self.assertFalse((ROOT/receipt).exists())
        self.assertEqual((ROOT/dep).read_bytes(), b'user dep sentinel')

    def test_unsupported_combinations_rejected_before_outputs(self):
        source = self.fixture('source.c', b'int f(void){return 1;}\n')
        for index, extra in enumerate((['-E'], ['-S'], ['-M'], ['-fsyntax-only'],
                                       ['--private-object'], ['--receipt-contract', CONTRACT])):
            args = self.args(source, 'reject'+str(index))+extra
            self.cc(*args, success=False)
            self.assertTrue(all(not (ROOT/p).exists() for p in self.paths('reject'+str(index))))
        obj, dep, receipt = self.paths('pair')
        for extra in (['--build-receipt', receipt], ['--receipt-contract', CONTRACT],
                      ['--build-receipt', receipt, '--receipt-contract', 'bad'],
                      ['--build-receipt', '', '--receipt-contract', CONTRACT]):
            self.cc('-c', source, '-o', obj, '-MMD', '-MF', dep, *extra, success=False)
            self.assertFalse((ROOT/obj).exists())


if __name__ == '__main__':
    unittest.main()
