"""Controller tests use a deliberately fake producer; these are not MPY evidence."""
import contextlib
import copy
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
import prepare_micropython as prep


class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.root = self.base / 'project'
        self.port = self.root / 'ports/minimal'
        self.port.mkdir(parents=True)
        (self.port / 'Makefile').write_text('# fake controller fixture, not upstream MPY\n')
        (self.port / 'main.c').write_text('int marker;\n')
        (self.port / 'extra.h').write_text('/* immediate file must be copied */\n')
        (self.port / 'empty-child').mkdir()
        self.module = self.base / 'module.wasm'
        self.module.write_bytes(b'identity only; never execute')
        self.package = self.base / 'package.dat'
        self.package.write_bytes(b'package')
        self.header = self.base / 'host.h'
        self.header.write_bytes(b'host')
        # All three executable identities are pinned; subprocess invocation is
        # mocked below solely to route producer execution to a real Python script.
        self.config = {
            'schema': 1, 'profile': 'minimal-mcu', 'project_root': str(self.root),
            'build': 'build-test', 'source_paths': ['ports/minimal/Makefile', 'ports/minimal/main.c'],
            'source_directories': ['ports/minimal'],
            'producer_inputs': ['ports/minimal/Makefile'], 'packages': [str(self.package)],
            'module': str(self.module), 'toolchain_inputs': [str(self.header)],
            'tools': {name: {'path': sys.executable, 'version': 'fixture-v1'} for name in ('make', 'python', 'gcc')},
            'environment': {'SOURCE_DATE_EPOCH': '0'},
            'cflags': ['-DXHCC_MCU_ONLY=1', '-I.', '-I$(BUILD)/prepared']}
        self.config_file = self.base / 'config.json'
        self.report = self.base / 'report.json'
        self.live = self.port / 'build-test/prepared'
        self.script = self.base / 'fake.py'
        self.script.write_text("""from pathlib import Path
import sys
assert Path('extra.h').read_text().startswith('/* immediate')
assert not Path('genhdr').exists()
state = Path('build-test/prepared/genhdr')
state.mkdir(parents=True)
(state / 'partial').write_bytes(b'partial')
print('complete stdout evidence', flush=True)
print('complete stderr evidence', file=sys.stderr, flush=True)
if sys.argv[1] == 'fail':
    sys.exit(7)
for name in ('mpversion.h', 'qstrdefs.generated.h', 'moduledefs.h', 'root_pointers.h'):
    (state / name).write_bytes(b'generated constant')
(state / 'fragments').mkdir()
(state / 'fragments/a.qstr').write_bytes(b'fragment')
""")
        self.real_run = subprocess.run
        self.mode = 'ok'
        self.hook = None

    def dispatch(self, argv, **kwargs):
        if argv[-1] == '--version':
            return subprocess.CompletedProcess(argv, 0, b'GNU Make fixture-v1 Python GCC', b'')
        result = self.real_run([sys.executable, str(self.script), self.mode], **kwargs)
        if self.hook:
            self.hook()
        return result

    def run_cli(self, config=None):
        self.config_file.write_text(json.dumps(config or self.config))
        with mock.patch.object(prep.subprocess, 'run', side_effect=self.dispatch), contextlib.redirect_stdout(io.StringIO()):
            return prep.main(['--config', str(self.config_file), '--report', str(self.report)])

    def inventory(self):
        return {p.relative_to(self.live).as_posix(): (p.read_bytes(), p.stat().st_mtime_ns)
                for p in self.live.rglob('*') if p.is_file()}

    def test_success_manifest_final_paths_and_repeat_mtimes(self):
        self.assertEqual(self.run_cli(), 0)
        manifest = (self.live / 'resources.manifest').read_text()
        self.assertIn('\tbuild-test/prepared/genhdr/qstrdefs.generated.h\n', manifest)
        self.assertIn('\textra.h\n', manifest)  # copied immediate file, no placeholder
        self.assertNotIn('xhcc-mpy-', manifest)
        profile = json.loads((self.live / 'identity/profile.json').read_text())
        self.assertEqual(profile['config']['environment'], {'SOURCE_DATE_EPOCH': '0'})
        self.assertIn('MICROPY_USE_COMPILER_PLUGIN=none', profile['producer_argv'])
        for entry in profile['snapshots']:
            self.assertEqual(prep.resources.file_digest(self.port / entry['snapshot']), entry['sha256'])
        old = self.inventory()
        self.assertEqual(self.run_cli(), 0)
        self.assertEqual(self.inventory(), old)

    def test_partial_producer_failure_preserves_all_live_bytes_and_mtimes(self):
        self.assertEqual(self.run_cli(), 0)
        old = self.inventory()
        self.mode = 'fail'
        with mock.patch.object(prep.publisher, 'publish', wraps=prep.publisher.publish) as publish:
            self.assertEqual(self.run_cli(), 1)
            publish.assert_not_called()
        self.assertEqual(self.inventory(), old)
        report = json.loads(self.report.read_text())
        self.assertEqual(report['producer_returncode'], 7)
        self.assertIn('complete stdout evidence', Path(report['stdout']).read_text())
        self.assertIn('complete stderr evidence', Path(report['stderr']).read_text())

    def test_live_source_and_external_mutations_prevent_publish(self):
        for target in (self.port / 'main.c', self.package, self.header, self.module):
            with self.subTest(target=target):
                original = target.read_bytes()
                self.hook = lambda target=target: target.write_bytes(b'mutated')
                with mock.patch.object(prep.publisher, 'publish') as publish:
                    self.assertEqual(self.run_cli(), 1)
                    publish.assert_not_called()
                target.write_bytes(original)
        self.hook = None

    def test_unknown_fields_and_escape_rejected(self):
        for key, value in (('unknown', True), ('source_paths', ['../escape']), ('build', '../bad'),
                           ('profile', 'unix'), ('tools', {'make': {'path': sys.executable, 'args': ['-x']}})):
            config = copy.deepcopy(self.config)
            config[key] = value
            with self.subTest(key=key):
                self.assertEqual(self.run_cli(config), 1)
                self.assertFalse(self.live.exists())

    def test_file_cap_counts_implicit_directory_files(self):
        with mock.patch.object(prep, 'MAX_FILES', 2):
            self.assertEqual(self.run_cli(), 1)
        self.assertIn('30000 files', json.loads(self.report.read_text())['error'])
        self.assertFalse(self.live.exists())

    def test_producer_snapshot_mutation_prevents_publish(self):
        self.script.write_text(self.script.read_text() + "\nnext(Path('build-test/prepared/identity/packages').iterdir()).write_bytes(b'wrong')\n")
        with mock.patch.object(prep.publisher, 'publish') as publish:
            self.assertEqual(self.run_cli(), 1)
            publish.assert_not_called()
        self.assertIn('modified identity snapshot', json.loads(self.report.read_text())['error'])

    def test_membership_change_prevents_publish(self):
        self.hook = lambda: (self.port / 'new.h').write_bytes(b'new')
        with mock.patch.object(prep.publisher, 'publish') as publish:
            self.assertEqual(self.run_cli(), 1)
            publish.assert_not_called()
        self.assertIn('membership changed', json.loads(self.report.read_text())['error'])

    def test_report_inside_project_cannot_overwrite_input(self):
        self.config_file.write_text(json.dumps(self.config))
        target = self.port / 'main.c'
        original = target.read_bytes()
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(prep.main(['--config', str(self.config_file), '--report', str(target)]), 1)
        self.assertEqual(target.read_bytes(), original)

    def test_publish_failure_retained_path_is_reported(self):
        failure = RuntimeError('rollback failed; old state retained')
        failure.backup_retained = 'retained-backup'
        with mock.patch.object(prep.publisher, 'publish', side_effect=failure):
            self.assertEqual(self.run_cli(), 1)
        self.assertEqual(json.loads(self.report.read_text())['backup_retained'], 'retained-backup')

    def test_readonly_installed_tool_hardlinks_are_accepted(self):
        tool = self.base / 'installed-tool.exe'
        tool.write_bytes(b'read-only tool identity, subprocess version mocked')
        alias = self.base / 'tool-alias.exe'
        try:
            os.link(tool, alias)
        except OSError:
            self.skipTest('host cannot create hardlinks')
        self.config['tools']['make']['path'] = str(tool)
        self.assertEqual(self.run_cli(), 0)
        profile = json.loads((self.live / 'identity/profile.json').read_text())
        self.assertIn(str(tool), profile['host_pins'])
        self.assertEqual(tool.read_bytes(), b'read-only tool identity, subprocess version mocked')

    def test_generated_and_hardlinked_sources_rejected(self):
        config = copy.deepcopy(self.config)
        config['source_paths'].append('ports/minimal/genhdr/old.h')
        self.assertEqual(self.run_cli(config), 1)
        link = self.port / 'linked.c'
        try:
            os.link(self.port / 'main.c', link)
        except OSError:
            return
        self.assertEqual(self.run_cli(), 1)
        self.assertIn('non-hardlinked', json.loads(self.report.read_text())['error'])


if __name__ == '__main__':
    unittest.main()
