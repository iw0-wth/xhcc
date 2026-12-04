"""Host controller fixtures, not evidence of an actual MicroPython/WASI build."""
import contextlib
import copy
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import prepare_micropython as prep
import run_prepared_micropython as runner


class ConsumerTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name)
        self.root = self.base / 'project'
        self.port = self.root / 'ports/minimal'
        self.live = self.port / 'build-test/prepared'
        self.live.mkdir(parents=True)
        self.source = self.port / 'Makefile'
        self.source.write_bytes(b'# trusted fixture\n')
        self.extra = self.port / 'implicit.h'
        self.extra.write_bytes(b'implicit source pin')
        self.packages = self.base / 'packages'
        self.package = self.packages / 'arm/package.ini'
        self.package.parent.mkdir(parents=True)
        self.package.write_bytes(b'package')
        self.package2 = self.packages / 'c/package.ini'
        self.package2.parent.mkdir()
        self.package2.write_bytes(b'package2')
        self.module = self.base / 'fixed.wasm'
        self.module.write_bytes(b'fixed module')
        self.toolchain = self.base / 'original.h'
        self.toolchain.write_bytes(b'original toolchain')
        self.tool = self.base / 'producer.exe'
        self.tool.write_bytes(b'producer executable identity')
        self.runtime = self.base / 'wasmtime.exe'
        self.runtime.write_bytes(b'caller-selected runtime')
        self.config = {'schema': 1, 'profile': 'minimal-mcu', 'project_root': str(self.root),
                       'build': 'build-test', 'source_paths': ['ports/minimal/Makefile'],
                       'source_directories': ['ports/minimal'], 'producer_inputs': ['ports/minimal/Makefile'],
                       'packages': [str(self.package), str(self.package2)], 'module': str(self.module),
                       'toolchain_inputs': [str(self.toolchain)],
                       'tools': {name: {'path': str(self.tool), 'version': 'v1'} for name in ('make', 'python', 'gcc')},
                       'environment': {'SOURCE_DATE_EPOCH': '123', 'LITERAL': 'a b=$literal'},
                       'cflags': ['-DXHCC_MCU_ONLY=1', '-DMICROPY_MIN_XHCC_STARTUP=1', '-I$(BUILD)/prepared', '-O0']}
        self.config_path = self.base / 'config.json'
        self.report_path = self.base / 'report.json'
        self.profile_path = self.live / 'identity/profile.json'
        paths = [self.source, self.extra, self.package, self.package2, self.module, self.toolchain, self.tool]
        self.pins = {str(p): prep.stream_digest(p) for p in paths}
        snapshots = []
        for group, files in [('packages', [self.package, self.package2]), ('toolchain', [self.toolchain]), ('module', [self.module])]:
            for index, source in enumerate(files):
                digest = self.pins[str(source)]
                logical = 'build-test/prepared/identity/' + group + '/' + str(index) + '-' + digest + '.bin'
                target = self.port / logical
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(source.read_bytes())
                snapshots.append({'original': str(source), 'sha256': digest, 'snapshot': logical})
        self.profile = {'config': copy.deepcopy(self.config), 'host_pins': self.pins, 'snapshots': snapshots}
        self.profile_path.write_text(json.dumps(self.profile), encoding='utf-8')
        (self.live / 'resources.manifest').write_bytes(b'C gate fixture manifest, not executed\n')
        self.wrapper = self.port / 'build-test/xhccm-consume.mk'
        self.returncode = 0
        self.hook = None
        self.calls = []

    def dispatch(self, argv, **kwargs):
        self.calls.append((argv, kwargs))
        kwargs['stdout'].write(b'complete stdout\n')
        kwargs['stderr'].write(b'complete stderr\n')
        if self.hook:
            self.hook()
        return subprocess.CompletedProcess(argv, self.returncode)

    def run_cli(self, config=None, targets=None, extra=()):
        self.config_path.write_text(json.dumps(self.config if config is None else config), encoding='utf-8')
        argv = ['--config', str(self.config_path), '--wasmtime', str(self.runtime), '--report', str(self.report_path), *extra]
        argv += ['build-test/main.o'] if targets is None else targets
        with mock.patch.object(runner.subprocess, 'run', side_effect=self.dispatch), contextlib.redirect_stdout(io.StringIO()):
            return runner.main(argv)

    def report(self):
        return json.loads(self.report_path.read_text(encoding='utf-8'))

    def assert_rejected(self, **kwargs):
        self.assertEqual(self.run_cli(**kwargs), 1)
        self.assertFalse(self.wrapper.exists())
        self.assertFalse(self.calls)
        self.assertFalse(self.report()['started'])

    def test_fixed_command_flags_package_mapping_environment_and_logs(self):
        with mock.patch.dict(os.environ, {'UNDECLARED_SECRET': 'never-log-this'}):
            self.assertEqual(self.run_cli(), 0)
        argv, kwargs = self.calls[0]
        self.assertEqual(kwargs['cwd'], self.port)
        self.assertEqual(kwargs['env']['UNDECLARED_SECRET'], 'never-log-this')
        self.assertIn('--dir=' + str(self.root) + '::/', argv)
        self.assertIn('--dir=' + str(self.packages) + '::/packages', argv)
        self.assertIn('LITERAL=a b=$literal', argv)
        self.assertIn(self.config['module'], argv)
        self.assertIn('CFLAGS=' + ' '.join(self.config['cflags']).replace('$(BUILD)', 'build-test'), argv)
        self.assertEqual(argv[-1], 'build-test/main.o')
        report = self.report()
        self.assertEqual(report['wasmtime']['sha256'], prep.stream_digest(self.runtime))
        self.assertEqual(report['config_cflags'], self.config['cflags'])
        self.assertTrue(report['inputs_unchanged'])
        self.assertNotIn('never-log-this', self.report_path.read_text())
        self.assertEqual(Path(report['stdout']).read_bytes(), b'complete stdout\n')
        self.assertEqual(Path(report['stderr']).read_bytes(), b'complete stderr\n')

    def test_json_object_order_ignored(self):
        config = dict(reversed(list(self.config.items())))
        config['environment'] = dict(reversed(list(config['environment'].items())))
        self.assertEqual(self.run_cli(config=config), 0)

    def test_reordered_flags_and_changed_environment_rejected(self):
        for field, value in [('cflags', list(reversed(self.config['cflags']))), ('environment', {'SOURCE_DATE_EPOCH': '456'})]:
            config = copy.deepcopy(self.config)
            config[field] = value
            with self.subTest(field=field):
                self.assert_rejected(config=config)
                self.assertIn('profile.config', self.report()['error'])

    def test_missing_module_or_package_declaration_rejected(self):
        config = copy.deepcopy(self.config)
        del config['module']
        self.assertEqual(self.run_cli(config=config), 1)
        self.assertFalse(self.wrapper.exists())
        config = copy.deepcopy(self.config)
        config['packages'] = config['packages'][1:]
        self.assert_rejected(config=config)

    def test_all_live_pins_checked_including_implicit_source_and_producer(self):
        for path in [self.source, self.extra, self.module, self.package, self.toolchain, self.tool]:
            original = path.read_bytes()
            path.write_bytes(b'changed')
            with self.subTest(path=path):
                self.assert_rejected()
                self.assertIn('live declared input changed', self.report()['error'])
            path.write_bytes(original)

    def test_missing_package_rejected(self):
        self.package.unlink()
        self.assert_rejected()

    def test_snapshot_bytes_and_mapping_checked(self):
        snapshot = self.port / self.profile['snapshots'][0]['snapshot']
        old = snapshot.read_bytes()
        snapshot.write_bytes(b'changed snapshot')
        self.assert_rejected()
        snapshot.write_bytes(old)
        self.profile['snapshots'][0]['snapshot'] = 'build-test/prepared/identity/elsewhere.bin'
        self.profile_path.write_text(json.dumps(self.profile))
        self.assert_rejected()
        self.assertIn('snapshot mapping', self.report()['error'])

    def test_optional_source_list_identity_is_pinned(self):
        source_list = self.base / 'sources.list'
        source_list.write_bytes(b'ports/minimal/Makefile\n')
        self.config['source_input_list'] = str(source_list)
        digest = prep.stream_digest(source_list)
        self.profile['config'] = copy.deepcopy(self.config)
        self.profile['host_pins'][str(source_list)] = digest
        logical = 'build-test/prepared/identity/source-list/0-' + digest + '.bin'
        snapshot = self.port / logical
        snapshot.parent.mkdir()
        snapshot.write_bytes(source_list.read_bytes())
        self.profile['snapshots'].append({'original': str(source_list), 'sha256': digest, 'snapshot': logical})
        self.profile_path.write_text(json.dumps(self.profile))
        self.assertEqual(self.run_cli(extra=('--check-only',)), 0)
        source_list.write_bytes(b'modified list\n')
        self.assert_rejected(extra=('--check-only',))

    def test_missing_required_pin_rejected(self):
        del self.profile['host_pins'][str(self.tool)]
        self.profile_path.write_text(json.dumps(self.profile))
        self.assert_rejected()
        self.assertIn('missing declared inputs', self.report()['error'])

    def test_target_injection_and_bounds_rejected(self):
        for targets in [[], ['CC=evil'], ['--help'], ['../escape'], ['/absolute'], ['a b'], ['a;evil'], ['a$evil'], ['a' * 512], ['x'] * 8193]:
            with self.subTest(target=targets[:1]):
                self.assert_rejected(targets=targets, extra=('--',))

    def test_targets_file_and_lf_contract(self):
        path = self.base / 'targets.list'
        path.write_bytes(b'build-test/a.o\nbuild-test/b.o\n')
        self.assertEqual(self.run_cli(targets=[], extra=('--targets-file', str(path))), 0)
        self.assertEqual(self.calls[0][0][-2:], ['build-test/a.o', 'build-test/b.o'])
        for data in [b'a\r\n', b'a', b'\xff\n', b'CC=evil\n']:
            path.write_bytes(data)
            count = len(self.calls)
            self.assertEqual(self.run_cli(targets=[], extra=('--targets-file', str(path))), 1)
            self.assertEqual(len(self.calls), count)

    def test_wrapper_idempotence_and_actual_exit_preserved(self):
        self.returncode = 7
        self.assertEqual(self.run_cli(), 7)
        stamp = self.wrapper.stat().st_mtime_ns
        self.assertEqual(self.wrapper.read_bytes(), runner.WRAPPER)
        self.assertEqual(self.run_cli(), 7)
        self.assertEqual(self.wrapper.stat().st_mtime_ns, stamp)
        self.assertEqual(self.report()['returncode'], 7)

    def test_stale_input_preserves_existing_wrapper(self):
        self.wrapper.write_bytes(b'old wrapper')
        stamp = self.wrapper.stat().st_mtime_ns
        self.module.write_bytes(b'changed')
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(self.wrapper.read_bytes(), b'old wrapper')
        self.assertEqual(self.wrapper.stat().st_mtime_ns, stamp)
        self.assertFalse(self.calls)

    def test_check_only_validates_without_wrapper_logs_or_process(self):
        self.assertEqual(self.run_cli(extra=('--check-only',)), 0)
        self.assertTrue(self.report()['host_validated'])
        self.assertFalse(self.wrapper.exists())
        self.assertFalse(self.calls)
        self.assertFalse(Path(str(self.report_path) + '.stdout.log').exists())

    def test_dry_run_starts_fixed_module_with_make_n(self):
        self.assertEqual(self.run_cli(extra=('--dry-run',)), 0)
        self.assertIn('-n', self.calls[0][0])
        self.assertTrue(self.report()['started'])
        self.assertTrue(self.wrapper.exists())
        self.assertTrue(self.report()['dry_run'])

    def test_postlaunch_mutation_detected(self):
        self.hook = lambda: self.extra.write_bytes(b'concurrent source edit')
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(self.report()['returncode'], 0)
        self.assertIn('during consumption', self.report()['error'])

    def test_other_make_variables_and_conflicting_package_environment_rejected(self):
        for change in ['flags', 'environment']:
            config = copy.deepcopy(self.config)
            if change == 'flags':
                config['cflags'].append('-I$(OTHER)')
            else:
                config['environment']['XHCC_PACKAGE_ROOT'] = '/evil'
            self.profile['config'] = config
            self.profile_path.write_text(json.dumps(self.profile))
            self.assert_rejected(config=config)

    def test_report_cannot_overwrite_inputs_or_project(self):
        for path in [self.source, self.module, self.runtime, self.tool]:
            old = path.read_bytes()
            self.report_path = path
            self.assertEqual(self.run_cli(), 1)
            self.assertEqual(path.read_bytes(), old)
            self.assertFalse(self.calls)


if __name__ == '__main__':
    unittest.main()
