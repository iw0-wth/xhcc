"""Dependency publication regressions against an already built real compiler.

Run after SOURCEFINAL/EXECREADY; never builds or mutates the compiler. Set
XHCC_WASM for the WASI module; optional XHCC_NATIVE runs the same fixtures via
its modern driver. Each case owns fresh no-replace outputs. Publication of an
object and its dependencies has no paired atomic guarantee: if the second
publication fails, the object remains and needs explicit recovery before retry.
"""
from pathlib import Path
import os
import json
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMPILER = Path(os.environ.get('XHCC_WASM', str(ROOT/'build/wasm/xhcc.wasm')))
WASMTIME = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'


class DependencyRetryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='dependency-retry-', dir=ROOT/'build')
        self.directory = Path(self.temp.name)
        self.addCleanup(self.temp.cleanup)

    def relative(self, path):
        return str(path.relative_to(ROOT)).replace('\\', '/')

    def fixture(self, name, content):
        path = self.directory/name
        path.write_bytes(content)
        return self.relative(path)

    def cc(self, *args, success=True, native=False):
        env = os.environ.copy()
        env['XHCC_OUTPUT_POLICY'] = 'no-replace'
        env['XHCC_TMPDIR'] = self.relative(self.directory)
        if native:
            command = json.loads(os.environ['XHCC_NATIVE_COMMAND']) if os.environ.get('XHCC_NATIVE_COMMAND') else [os.environ['XHCC_NATIVE']]
        elif os.environ.get('XHCC_COMMAND'):
            command = json.loads(os.environ['XHCC_COMMAND'])
        else:
            command = [WASMTIME, 'run', '--dir=.',
                       '--env', 'XHCC_OUTPUT_POLICY=no-replace',
                       '--env', 'XHCC_TMPDIR='+self.relative(self.directory),
                       str(COMPILER), 'arm-none-eabi-gcc']
        result = subprocess.run([*command, *map(str, args)], cwd=ROOT, env=env,
                                capture_output=True, timeout=180)
        self.assertEqual(result.returncode == 0, success,
                         result.stdout.decode(errors='replace')+result.stderr.decode(errors='replace'))
        self.assertFalse(list(self.directory.glob('*.xhcc-tmp-*')), 'temporary spool leaked')
        return result

    def exercise(self, native=False):
        header = self.fixture('local.h', b'#define VALUE 7\n')
        completed_source = self.fixture('completed.c', b'int completed(void){return 9;}\n')
        completed_obj = self.directory/'completed.o'
        completed_dep = self.directory/'completed.P'
        self.cc('-MMD', '-MF', self.relative(completed_dep), '-c', completed_source,
                '-o', self.relative(completed_obj), native=native)
        previous = (completed_obj.read_bytes(), completed_dep.read_bytes())
        for index, bad in enumerate((b'int broken( {\n',
                                     b'int broken(void){return missing_variable;}\n')):
            source = self.fixture('retry%d.c'%index, b'#include "local.h"\n'+bad)
            obj = self.directory/('retry%d.o'%index)
            dep = self.directory/('retry%d.P'%index)
            args = ('-MMD', '-MF', self.relative(dep), '-c', source, '-o', self.relative(obj))
            self.cc(*args, success=False, native=native)
            self.assertFalse(obj.exists())
            self.assertFalse(dep.exists())
            # Failure must neither replace nor delete an existing user depfile.
            dep.write_bytes(b'user sentinel\n')
            self.cc(*args, success=False, native=native)
            self.assertEqual(dep.read_bytes(), b'user sentinel\n')
            dep.unlink()  # fixture-owned sentinel only
            (ROOT/source).write_bytes(b'#include "local.h"\nint fixed(void){return VALUE;}\n')
            self.cc(*args, native=native)
            self.assertTrue(obj.exists())
            expected = (self.relative(obj)+': '+source+' '+header+'\n').encode()
            self.assertEqual(dep.read_bytes(), expected)
            self.assertEqual((completed_obj.read_bytes(), completed_dep.read_bytes()), previous,
                             'retry of failed TU changed a completed TU')
            # -M/-MM succeed before parse/sema, preserving their original point.
            (ROOT/source).write_bytes(b'#include "local.h"\n'+bad)
            for flag in ('-M', '-MM'):
                only = self.directory/('only%d%s.P'%(index, flag[1:]))
                self.cc(flag, '-MF', self.relative(only), source, native=native)
                self.assertIn(header.encode(), only.read_bytes())

        source = self.fixture('write-failure.c', b'int good(void){return 3;}\n')
        obj = self.directory/'old.o'
        obj.write_bytes(b'user object sentinel')
        dep = self.directory/'write-failure.P'
        self.cc('-MMD', '-MF', self.relative(dep), '-c', source,
                '-o', self.relative(obj), success=False, native=native)
        self.assertEqual(obj.read_bytes(), b'user object sentinel')
        self.assertFalse(dep.exists(), 'object write failure published dependencies')
        obj.unlink()  # fixture-owned sentinel only
        self.cc('-MMD', '-MF', self.relative(dep), '-c', source, '-o', self.relative(obj), native=native)
        self.assertTrue(dep.exists())

        # A dependency publication collision preserves both old dependency and
        # new object. This is deliberately not a full retry transaction.
        source = self.fixture('publish-failure.c', b'int good(void){return 4;}\n')
        dep = self.directory/'occupied.P'
        dep.write_bytes(b'old dependency sentinel')
        obj = self.directory/'published.o'
        result = self.cc('-MMD', '-MF', self.relative(dep), '-c', source,
                         '-o', self.relative(obj), success=False, native=native)
        self.assertTrue(obj.exists())
        self.assertEqual(dep.read_bytes(), b'old dependency sentinel')
        self.assertIn(b'no paired atomic guarantee', result.stderr)

        source = self.fixture('stdout.c', b'int broken( {\n')
        result = self.cc('-MMD', '-MF', '-', '-c', source,
                         '-o', self.relative(self.directory/'stdout.o'), success=False, native=native)
        self.assertIn(source.encode(), result.stdout)  # stdout cannot roll back

    def test_wasi(self):
        self.exercise()

    @unittest.skipUnless(os.environ.get('XHCC_NATIVE'), 'set XHCC_NATIVE for existing native compiler')
    def test_native(self):
        self.exercise(native=True)


if __name__ == '__main__':
    unittest.main()
