"""Controller fixtures; these tests do not execute the module or its C gate."""
import contextlib
import copy
import io
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import build_micropython_firmware as firmware
import test_run_prepared_micropython as consumer_fixtures


class FirmwareTests(unittest.TestCase):
    setUp = consumer_fixtures.ConsumerTests.setUp

    def setup_firmware(self):
        self.link_config = self.base / 'firmware.json'
        self.runtime_object = self.base / 'rt/aeabi.o'
        self.runtime_object.parent.mkdir()
        self.runtime_object.write_bytes(b'runtime object')
        self.script = self.port / 'stm32f405-xhcc.ld'
        self.script.write_bytes(b'ENTRY(Reset_Handler)\n')
        self.firmware = {'schema': 1, 'object_targets': ['build-test/a.o', 'build-test/b.o'],
                         'runtime_objects': [{'path': str(self.runtime_object), 'sha256': firmware.prep.stream_digest(self.runtime_object),
                                              'license': 'original runtime-known-GPL, not source verified'}],
                         'linker_script': {'path': str(self.script), 'sha256': firmware.prep.stream_digest(self.script)},
                         'elf_target': 'build-test/firmware.elf', 'bin_target': 'build-test/firmware.bin'}
        self.config_path.write_text(json.dumps(self.config))
        self.compile_code = self.link_code = 0
        self.mutation = None
        self.make_objects = self.make_outputs = True

    def run_cli(self, extra=(), report=None):
        if not hasattr(self, 'firmware'):
            self.setup_firmware()
        self.link_config.write_text(json.dumps(self.firmware))
        argv = ['--config', str(self.config_path), '--firmware-config', str(self.link_config),
                '--wasmtime', str(self.runtime), '--report', str(report or self.report_path), *extra]
        with mock.patch.object(firmware.subprocess, 'run', side_effect=self.dispatch), contextlib.redirect_stdout(io.StringIO()):
            return firmware.main(argv)

    def dispatch(self, argv, **kwargs):
        self.calls.append((argv, kwargs))
        kwargs['stdout'].write(b'actual fixture stdout\n')
        kwargs['stderr'].write(b'actual fixture stderr\n')
        compile_stage = 'build-test/xhccm-consume.mk' in argv
        if compile_stage and self.make_objects and '-n' not in argv:
            for name in self.firmware['object_targets']:
                (self.port / name).write_bytes(b'fixture object')
        if not compile_stage and self.make_outputs and '-n' not in argv:
            (self.port / self.firmware['elf_target']).write_bytes(b'\x7fELFfixture')
            (self.port / self.firmware['bin_target']).write_bytes(b'firmware')
        if self.mutation:
            self.mutation(compile_stage)
        return subprocess.CompletedProcess(argv, self.compile_code if compile_stage else self.link_code)

    def report(self):
        return json.loads(self.report_path.read_text())

    def test_fixed_two_stages_order_maps_outputs_and_idempotence(self):
        self.assertEqual(self.run_cli(), 0)
        self.assertEqual(len(self.calls), 2)
        compile_argv, link_argv = self.calls[0][0], self.calls[1][0]
        self.assertEqual(compile_argv[-2:], self.firmware['object_targets'])
        self.assertIn(self.config['module'], link_argv)
        self.assertIn('--resource-manifest', link_argv)
        self.assertIn('--dir=' + str(self.runtime_object.parent) + '::/runtime', link_argv)
        wrapper = self.port / 'build-test/xhccm-firmware.mk'
        contents = wrapper.read_text()
        self.assertIn('build-test/a.o build-test/b.o /runtime/aeabi.o', contents)
        self.assertIn('-T /ports/minimal/stm32f405-xhcc.ld', contents)
        self.assertNotIn('$^', contents)
        self.assertIn('--oformat=binary', contents)
        stamp = wrapper.stat().st_mtime_ns
        self.assertEqual(self.run_cli(), 0)
        self.assertEqual(wrapper.stat().st_mtime_ns, stamp)
        self.assertTrue(self.report()['success'])
        self.assertEqual(self.report()['link']['outputs']['elf_target']['bytes'], 11)

    def test_check_only_does_not_write_wrappers_or_execute(self):
        self.assertEqual(self.run_cli(('--check-only',)), 0)
        self.assertFalse(self.calls)
        self.assertFalse(self.wrapper.exists())
        self.assertFalse((self.port / 'build-test/xhccm-firmware.mk').exists())
        self.assertTrue(self.report()['link']['host_validated'])

    def test_bad_runtime_script_module_rejected_before_wrapper(self):
        self.setup_firmware()
        for path in (self.runtime_object, self.script, self.module):
            old = path.read_bytes()
            path.write_bytes(b'bad')
            self.assertEqual(self.run_cli(), 1)
            self.assertFalse(self.calls)
            self.assertFalse(self.wrapper.exists())
            path.write_bytes(old)

    def test_compile_failure_stops_link(self):
        self.setup_firmware()
        self.compile_code = 7
        self.assertEqual(self.run_cli(), 7)
        self.assertEqual(len(self.calls), 1)
        self.assertEqual(self.report()['failed_stage'], 'compile')

    def test_runtime_or_config_change_during_compile_stops_link(self):
        self.setup_firmware()
        for path in (self.runtime_object, self.script, self.link_config):
            self.calls.clear()
            old = path.read_bytes() if path.exists() else b''
            self.mutation = lambda stage, p=path: p.write_bytes(b'changed') if stage else None
            self.assertEqual(self.run_cli(), 1)
            self.assertEqual(len(self.calls), 1)
            path.write_bytes(old)

    def test_success_exit_requires_objects_and_valid_outputs(self):
        self.setup_firmware()
        self.make_objects = False
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(len(self.calls), 1)
        self.make_objects = True
        self.make_outputs = False
        self.assertEqual(self.run_cli(), 1)
        self.assertFalse(self.report()['success'])

    def test_strict_schema_injection_duplicate_and_limit(self):
        self.setup_firmware()
        original = copy.deepcopy(self.firmware)
        cases = [('runtime', 'other'), ('command', 'evil'), ('entry', 'Reset;evil'),
                 ('object_targets', ['build-test/a.o', 'build-test/a.o']),
                 ('object_targets', ['build-test/a.o=evil']), ('elf_target', '../firmware.elf'),
                 ('object_targets', ['build-test/o' + str(i) + '.o' for i in range(256)])]
        for key, value in cases:
            self.firmware = copy.deepcopy(original)
            self.firmware[key] = value
            self.assertEqual(self.run_cli(), 1, key)
            self.assertFalse(self.calls)
            self.assertFalse(self.wrapper.exists())

    def test_external_report_cannot_overwrite_inputs_or_sibling_logs(self):
        self.setup_firmware()
        old = self.runtime_object.read_bytes()
        self.assertEqual(self.run_cli(report=self.runtime_object), 1)
        self.assertEqual(self.runtime_object.read_bytes(), old)
        self.assertFalse(self.calls)
        sibling = Path(str(self.report_path) + '.link.stdout.log')
        self.firmware['runtime_objects'][0]['path'] = str(sibling)
        sibling.write_bytes(old)
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(sibling.read_bytes(), old)

    def test_normalized_input_alias_and_wrapper_conflict_are_rejected(self):
        self.setup_firmware()
        output = self.port / self.firmware['elf_target']
        output.write_bytes(b'old runtime input')
        self.firmware['runtime_objects'][0] = {
            'path': str(output.parent / '..' / output.parent.name / output.name),
            'sha256': firmware.prep.stream_digest(output)}
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(output.read_bytes(), b'old runtime input')
        self.assertFalse(self.calls)
        self.wrapper.write_bytes(b'old runtime wrapper input')
        self.firmware['runtime_objects'][0] = {
            'path': str(self.wrapper), 'sha256': firmware.prep.stream_digest(self.wrapper)}
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(self.wrapper.read_bytes(), b'old runtime wrapper input')
        self.assertFalse(self.calls)

    def test_prepare_failure_stops_all_stages_and_preserves_old_prepared(self):
        self.setup_firmware()
        old = self.profile_path.read_bytes()
        with mock.patch.object(firmware.prep, 'main', return_value=9) as producer:
            self.assertEqual(self.run_cli(('--prepare',)), 9)
        self.assertEqual(producer.call_count, 1)
        self.assertFalse(self.calls)
        self.assertEqual(self.profile_path.read_bytes(), old)
        self.assertEqual(self.report()['failed_stage'], 'prepare')

    def test_dry_run_requires_existing_objects_and_passes_n(self):
        self.assertEqual(self.run_cli(('--dry-run',)), 1)
        self.assertEqual(len(self.calls), 1)
        self.assertIn('-n', self.calls[0][0])
        self.calls.clear()
        for name in self.firmware['object_targets']:
            (self.port / name).write_bytes(b'existing object')
        self.assertEqual(self.run_cli(('--dry-run',)), 0)
        self.assertTrue(all('-n' in argv for argv, kwargs in self.calls))
        self.assertNotIn('outputs', self.report()['link'])


if __name__ == '__main__':
    unittest.main()
