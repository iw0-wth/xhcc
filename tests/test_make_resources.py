"""Explicit prepared-resource gate; build xhccm separately first.

Fixtures deliberately compute their own fingerprints, independent of the host
producer. XHCCM_RESOURCE_GATE_ONLY=1 skips the actual compiler integration for
private native make harnesses. The manifest is trusted author intent, verifies
only listed inputs/outputs/directories, and assumes an exclusive workspace after
entry verification. It does not bind current argv to a profile or authenticate
resources. A phony conflict is detected when visited, not atomically for the
whole graph; prior independent recipes are not rolled back.
"""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_make import ROOT, command


def digest(data):
    return hashlib.sha256(data).hexdigest()


class MakeResources(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='make-resources-', dir=ROOT)
        self.directory = Path(self.tmp.name)
        self.relative = self.directory.relative_to(ROOT).as_posix()
        (self.directory / 'input.txt').write_bytes(b'author input\n')
        (self.directory / 'generated.h').write_bytes(b'#define VALUE 7\n')
        (self.directory / 'sources').mkdir()
        (self.directory / 'sources' / 'one.c').write_bytes(b'one\n')
        self.makefile('all: generated.h\n\tcp generated.h sentinel\n'
                      'generated.h: FORCE\n\tcp input.txt generated.h\n'
                      '.PHONY: FORCE\nFORCE:\n\tcp input.txt forced\n')
        self.manifest()

    def tearDown(self):
        self.tmp.cleanup()

    def makefile(self, text):
        (self.directory / 'Makefile').write_text(text)

    def manifest(self, outputs=('generated.h',)):
        records = [('input', 'input.txt'), *[('output', name) for name in outputs]]
        lines = ['XHRESOURCES 1']
        for kind, name in records:
            lines.append(f'{kind}\t{digest((self.directory / name).read_bytes())}\t{name}')
        entries = sorted((self.directory / 'sources').iterdir(), key=lambda p: p.name.encode())
        data = b''.join((b'D' if p.is_dir() else b'F') + b'\t' + p.name.encode() + b'\n'
                        for p in entries)
        lines.append(f'directory\t{digest(data)}\tsources')
        (self.directory / 'resources.txt').write_text('\n'.join(lines) + '\n')

    def run_make(self, *args, success=True, raw=False):
        prefix = [args[0]] if args and args[0] == 'arm-none-eabi-gcc' else []
        rest = args[1:] if prefix else args
        options = list(args) if raw else [*prefix, '--resource-manifest', 'resources.txt',
                                         *rest, '-C', self.relative]
        result = subprocess.run([*self.command, 'make', *options], cwd=ROOT,
                                text=True, capture_output=True, timeout=90)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result

    def assert_gate_rejected(self, *args):
        # Parsing either of these expansions would expose a missing strict gate.
        self.makefile('$(info PARSE-SIDE-EFFECT)\n$(error PARSE-ERROR)\n'
                      'all:\n\tcp input.txt sentinel\n')
        result = self.run_make(*args, success=False)
        self.assertIn('resource manifest', result.stderr)
        self.assertNotIn('PARSE-SIDE-EFFECT', result.stdout)
        self.assertNotIn('PARSE-ERROR', result.stderr)
        self.assertFalse((self.directory / 'sentinel').exists())
        self.assertFalse((self.directory / 'forced').exists())

    def test_validated_leaf_skips_FORCE_and_always_make(self):
        path = self.directory / 'generated.h'
        before = (path.read_bytes(), path.stat().st_mtime_ns)
        for args in ((), ('-B',), ('--always-make',)):
            with self.subTest(args=args):
                self.run_make(*args)
                self.assertEqual((path.read_bytes(), path.stat().st_mtime_ns), before)
                self.assertEqual((self.directory / 'sentinel').read_bytes(), before[0])
                self.assertFalse((self.directory / 'forced').exists())

    def test_modified_and_deleted_input_or_output_reject_before_parse(self):
        for name in ('input.txt', 'generated.h'):
            for deleted in (False, True):
                with self.subTest(name=name, deleted=deleted):
                    path = self.directory / name
                    old = path.read_bytes()
                    if deleted:
                        path.unlink()
                    else:
                        path.write_bytes(b'stale\n')
                    self.assert_gate_rejected()
                    path.write_bytes(old)

    def test_added_directory_entry_rejects_even_dry_run(self):
        (self.directory / 'sources' / '.new.c').write_bytes(b'added\n')
        self.assert_gate_rejected('-n')

    def test_unknown_malformed_and_missing_manifest(self):
        for data in ('garbage\n', 'XHRESOURCES 1\nunknown\t' + '0' * 64 + '\tx\n',
                     'XHRESOURCES 1\noutput\tnot-a-hash\tgenerated.h\n', None):
            with self.subTest(data=data):
                path = self.directory / 'resources.txt'
                if data is None:
                    path.unlink()
                else:
                    path.write_text(data)
                self.assert_gate_rejected()

    def test_manifest_option_before_and_after_C_uses_final_cwd(self):
        for args in (['--resource-manifest=resources.txt', '-C', self.relative],
                     ['-C', self.relative, '--resource-manifest', 'resources.txt'],
                     ['--resource-manifest', 'resources.txt', '-C', self.relative, '-C', 'sources', '-C', '..']):
            with self.subTest(args=args):
                self.run_make(*args, raw=True)
                self.assertFalse((self.directory / 'forced').exists())

    def test_option_errors_and_missing_C_value(self):
        for args in (['--resource-manifest'], ['--resource-manifest='],
                     ['--resource-manifest', 'resources.txt', '--resource-manifest=resources.txt'],
                     ['--resource-manifest', 'resources.txt', '-C']):
            with self.subTest(args=args):
                result = self.run_make('-C', self.relative, *args, raw=True, success=False)
                self.assertIn('xhccm make:', result.stderr)
                self.assertFalse((self.directory / 'sentinel').exists())

    def test_unlisted_target_and_parent_incremental_behavior(self):
        self.makefile('parent: ordinary\n\tcp $< $@\n'
                      'ordinary: generated.h\n\tcp $< $@\n'
                      'generated.h: FORCE\n\tcp input.txt $@\n'
                      '.PHONY: FORCE\nFORCE:\n\tcp input.txt forced\n')
        first = self.run_make()
        self.assertIn('cp generated.h ordinary', first.stdout)
        self.assertIn('cp ordinary parent', first.stdout)
        paths = [self.directory / name for name in ('generated.h', 'ordinary', 'parent')]
        self.assertEqual([p.read_bytes() for p in paths], [paths[0].read_bytes()] * 3)
        before = [p.stat().st_mtime_ns for p in paths]
        self.assertEqual(self.run_make().stdout, '')
        self.assertEqual([p.stat().st_mtime_ns for p in paths], before)
        # An ordinary unlisted target is still rebuilt and propagates changed.
        (self.directory / 'ordinary').unlink()
        os.utime(self.directory / 'parent', (2_000_000_000, 2_000_000_000))
        result = self.run_make()
        self.assertIn('cp ordinary parent', result.stdout)
        self.assertFalse((self.directory / 'forced').exists())

    def test_exact_logical_name_only(self):
        self.makefile('all: ./generated.h\n./generated.h: FORCE\n\tcp input.txt $@\n'
                      '.PHONY: FORCE\nFORCE:\n')
        self.run_make()
        self.assertEqual((self.directory / 'generated.h').read_bytes(), b'author input\n')

    def test_phony_resource_conflict_fails_before_its_recipe(self):
        self.makefile('.PHONY: generated.h\ngenerated.h:\n\tcp input.txt sentinel\n')
        result = self.run_make('generated.h', success=False)
        self.assertIn('resource target conflicts with .PHONY', result.stderr)
        self.assertFalse((self.directory / 'sentinel').exists())

    def test_valid_manifest_parse_error_leaves_output_intact(self):
        old = (self.directory / 'generated.h').read_bytes()
        self.makefile('$(error PARSE-ERROR)\n')
        self.assertIn('PARSE-ERROR', self.run_make(success=False).stderr)
        self.assertEqual((self.directory / 'generated.h').read_bytes(), old)
        self.makefile('all: generated.h\n')
        self.run_make()

    def test_real_compiler_header_ELF_incremental_and_stale_preserves_object(self):
        if os.environ.get('XHCCM_RESOURCE_GATE_ONLY') == '1':
            self.skipTest('private native harness has no compiler')
        (self.directory / 'tiny.c').write_text('#include "generated.h"\nint tiny(void){return VALUE;}\n')
        self.makefile('tiny.o: tiny.c generated.h\n'
                      '\t$(CC) --package-root ../packages -c $< -o $@\n'
                      'generated.h: FORCE\n\tunsupported-generator $@\n.PHONY: FORCE\nFORCE:\n')
        self.run_make('arm-none-eabi-gcc')
        path = self.directory / 'tiny.o'
        old = (path.read_bytes(), path.stat().st_mtime_ns)
        self.assertEqual(old[0][:4], b'\x7fELF')
        self.assertEqual(int.from_bytes(old[0][18:20], 'little'), 40)
        self.assertEqual(self.run_make('arm-none-eabi-gcc').stdout, '')
        (self.directory / 'generated.h').write_text('#define VALUE 8\n')
        self.run_make('arm-none-eabi-gcc', success=False)
        self.assertEqual((path.read_bytes(), path.stat().st_mtime_ns), old)


if __name__ == '__main__':
    unittest.main()
