"""Isolated host-only tests; no generators, builds, or MPY sources."""
import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location(
    'publish_resources', Path(__file__).resolve().parents[1] / 'tools' / 'publish_resources.py')
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)


class PublishTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.stage = self.root / 'stage'
        self.live = self.root / 'live'
        self.stage.mkdir()
        self.live.mkdir()
        self.put(self.stage, 'same.h', b'same', 1700000000000000000)
        self.put(self.live, 'same.h', b'same', 1600000000000000000)
        self.put(self.stage, 'changed.h', b'new', 1700000000000000000)
        self.put(self.live, 'changed.h', b'old', 1600000000000000000)
        self.put(self.stage, 'nested/new.h', b'new-file', 1700000000000000000)
        self.put(self.live, 'deleted.h', b'remove', 1600000000000000000)
        self.put(self.stage, 'resources.manifest', b'logical/genhdr/same.h\n',
                 1700000000000000000)
        self.before = self.snapshot(self.live)
        self.stage_before = self.snapshot(self.stage)

    def put(self, root, name, data, timestamp):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        os.utime(path, ns=(timestamp, timestamp))

    def snapshot(self, root):
        return {str(path.relative_to(root)): (path.read_bytes(), path.stat().st_mtime_ns)
                for path in root.rglob('*') if path.is_file()}

    def assert_unchanged(self):
        self.assertEqual(self.before, self.snapshot(self.live))
        self.assertEqual(self.stage_before, self.snapshot(self.stage))

    def test_publish_complete_directory_and_mtimes(self):
        report = p.publish(self.stage, self.live)
        self.assertTrue(report['published'])
        self.assertEqual(set(self.stage_before), set(self.snapshot(self.live)))
        self.assertEqual(self.before['same.h'], self.snapshot(self.live)['same.h'])
        self.assertEqual(self.stage_before['changed.h'], self.snapshot(self.live)['changed.h'])
        self.assertEqual(self.stage_before, self.snapshot(self.stage))
        self.assertEqual(4, report['files'])
        self.assertEqual(4, len(report['sha256']))
        self.assertEqual([], list(self.root.glob('.publish-*')))

    def test_new_destination_and_empty_directories(self):
        target = self.root / 'new'
        (self.stage / 'empty').mkdir()
        self.assertTrue(p.publish(self.stage, target)['published'])
        self.assertTrue((target / 'empty').is_dir())
        self.assertEqual(self.stage_before, self.snapshot(self.stage))

    def test_copy_failure_preserves_live(self):
        real = shutil.copy2
        calls = []
        def fail(source, target):
            calls.append(source)
            if len(calls) == 2:
                raise OSError('injected copy failure')
            return real(source, target)
        with mock.patch.object(p.shutil, 'copy2', side_effect=fail):
            with self.assertRaises(shutil.Error):
                p.publish(self.stage, self.live)
        self.assert_unchanged()
        self.assertEqual([], list(self.root.glob('.publish-*')))
        calls.clear()
        with mock.patch.object(p.shutil, 'copy2', side_effect=fail):
            with mock.patch.object(p.shutil, 'rmtree', side_effect=OSError('locked temp')):
                with self.assertRaises(shutil.Error) as caught:
                    p.publish(self.stage, self.live)
        self.assertTrue(Path(caught.exception.candidate_retained).is_dir())
        self.assertIn('locked temp', caught.exception.cleanup_warning)
        self.assert_unchanged()

    def test_backup_rename_failure(self):
        with mock.patch.object(p.os, 'replace', side_effect=OSError('backup rename')):
            with self.assertRaises(OSError):
                p.publish(self.stage, self.live)
        self.assert_unchanged()

    def test_install_failure_restores_old_bytes_and_mtimes(self):
        real = os.replace
        def fail(source, target):
            if Path(source).name.startswith('.publish-candidate-'):
                raise OSError('install rename')
            return real(source, target)
        with mock.patch.object(p.os, 'replace', side_effect=fail):
            with self.assertRaises(OSError):
                p.publish(self.stage, self.live)
        self.assert_unchanged()
        self.assertEqual([], list(self.root.glob('.publish-*')))
        def fail_both(source, target):
            if Path(source).name.startswith(('.publish-candidate-', '.publish-backup-')):
                raise OSError('locked rename')
            return real(source, target)
        with mock.patch.object(p.os, 'replace', side_effect=fail_both):
            with self.assertRaisesRegex(RuntimeError, 'rollback failed') as caught:
                p.publish(self.stage, self.live)
        self.assertFalse(self.live.exists())
        self.assertEqual(self.before, self.snapshot(Path(caught.exception.backup_retained)))
        self.assertEqual(self.stage_before, self.snapshot(self.stage))
        self.assertEqual([], list(self.root.glob('.publish-candidate-*')))

    def test_install_failure_without_prior_destination(self):
        target = self.root / 'absent'
        with mock.patch.object(p.os, 'replace', side_effect=OSError('install rename')):
            with self.assertRaises(OSError):
                p.publish(self.stage, target)
        self.assertFalse(target.exists())
        self.assertEqual(self.stage_before, self.snapshot(self.stage))

    def test_cleanup_failure_is_success_with_backup(self):
        real = shutil.rmtree
        def fail(path, *args, **kwargs):
            if Path(path).name.startswith('.publish-backup-'):
                raise OSError('cleanup failure')
            return real(path, *args, **kwargs)
        with mock.patch.object(p.shutil, 'rmtree', side_effect=fail):
            report = p.publish(self.stage, self.live)
        self.assertTrue(report['published'])
        self.assertTrue(report['warnings'])
        self.assertEqual(self.before, self.snapshot(Path(report['backup_retained'])))
        self.assertEqual(b'new', (self.live / 'changed.h').read_bytes())

    def test_overlap_rejected(self):
        for stage, live in [(self.stage, self.stage),
                            (self.stage, self.stage / 'child'),
                            (self.root, self.live)]:
            with self.subTest(stage=stage, live=live):
                with self.assertRaises(ValueError):
                    p.publish(stage, live)
        self.assert_unchanged()

    def test_symlinks_rejected(self):
        link = self.stage / 'link'
        try:
            link.symlink_to(self.live, target_is_directory=True)
        except (OSError, NotImplementedError) as error:
            self.skipTest('symlink creation unavailable: ' + str(error))
        with self.assertRaises(ValueError):
            p.publish(self.stage, self.live)
        self.assertEqual(self.before, self.snapshot(self.live))

    def test_special_and_reparse_entries_rejected(self):
        real = Path.lstat
        for target in (self.stage / 'same.h', self.live, self.root):
            def fake(path, *args, **kwargs):
                info = real(path, *args, **kwargs)
                if path == target:
                    return mock.Mock(st_mode=info.st_mode, st_file_attributes=0x400)
                return info
            with self.subTest(reparse=target):
                with mock.patch.object(Path, 'lstat', fake):
                    with self.assertRaises(ValueError):
                        p.publish(self.stage, self.live)
        self.assert_unchanged()
        if hasattr(os, 'mkfifo'):
            os.mkfifo(self.stage / 'fifo')
            with self.assertRaises(ValueError):
                p.publish(self.stage, self.live)

    def test_limits_before_publish(self):
        for attribute, limit in [('MAX_PATH_BYTES', 3), ('MAX_FILES', 1), ('MAX_BYTES', 1)]:
            with self.subTest(attribute=attribute):
                with mock.patch.object(p, attribute, limit):
                    with self.assertRaises(ValueError):
                        p.publish(self.stage, self.live)
        self.assert_unchanged()

    def test_case_collisions_rejected_where_supported(self):
        first, second = self.stage / 'CASE.h', self.stage / 'case.h'
        first.write_bytes(b'a')
        second.write_bytes(b'b')
        if first.samefile(second):
            self.skipTest('filesystem is case insensitive')
        with self.assertRaises(ValueError):
            p.publish(self.stage, self.live)
        self.assertEqual(self.before, self.snapshot(self.live))

    def test_candidate_hash_mismatch_prevents_publish(self):
        real = p._hash
        def corrupt(path):
            return 'bad' if '.publish-candidate-' in str(path) else real(path)
        with mock.patch.object(p, '_hash', side_effect=corrupt):
            with self.assertRaises(ValueError):
                p.publish(self.stage, self.live)
        self.assert_unchanged()

    def test_invalid_destination_and_missing_parent(self):
        file_target = self.root / 'file'
        file_target.write_bytes(b'keep')
        for target in (file_target, self.root / 'absent' / 'live'):
            with self.assertRaises(ValueError):
                p.publish(self.stage, target)
        self.assertEqual(b'keep', file_target.read_bytes())
        self.assert_unchanged()

    def test_cli_report_external_and_internal_rejected(self):
        report = self.root / 'report.json'
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            status = p.main(['--staging', str(self.stage), '--destination', str(self.live),
                             '--report', str(report)])
        self.assertEqual(0, status)
        self.assertTrue(json.loads(report.read_text())['published'])
        self.assertTrue(json.loads(output.getvalue())['published'])
        before = self.snapshot(self.live)
        with contextlib.redirect_stdout(io.StringIO()):
            status = p.main(['--staging', str(self.stage), '--destination', str(self.live),
                             '--report', str(self.live / 'report.json')])
        self.assertEqual(1, status)
        self.assertEqual(before, self.snapshot(self.live))
        self.assertEqual(self.stage_before, self.snapshot(self.stage))


if __name__ == '__main__':
    unittest.main()
