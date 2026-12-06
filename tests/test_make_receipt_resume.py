"""Real SOURCEFINAL make/compile/link receipt resume; never builds a module.

XHCCM_COMMAND selects the already built app as in test_make. The trusted caller
binds each source identity, normalized effective codegen argv, exact module and
all package file content in a per-TU contract; output generation paths are not
codegen inputs. This demonstrates caller intent, not authentication against a
malicious plan author. Keep the workspace exclusive while verifying/building.
Plan grammar: XHREUSE1 LF; target TAB contract64 TAB receipt LF (max 512 rows,
256 KiB, 511-byte POSIX paths). Make currently requires paths without whitespace
or make/argv quoting metacharacters, including the receipt's resolved object.
Use $^ (or $(filter %.o,$^)) in linker recipes: literal argv are never rewritten.
New object and final ELF/BIN generation paths must be unused. Core verification
adds <=256 KiB requested heap serially to make graph/plan and live resource set;
it is freed before the next receipt or any compiler invocation.
"""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import subprocess
import tempfile
import unittest

from test_make import ROOT, command

spec = importlib.util.spec_from_file_location('resume_hostres', ROOT/'tools/prepare_resources.py')
hostres = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hostres)


class MakeReceiptResume(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()
        module = next((Path(arg) for arg in cls.command if arg.endswith('.wasm')), None)
        if module is None:
            raise RuntimeError('real module required in XHCCM_COMMAND for module-bound contracts')
        if not module.is_absolute():
            module = ROOT/module
        cls.module_digest = hashlib.sha256(module.read_bytes()).hexdigest()
        # Include every package resource, conservatively. Different packages can
        # use a narrower codegen closure; unrelated source/header edits are not
        # part of this key and invalidate only receipts that actually used them.
        cls.package_digest = hashlib.sha256()
        for path in sorted((ROOT/'packages').rglob('*')):
            if path.is_file():
                cls.package_digest.update(path.relative_to(ROOT).as_posix().encode()+b'\0')
                cls.package_digest.update(hashlib.sha256(path.read_bytes()).digest())
        cls.package_digest = cls.package_digest.hexdigest()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='make-resume-', dir=ROOT)
        self.addCleanup(self.tmp.cleanup)
        self.directory = Path(self.tmp.name)
        self.relative = self.directory.relative_to(ROOT).as_posix()
        self.put('a.h', '#define A 11\n')
        self.put('a.c', '#include "a.h"\nint a(void){return A;}\n')
        self.put('b.c', 'int b(void){return 17;}\n')
        self.good_c = 'int a(void); int b(void); int entry(void){return a()+b();}\n'
        self.put('c.c', self.good_c)
        self.keys = {name: self.contract(name) for name in 'abc'}
        self.seal()

    def put(self, name, data):
        (self.directory/name).write_text(data, encoding='utf-8', newline='\n')

    def contract(self, name, module=None):
        values = dict(domain='xhcc-resume-test-per-tu-v1',
                      module=module or self.module_digest,
                      packages=self.package_digest,
                      source=self.relative+'/'+name+'.c',
                      effective_argv=['arm-none-eabi-gcc', '--package-root', '../packages',
                                      '-c', self.relative+'/'+name+'.c', '-MMD'])
        return hashlib.sha256(json.dumps(values, sort_keys=True).encode()).hexdigest()

    def seal(self):
        inputs = ['a.c', 'a.h', 'b.c', 'c.c']
        if (self.directory/'reuse.txt').exists():
            inputs.append('reuse.txt')
        hostres.prepare_manifest(self.directory, 'resources.txt', inputs=inputs)

    def generation(self, generation):
        (self.directory/generation).mkdir()
        objects = ' '.join(generation+'/'+n+'.o' for n in 'abc')
        lines = ['all: '+generation+'/image.elf '+generation+'/image.bin']
        for name in 'abc':
            obj = generation+'/'+name+'.o'
            lines += [obj+': '+name+'.c',
                      '\t$(CC) --package-root ../packages -c $< -o $@ -MMD -MF '+
                      generation+'/'+name+'.P --build-receipt '+generation+'/'+name+
                      '.receipt --receipt-contract '+self.keys[name]]
        for suffix, fmt in [('elf', 'elf'), ('bin', 'binary')]:
            lines += [generation+'/image.'+suffix+': '+objects,
                      '\txhlinker --package-root ../packages -e entry --oformat '+fmt+' -o $@ $^']
        self.put('Makefile', '\n'.join(lines)+'\n')

    def plan(self, generation, previous='old', keys=None):
        keys = keys or self.keys
        text = 'XHREUSE1\n'+''.join(generation+'/'+n+'.o\t'+keys[n]+'\t'+
                                   previous+'/'+n+'.receipt\n' for n in 'abc')
        self.put('reuse.txt', text)
        self.seal()  # trusted caller binds the selected plan before make runs
        return text

    def run_make(self, *args, success=True, manifest=True):
        options = ['--resource-manifest=resources.txt'] if manifest else []
        env = os.environ.copy()
        env['XHCC_OUTPUT_POLICY'] = 'no-replace'
        # WASI does not inherit the host environment implicitly.
        prefix = list(self.command)
        wasm = next((i for i, s in enumerate(prefix) if s.endswith('.wasm')), None)
        if wasm is not None:
            prefix[wasm:wasm] = ['--env', 'XHCC_OUTPUT_POLICY=no-replace']
        result = subprocess.run([*prefix, 'make', 'arm-none-eabi-gcc', *options,
                                 '-C', self.relative, *args], cwd=ROOT, env=env,
                                capture_output=True, text=True, timeout=180)
        self.assertEqual(result.returncode == 0, success, result.stdout+result.stderr)
        self.assertFalse(list(self.directory.rglob('*.xhcc-tmp-*')))
        return result

    def old(self):
        self.generation('old')
        result = self.run_make()
        self.assertEqual(result.stdout.count(' -c '), 3)
        return {p.name: (p.read_bytes(), p.stat().st_mtime_ns)
                for p in (self.directory/'old').iterdir()}

    def assert_old(self, before):
        self.assertEqual(before, {p.name: (p.read_bytes(), p.stat().st_mtime_ns)
                                 for p in (self.directory/'old').iterdir()})

    def test_interrupted_three_sources_resume_and_fresh_ELF_BIN(self):
        self.put('c.c', 'int broken( {\n')
        self.seal()
        self.generation('old')
        first = self.run_make(success=False)
        self.assertEqual(first.stdout.count(' -c '), 3)
        self.assertTrue((self.directory/'old/a.receipt').exists())
        self.assertTrue((self.directory/'old/b.receipt').exists())
        self.assertFalse((self.directory/'old/c.receipt').exists())
        before = {p.name: (p.read_bytes(), p.stat().st_mtime_ns)
                  for p in (self.directory/'old').iterdir()}
        self.put('c.c', self.good_c)
        self.seal()  # caller explicitly authorizes the repaired source snapshot
        self.generation('next')
        self.plan('next')
        result = self.run_make('--reuse-receipts', 'reuse.txt')
        self.assertEqual(result.stdout.count(' -c '), 1)
        self.assertEqual(result.stdout.count('xhlinker '), 2)
        self.assertIn('receipt reuse: next/a.o', result.stderr)
        self.assertIn('receipt reuse: next/b.o', result.stderr)
        self.assertIn('receipt miss: next/c.o', result.stderr)
        for name in 'ab':
            self.assertFalse((self.directory/('next/'+name+'.o')).exists())
        for line in result.stdout.splitlines():
            if line.startswith('xhlinker '):
                self.assertIn('old/a.o old/b.o next/c.o', line)
        self.assert_old(before)
        # Reuse is a reference, so the caller carries forward each original
        # receipt path rather than pretending next/a.o and next/b.o were copied.
        self.generation('third')
        self.put('reuse.txt', 'XHREUSE1\n'+''.join(
            'third/'+n+'.o\t'+self.keys[n]+'\t'+
            ('old/' if n in 'ab' else 'next/')+n+'.receipt\n' for n in 'abc'))
        self.seal()
        third = self.run_make('--reuse-receipts=reuse.txt')
        self.assertNotIn(' -c ', third.stdout)
        self.assertEqual(third.stdout.count('xhlinker '), 2)
        for line in third.stdout.splitlines():
            if line.startswith('xhlinker '):
                self.assertIn('old/a.o old/b.o next/c.o', line)
        self.assertTrue(all(not (self.directory/('third/'+n+'.o')).exists() for n in 'abc'))
        self.assert_old(before)
        self.generation('fresh')
        baseline = self.run_make()
        self.assertEqual(baseline.stdout.count(' -c '), 3)
        for suffix in ('elf', 'bin'):
            self.assertEqual((self.directory/('next/image.'+suffix)).read_bytes(),
                             (self.directory/('fresh/image.'+suffix)).read_bytes())
            self.assertEqual((self.directory/('third/image.'+suffix)).read_bytes(),
                             (self.directory/('fresh/image.'+suffix)).read_bytes())

    def test_verified_leaf_is_available_to_implicit_link_rule(self):
        self.old()
        (self.directory/'next').mkdir()
        self.put('Makefile', 'all: next/a.elf\n%.elf: %.o\n'
                 '\txhlinker --package-root ../packages -e a -o $@ $^\n')
        self.put('reuse.txt', 'XHREUSE1\nnext/a.o\t'+self.keys['a']+'\told/a.receipt\n')
        self.seal()
        result = self.run_make('--reuse-receipts=reuse.txt')
        self.assertNotIn(' -c ', result.stdout)
        self.assertIn('-o next/a.elf old/a.o', result.stdout)
        self.assertEqual((self.directory/'next/a.elf').read_bytes()[:4], b'\x7fELF')

    def test_header_change_invalidates_only_affected_receipt(self):
        self.old()
        self.put('a.h', '#define A 99\n')
        self.seal()
        self.generation('next')
        self.plan('next')
        result = self.run_make('--reuse-receipts=reuse.txt')
        self.assertEqual(result.stdout.count(' -c '), 1)
        self.assertIn('receipt miss: next/a.o', result.stderr)
        self.assertIn('receipt reuse: next/b.o', result.stderr)
        self.assertIn('receipt reuse: next/c.o', result.stderr)

    def test_object_dependency_truncation_and_wrong_module_miss(self):
        self.old()
        cases = [('object', 'old/a.o'), ('dependency', 'old/a.P'),
                 ('truncated', 'old/a.receipt'), ('wrong-module', None)]
        for index, (kind, path) in enumerate(cases):
            with self.subTest(kind=kind):
                saved = (self.directory/path).read_bytes() if path else None
                if path:
                    (self.directory/path).write_bytes(saved[:15] if kind=='truncated' else b'damaged')
                generation = 'next'+str(index)
                self.generation(generation)
                keys = dict(self.keys)
                if not path:
                    keys['a'] = self.contract('a', module='0'*64)
                self.plan(generation, keys=keys)
                result = self.run_make('--reuse-receipts=reuse.txt')
                self.assertEqual(result.stdout.count(' -c '), 1)
                self.assertIn('receipt miss: '+generation+'/a.o', result.stderr)
                if path:
                    (self.directory/path).write_bytes(saved)

    def test_existing_new_target_rejected_even_without_receipt(self):
        self.old()
        for index, existing in enumerate(('a.o', 'b.o')):
            generation = 'next'+str(index)
            self.generation(generation)
            self.plan(generation, previous='missing')
            path = self.directory/generation/existing
            path.write_bytes(b'unknown existing generation output')
            result = self.run_make('--reuse-receipts=reuse.txt', success=False)
            self.assertIn('choose new generation', result.stderr)
            self.assertNotIn(' -c ', result.stdout)
            self.assertNotIn('receipt miss:', result.stderr)
            self.assertEqual(path.read_bytes(), b'unknown existing generation output')

    def test_plan_syntax_duplicate_and_limits_before_receipt_IO(self):
        self.generation('next')
        valid = self.plan('next', previous='missing')
        row = valid.splitlines(keepends=True)[1]
        for text in (valid+row, valid+'bad\n', valid[:-1], 'XHREUSE1\n'+
                     'x\t'+'0'*64+'\t'+'p'*512+'\n',
                     'XHREUSE1\n'+''.join('x'+str(i)+'\t'+'0'*64+'\tmissing\n' for i in range(513)),
                     'XHREUSE1\n'+('x'*262144)):
            self.put('reuse.txt', text)
            self.seal()
            result = self.run_make('--reuse-receipts=reuse.txt', success=False)
            self.assertNotIn('receipt miss:', result.stderr)
            self.assertNotIn(' -c ', result.stdout)
        self.put('reuse.txt', valid)
        result = self.run_make('--reuse-receipts=reuse.txt', manifest=False, success=False)
        self.assertIn('requires --resource-manifest', result.stderr)

    def test_invalid_UTF8_and_resource_or_phony_conflicts(self):
        self.generation('next')
        bad = b'XHREUSE1\nnext/\xc0\xaf.o\t'+b'0'*64+b'\tmissing\n'
        (self.directory/'reuse.txt').write_bytes(bad)
        self.seal()
        result = self.run_make('--reuse-receipts=reuse.txt', success=False)
        self.assertNotIn('receipt miss:', result.stderr)
        for target in ('a.c', 'phony'):
            self.put('Makefile', 'all: phony\n.PHONY: phony\nphony:\n\techo SHOULD-NOT-RUN\n')
            # a.c is an input; declare it as a prepared output too for conflict.
            hostres.prepare_manifest(self.directory, 'resources.txt',
                                     inputs=['a.c', 'a.h', 'b.c', 'c.c'], outputs=['a.c'])
            self.put('reuse.txt', 'XHREUSE1\n'+target+'\t'+self.keys['a']+'\tmissing\n')
            hostres.prepare_manifest(self.directory, 'resources.txt',
                                     inputs=['a.c', 'a.h', 'b.c', 'c.c', 'reuse.txt'], outputs=['a.c'])
            result = self.run_make('--reuse-receipts=reuse.txt', success=False)
            self.assertIn('conflicts with resource or .PHONY', result.stderr)
            self.assertNotIn('SHOULD-NOT-RUN', result.stdout)
            self.assertNotIn('receipt miss:', result.stderr)

    def test_force_reuse_rejected_before_parse_and_receipt_IO(self):
        self.put('Makefile', '$(info PARSE-MARKER)\n$(error PARSE-FAILURE)\n')
        for force in ('-B', '--always-make'):
            result = self.run_make('--reuse-receipts=missing-plan', force, success=False)
            self.assertIn('cannot be combined', result.stderr)
            self.assertNotIn('PARSE-MARKER', result.stdout)
            self.assertNotIn('cannot read reuse plan', result.stderr)

    def test_stale_resource_gate_precedes_parse_and_plan_open(self):
        self.put('Makefile', '$(info PARSE-MARKER)\n$(error PARSE-FAILURE)\n')
        self.put('a.c', 'changed after resource snapshot\n')
        result = self.run_make('--reuse-receipts=does-not-exist', success=False)
        self.assertIn('resource manifest validation failed', result.stderr)
        self.assertNotIn('PARSE-MARKER', result.stdout)
        self.assertNotIn('PARSE-FAILURE', result.stderr)
        self.assertNotIn('cannot read reuse plan', result.stderr)


if __name__ == '__main__':
    unittest.main()
