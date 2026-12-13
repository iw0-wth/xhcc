"""Real production resource gate and optional compiler stage progress.
Resource CC/RUN follow test_resource_manifest.py. XH_PROGRESS_COMPILER is JSON
compiler argv (including a WASI runner when needed); absent compiler skips only
compiler integration checks. No progress environment is inherited accidentally.
Phase 'end' means the operation returned, not a promise of successful output.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
import test_resource_manifest as resource


class ProgressStages(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        resource.ResourceManifest.setUpClass()
        cls.gate = resource.ResourceManifest

    @classmethod
    def tearDownClass(cls):
        cls.gate.tearDownClass()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=self.gate.build)
        self.dir = Path(self.tmp.name)
        self.env = {k: v for k, v in os.environ.items()
                    if not k.startswith(('XHCC_PROGRESS', 'XHCC_RESOURCE_', 'XHCC_MAKE_PROGRESS'))}

    def tearDown(self):
        self.tmp.cleanup()

    def verify(self, settings=None, count=1, size=10, missing=False):
        data = b'x' * size
        rows = []
        for n in range(count):
            name = 'resource %d.bin' % n
            if not missing or n != count - 1:
                (self.dir / name).write_bytes(data)
            rows.append('input\t%s\t%s\n' % (hashlib.sha256(data).hexdigest(), name))
        (self.dir / 'resources.txt').write_text('XHRESOURCES 1\n' + ''.join(rows))
        env = dict(self.env, **(settings or {}))
        runtime = list(self.gate.runtime)
        if runtime and 'wasmtime' in Path(runtime[0]).name.lower():
            index = 2 if len(runtime) > 1 and runtime[1] == 'run' else 1
            forwarded = [part for key, value in (settings or {}).items()
                         for part in ('--env', key + '=' + value)]
            runtime[index:index] = forwarded
        return subprocess.run([*runtime, str(self.gate.exe), 'resources.txt'],
                              cwd=self.dir, env=env, capture_output=True, text=True,
                              encoding='utf-8', timeout=60)

    def test_quiet_exact_switch_and_old_explicit_override(self):
        for settings in ({}, {'XHCC_PROGRESS': '0'}, {'XHCC_PROGRESS': 'yes'},
                         {'XHCC_PROGRESS': '01'}, {'XHCC_PROGRESS': '1', 'XHCC_RESOURCE_PROGRESS': '0'},
                         {'XHCC_PROGRESS': '1', 'XHCC_RESOURCE_PROGRESS': 'invalid'}):
            p = self.verify(settings)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertNotIn('progress', p.stderr)

    def test_first_and_sampled_begins_precede_completion(self):
        p = self.verify({'XHCC_PROGRESS': '1'}, count=18)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('phase=preflight begin path="resources.txt"', p.stderr)
        self.assertIn('phase=preflight end path="resources.txt"', p.stderr)
        self.assertIn('begin record=1 completed=0 path="resource 0.bin"', p.stderr)
        self.assertIn('begin record=17 completed=16 path="resource 16.bin"', p.stderr)
        self.assertEqual(p.stderr.count('phase=hash begin'), 2)
        self.assertIn('progress done completed=18', p.stderr)
        self.assertLess(p.stderr.index('phase=hash begin'), p.stderr.index('progress running'))

    def test_large_file_real_read_bytes_and_custom_interval(self):
        p = self.verify({'XHCC_PROGRESS': '1'}, size=1100000)
        self.assertEqual(p.returncode, 0, p.stderr)
        expected = 'unknown' if os.name == 'nt' and not self.gate.runtime else '1100000'
        self.assertIn('reading bytes_read=1048576 expected_bytes=%s path=' % expected, p.stderr)
        p = self.verify({'XHCC_PROGRESS': '1', 'XHCC_PROGRESS_INTERVAL': '65536'}, size=70000)
        self.assertEqual(p.returncode, 0, p.stderr)
        expected = 'unknown' if os.name == 'nt' and not self.gate.runtime else '70000'
        self.assertIn('reading bytes_read=65536 expected_bytes=%s path=' % expected, p.stderr)

    def test_failure_unsampled_path_and_every_one(self):
        p = self.verify({'XHCC_PROGRESS': '1'}, count=3, missing=True)
        self.assertNotEqual(p.returncode, 0)
        self.assertIn('progress failed completed=2', p.stderr)
        self.assertIn('resource 2.bin', p.stderr)
        p = self.verify({'XHCC_PROGRESS': '1', 'XHCC_PROGRESS_EVERY': '1'}, count=3)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stderr.count('phase=hash begin'), 3)

    def test_compiler_real_stages_without_memory_report(self):
        command = json.loads(os.environ.get('XH_PROGRESS_COMPILER', 'null'))
        if not command:
            self.skipTest('set XH_PROGRESS_COMPILER JSON argv for compiler integration')
        source = self.dir / 'unit.c'
        source.write_text('int answer(void) { return 42; }\n')
        # Relative guest paths work under --dir=. even on a Windows host.
        args = [*command, '-c', '-O1', 'unit.c', '-o', 'unit.o']
        quiet = subprocess.run(args, cwd=self.dir, env=self.env, capture_output=True,
                               text=True, encoding='utf-8', timeout=60)
        self.assertEqual(quiet.returncode, 0, quiet.stderr)
        self.assertNotIn('progress:', quiet.stderr)
        enabled_args = list(args)
        enabled_args[-1] = 'unit-progress.o'  # publication requires a fresh destination
        if 'wasmtime' in Path(command[0]).name.lower():
            index = 2 if len(command) > 1 and command[1] == 'run' else 1
            enabled_args[index:index] = ['--env', 'XHCC_PROGRESS=1']
        p = subprocess.run(enabled_args, cwd=self.dir, env=dict(self.env, XHCC_PROGRESS='1'),
                           capture_output=True, text=True, encoding='utf-8', timeout=60)
        self.assertEqual(p.returncode, 0, p.stderr)
        last = -1
        for phase in ['preprocess', 'parse', 'sema', 'IR', 'opt', 'emit', 'assemble', 'object']:
            start = p.stderr.index('phase=%s begin' % phase)
            end = p.stderr.index('phase=%s end' % phase)
            self.assertGreater(start, last)
            self.assertGreater(end, start)
            last = end
        self.assertNotIn('phase=ast-lint', p.stderr)
        self.assertNotIn('arena:', p.stderr)


if __name__ == '__main__':
    unittest.main()
