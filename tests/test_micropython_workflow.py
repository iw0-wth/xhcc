"""Regression-driver fixtures; no real compiler, module, preparation or emulator."""
import contextlib
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import test_micropython_firmware as driver
import test_run_prepared_micropython as consumer_fixtures


def elf_fixture(segments=None):
    # (physical address, payload, memory size); include fileless RAM/BSS by default.
    if segments is None:
        segments = [(0x08000000, b'ABCD', 4), (0x08000008, b'EFGH', 8), (0x20000000, b'', 1024)]
    header_size = 52 + 32 * len(segments)
    data = bytearray(header_size)
    data[:16] = b'\x7fELF\x01\x01\x01' + b'\0' * 9
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 40, 1, 0x08000001, 52, 0, 0,
                     52, 32, len(segments), 0, 0, 0)
    for i, (address, payload, memory) in enumerate(segments):
        struct.pack_into('<IIIIIIII', data, 52 + i * 32,
                         1, len(data), address, address, len(payload), memory, 5, 4)
        data.extend(payload)
    return bytes(data)


class ElfTests(unittest.TestCase):
    def test_physical_load_addresses_gaps_and_fileless_bss(self):
        image, base, count = driver.flatten_elf(elf_fixture())
        self.assertEqual(image, b'ABCD\0\0\0\0EFGH')
        self.assertEqual((base, count), (0x08000000, 2))

    def test_rejects_header_segment_overflow_overlap_and_sparse_image(self):
        base = elf_fixture()
        bad = [b'\x7fELF', base[:60], elf_fixture([(0x8000000, b'AB', 1)]),
               elf_fixture([(0x8000000, b'ABCD', 4), (0x8000002, b'XY', 2)]),
               elf_fixture([(0x8000000, b'AB', 2), (0x20000000, b'XY', 2)]),
               elf_fixture([(0x20000000, b'', 64)])]
        for offset, fmt, value in [(4, 'B', 2), (5, 'B', 2), (18, '<H', 3),
                                    (28, '<I', 0xFFFFFF00), (42, '<H', 31),
                                    (44, '<H', 1025), (56, '<I', len(base) + 1),
                                    (64, '<I', 0xFFFFFFFF)]:
            data = bytearray(base)
            struct.pack_into(fmt, data, offset, value)
            bad.append(bytes(data))
        for data in bad:
            with self.subTest(data=data[:64]), self.assertRaises(ValueError):
                driver.flatten_elf(data)


class WorkflowTests(unittest.TestCase):
    setUp = consumer_fixtures.ConsumerTests.setUp

    def setup_workflow(self):
        self.firmware_path = self.base / 'firmware.json'
        self.firmware = {'schema': 1, 'object_targets': ['build-test/a.o', 'build-test/b.o'],
                         'runtime_objects': [],
                         'linker_script': {'path': str(self.base / 'script.ld'), 'sha256': '0' * 64},
                         'elf_target': 'build-test/firmware.elf', 'bin_target': 'build-test/firmware.bin'}
        (self.base / 'script.ld').write_bytes(b'script')
        self.firmware['linker_script']['sha256'] = driver.prep.stream_digest(self.base / 'script.ld')
        self.firmware_path.write_text(json.dumps(self.firmware))
        self.config_path.write_text(json.dumps(self.config))
        self.report_path = self.base / 'workflow.json'
        self.invocations = []
        self.mutation = None
        self.first_commands = 2
        self.first_links = 2
        self.repeat_commands = False
        self.fail_stage = None
        self.bad_bin = False

    def fake_entry(self, argv):
        self.invocations.append(argv)
        index = len(self.invocations)
        report_path = Path(argv[argv.index('--report') + 1])
        stage = {}
        for name in ('compile', 'link'):
            stdout = Path(str(report_path) + '.' + name + '.stdout.log')
            command = 'arm-none-eabi-gcc -Ibuild-test/prepared -c a.c -o a.o\n' if name == 'compile' else 'xhlinker --target arm -o firmware.elf\n'
            count = self.first_commands if name == 'compile' else self.first_links
            stdout.write_text(command * count if index == 1 or self.repeat_commands else 'make: targets up to date\n')
            stage[name] = {'stdout': str(stdout)}
        if index == 1:
            for target in self.firmware['object_targets']:
                (self.port / target).write_bytes(b'compiled object')
            (self.port / 'build-test/a.P').write_bytes(b'a.o: a.c\n')
            (self.port / 'build-test/xhccm-consume.mk').write_bytes(b'compile wrapper')
            (self.port / 'build-test/xhccm-firmware.mk').write_bytes(b'link wrapper')
            (self.port / self.firmware['elf_target']).write_bytes(elf_fixture())
            (self.port / self.firmware['bin_target']).write_bytes(b'BAD' if self.bad_bin else b'ABCD\0\0\0\0EFGH')
        if self.mutation and index == 2:
            self.mutation()
        stage['success'] = self.fail_stage != index
        report_path.write_text(json.dumps(stage))
        print('huge controller JSON fixture ' * 2000)
        return 7 if self.fail_stage == index else 0

    def run_cli(self, extra=(), report=None):
        argv = ['--config', str(self.config_path), '--firmware-config', str(self.firmware_path),
                '--wasmtime', str(self.runtime), '--report', str(report or self.report_path), *extra]
        self.captured = io.StringIO()
        with mock.patch.object(driver.workflow, 'main', side_effect=self.fake_entry), contextlib.redirect_stdout(self.captured):
            return driver.main(argv)

    def report(self):
        return json.loads(self.report_path.read_text())

    def test_two_runs_no_prepare_by_default_preserve_all_build_files_and_small_stdout(self):
        self.setup_workflow()
        self.assertEqual(self.run_cli(), 0)
        self.assertEqual(len(self.invocations), 2)
        self.assertTrue(all('--prepare' not in argv for argv in self.invocations))
        report = self.report()
        self.assertTrue(report['success'])
        self.assertFalse(report['fresh_requested'])
        self.assertFalse(report['fresh_build_verified'])
        self.assertNotIn('fresh_build_verified', report['initial'])
        self.assertEqual(report['repeat']['commands'], {'compile': 0, 'link': 0})
        self.assertEqual(report['initial']['snapshot'], report['repeat']['snapshot'])
        for name in ('a.o', 'a.P', 'xhccm-consume.mk', 'xhccm-firmware.mk', 'firmware.elf', 'firmware.bin', 'prepared/identity/profile.json'):
            self.assertIn(name, report['initial']['snapshot'])
        self.assertLess(len(self.captured.getvalue()), 2000)
        self.assertGreater(Path(report['initial']['controller_stdout']).stat().st_size, 2000)

    def test_explicit_prepare_only_initial_and_fresh_assertion(self):
        self.setup_workflow()
        self.assertEqual(self.run_cli(('--prepare', '--expect-fresh', '--expect-objects', '2')), 0)
        self.assertIn('--prepare', self.invocations[0])
        self.assertNotIn('--prepare', self.invocations[1])
        self.assertTrue(self.report()['initial']['fresh_build_verified'])

    def test_expect_objects_checks_declaration_and_actual_compile_count(self):
        self.setup_workflow()
        self.assertEqual(self.run_cli(('--expect-objects', '3')), 1)
        self.assertFalse(self.invocations)
        self.first_commands = 0
        self.assertEqual(self.run_cli(('--expect-objects', '2')), 1)
        self.assertEqual(len(self.invocations), 1)
        self.assertIn('initial', self.report())

    def test_expect_fresh_requires_exact_compilation_and_both_links(self):
        self.setup_workflow()
        self.first_links = 1
        self.assertEqual(self.run_cli(('--expect-fresh',)), 1)
        self.assertIn('link count must be two', self.report()['error'])
        self.assertFalse(self.report()['fresh_build_verified'])
        self.assertEqual(len(self.invocations), 1)
        self.setup_workflow()
        self.assertEqual(self.run_cli(('--expect-fresh',)), 0)
        self.assertTrue(self.report()['fresh_build_verified'])

    def test_repeat_hash_mtime_set_and_wrapper_changes_fail_preserving_evidence(self):
        def change_time():
            path = self.port / 'build-test/a.o'
            info = path.stat()
            os.utime(path, ns=(info.st_atime_ns, info.st_mtime_ns + 1000000000))
        cases = [lambda: (self.port / 'build-test/a.o').write_bytes(b'changed object'), change_time,
                 lambda: (self.port / 'build-test/new-file').write_bytes(b'new'),
                 lambda: (self.port / 'build-test/xhccm-firmware.mk').write_bytes(b'changed wrapper')]
        for mutation in cases:
            with self.subTest(mutation=mutation):
                self.setup_workflow()
                self.mutation = mutation
                self.assertEqual(self.run_cli(), 1)
                report = self.report()
                self.assertFalse(report['success'])
                self.assertTrue(report['changed_files'])
                self.assertEqual(report['failed_stage'], 'repeat')
                self.assertTrue(Path(report['initial']['report']).is_file())
                self.assertTrue(Path(report['repeat']['report']).is_file())

    def test_repeated_commands_and_wrong_image_fail(self):
        self.setup_workflow()
        self.repeat_commands = True
        self.assertEqual(self.run_cli(), 1)
        self.assertIn('executed compile/link', self.report()['error'])
        self.setup_workflow()
        self.bad_bin = True
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(len(self.invocations), 1)
        self.assertIn('BIN differs', self.report()['error'])

    def test_child_failure_keeps_prior_report_and_does_not_rollback(self):
        self.setup_workflow()
        self.fail_stage = 2
        self.mutation = lambda: (self.port / 'build-test/a.o').write_bytes(b'failed build writes')
        self.assertEqual(self.run_cli(), 1)
        report = self.report()
        self.assertEqual(report['repeat']['returncode'], 7)
        self.assertTrue(Path(report['initial']['report']).is_file())
        self.assertEqual((self.port / 'build-test/a.o').read_bytes(), b'failed build writes')

    def test_reports_inside_project_or_alias_inputs_rejected_before_any_writes(self):
        self.setup_workflow()
        proposed = self.port / 'forbidden.json'
        self.assertEqual(self.run_cli(report=proposed), 1)
        self.assertFalse(proposed.exists())
        self.assertFalse(self.invocations)
        original = self.runtime.read_bytes()
        self.assertEqual(self.run_cli(report=self.runtime), 1)
        self.assertEqual(self.runtime.read_bytes(), original)
        self.assertFalse(self.invocations)
        collision = Path(str(self.report_path) + '.repeat.json.controller.stderr.log')
        collision.write_bytes(original)
        self.config['toolchain_inputs'].append(str(collision))
        self.config_path.write_text(json.dumps(self.config))
        self.assertEqual(self.run_cli(), 1)
        self.assertEqual(collision.read_bytes(), original)
        self.assertFalse(self.invocations)

    def test_streamed_snapshot_file_and_byte_bounds_and_symlink_rejection(self):
        self.setup_workflow()
        build = self.port / 'build-test'
        with mock.patch.object(driver, 'MAX_FILES', 1), self.assertRaisesRegex(ValueError, 'bound'):
            driver.snapshot_tree(build)
        with mock.patch.object(driver, 'MAX_BYTES', 1), self.assertRaisesRegex(ValueError, 'bound'):
            driver.snapshot_tree(build)
        link = build / 'linked-input'
        try:
            link.symlink_to(self.runtime)
        except OSError:
            return  # Windows may require developer mode for symlinks.
        with self.assertRaises(ValueError):
            driver.snapshot_tree(build)


if __name__ == '__main__':
    unittest.main()
