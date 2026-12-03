"""Independent stdlib tests for the host generator; no native verifier/build needed.

Run: python -m unittest discover -s tests -p test_prepare_resources.py -v
"""
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("prepare_resources", ROOT / "tools" / "prepare_resources.py")
prep = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(prep)


def sha(data):
    return hashlib.sha256(data).hexdigest()


class PrepareResourcesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.cwd = self.root / "work"
        self.cwd.mkdir()
        (self.cwd / "src").mkdir()
        (self.cwd / "build").mkdir()
        (self.cwd / "src" / "a.c").write_bytes(b"abc")
        (self.cwd / "build" / "a.h").write_bytes(b"generated\n")
        self.manifest = self.cwd / "resources.manifest"

    def prepare(self, **kwargs):
        return prep.prepare_manifest(self.cwd, "resources.manifest", **kwargs)

    def preserve_failure(self, **kwargs):
        self.manifest.write_bytes(b"previous manifest\n")
        with self.assertRaises((ValueError, OSError)):
            self.prepare(**kwargs)
        self.assertEqual(self.manifest.read_bytes(), b"previous manifest\n")
        self.assertEqual(list(self.cwd.glob(".xhresources-*")), [])

    def test_known_sha_records_and_existing_logical_output(self):
        output = self.cwd / "build" / "a.h"
        original = output.stat().st_mtime_ns
        count = self.prepare(inputs=["src/a.c"], outputs=["build/a.h"], directories=["src"])
        expected = ("XHRESOURCES 1\ninput\t" +
                    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" +
                    "\tsrc/a.c\noutput\t" + sha(b"generated\n") + "\tbuild/a.h\n" +
                    "directory\t" + sha(b"F\ta.c\n") + "\tsrc\n").encode()
        self.assertEqual(count, 3)
        self.assertEqual(self.manifest.read_bytes(), expected)
        self.assertEqual(output.read_bytes(), b"generated\n")
        self.assertEqual(output.stat().st_mtime_ns, original)

    def test_directory_unsigned_utf8_order_hidden_and_nonrecursive(self):
        directory = self.cwd / "src"
        (directory / "z").mkdir()
        (directory / "z" / "nested").write_bytes(b"not direct")
        for name in ["\u00e9.c", "\u03a9.c", ".hidden", "Z.c"]:
            (directory / name).write_bytes(b"x")
        expected = sha(b"F\t.hidden\nF\tZ.c\nF\ta.c\nD\tz\nF\t\xc3\xa9.c\nF\t\xce\xa9.c\n")
        self.assertEqual(prep.directory_digest(directory), expected)
        (directory / "z" / "nested").write_bytes(b"changed")
        self.assertEqual(prep.directory_digest(directory), expected)
        (directory / "new.c").write_bytes(b"x")
        self.assertNotEqual(prep.directory_digest(directory), expected)

    def test_changed_resource_changes_digest(self):
        self.prepare(inputs=["src/a.c"], outputs=["build/a.h"])
        old = self.manifest.read_bytes()
        (self.cwd / "src" / "a.c").write_bytes(b"changed source")
        self.prepare(inputs=["src/a.c"], outputs=["build/a.h"])
        self.assertNotEqual(self.manifest.read_bytes(), old)
        old = self.manifest.read_bytes()
        (self.cwd / "build" / "a.h").write_bytes(b"changed output")
        self.prepare(inputs=["src/a.c"], outputs=["build/a.h"])
        self.assertNotEqual(self.manifest.read_bytes(), old)

    def test_paths_preserve_spelling_dotdot_and_spaces(self):
        (self.root / "outside file").write_bytes(b"outside")
        self.prepare(inputs=["../outside file", "src/../src/a.c"], outputs=["./build/a.h"])
        text = self.manifest.read_text()
        for path in ["../outside file", "src/../src/a.c", "./build/a.h"]:
            self.assertIn("\t" + path + "\n", text)

    def test_cli_input_list_expands_in_order_not_implicitly_bound(self):
        (self.cwd / "members").write_bytes(b"src/a.c\nbuild/a.h\n")
        (self.cwd / "profile.json").write_bytes(b'{"producer":"external","argv":[]}')
        result = prep.main(["--cwd", str(self.cwd), "--manifest", "resources.manifest",
                            "--input", "profile.json", "--input-list", "members",
                            "--output", "build/a.h"])
        self.assertEqual(result, 0)
        paths = [line.split(b"\t")[-1] for line in self.manifest.read_bytes().splitlines()[1:]]
        self.assertEqual(paths, [b"profile.json", b"src/a.c", b"build/a.h", b"build/a.h"])
        self.assertNotIn(b"members", paths)

    def test_input_list_strict_utf8_lf_and_empty_records(self):
        path = self.cwd / "members"
        for invalid in [b"", b"\n", b"src/a.c\n\n", b"src/a.c\r\n", b"\xff", b"#comment\n\n"]:
            with self.subTest(invalid=invalid):
                path.write_bytes(invalid)
                with self.assertRaises(ValueError):
                    prep.read_input_list(path)
        path.write_bytes(b"src/a.c")
        self.assertEqual(prep.read_input_list(path), ["src/a.c"])

    def test_duplicate_kind_strict_but_cross_kind_allowed(self):
        for kind, path in [("inputs", "src/a.c"), ("outputs", "build/a.h"), ("directories", "src")]:
            with self.subTest(kind=kind):
                self.preserve_failure(**{kind: [path, path]})
        self.prepare(inputs=["build/a.h"], outputs=["build/a.h"])
        self.assertEqual(len(self.manifest.read_bytes().splitlines()), 3)

    def test_invalid_paths_and_utf8_byte_boundary(self):
        for invalid in ["", "/src/a.c", "C:/src/a.c", "C:a.c", "src\\a.c", "a:b",
                        "a\tb", "a\nb", "a\rb", "a\0b", "a" * 512, "\u00e9" * 256, "\udcff"]:
            with self.subTest(path=repr(invalid)):
                with self.assertRaises(ValueError):
                    prep.validate_path(invalid)
        self.assertEqual(prep.validate_path("\u00e9" * 255 + "a"), "\u00e9" * 255 + "a")
        self.assertEqual(prep.validate_path("../src/a.c"), "../src/a.c")

    def test_missing_wrong_kind_resources_preserve_old_manifest(self):
        for kwargs in [{"inputs": ["missing"]}, {"outputs": ["missing"]},
                       {"inputs": ["src"]}, {"directories": ["src/a.c"]},
                       {"outputs": ["build/a.h", "missing"]}]:
            with self.subTest(kwargs=kwargs):
                self.preserve_failure(**kwargs)

    def test_self_hash_and_directory_membership_cycles(self):
        for kwargs in [{"inputs": ["resources.manifest"]},
                       {"outputs": ["./resources.manifest"]},
                       {"inputs": ["src/../resources.manifest"]},
                       {"directories": ["."]}, {"directories": ["src/.."]}]:
            with self.subTest(kwargs=kwargs):
                self.preserve_failure(**kwargs)
        self.manifest.write_bytes(b"old")
        alias = self.cwd / "hardlink"
        try:
            os.link(self.manifest, alias)
        except OSError as exc:
            self.skipTest("hardlink unavailable: " + str(exc))
        self.preserve_failure(inputs=["hardlink"])

    def test_resource_count_limits_before_filesystem_io(self):
        self.preserve_failure(inputs=["absent"] * 8193)
        self.preserve_failure(outputs=["absent"] * 513)
        self.preserve_failure(directories=["absent"] * 513)
        with mock.patch.object(prep, "MAX_DIRECTORY_ENTRIES", 0):
            self.preserve_failure(directories=["src"])
        with mock.patch.object(prep, "MAX_MANIFEST_BYTES", 20):
            self.preserve_failure(inputs=["src/a.c"])

    def test_atomic_replace_and_failure_cleanup(self):
        self.manifest.write_bytes(b"old")
        replace = os.replace
        def inspect_replace(source, destination):
            self.assertEqual(Path(source).parent, self.manifest.parent)
            self.assertEqual(self.manifest.read_bytes(), b"old")
            self.assertTrue(Path(source).read_bytes().startswith(b"XHRESOURCES 1\n"))
            return replace(source, destination)
        with mock.patch.object(prep.os, "replace", side_effect=inspect_replace) as replacement:
            self.prepare(inputs=["src/a.c"])
        replacement.assert_called_once()
        with mock.patch.object(prep.os, "replace", side_effect=OSError("simulated replace failure")):
            self.preserve_failure(inputs=["src/a.c"])

    def test_stream_hash_and_detect_concurrent_mutation(self):
        path = self.cwd / "large"
        data = bytes(range(256)) * 1025
        path.write_bytes(data)
        self.assertEqual(prep.file_digest(path), sha(data))
        actual = path.stat()
        changed = mock.Mock(wraps=actual)
        changed.st_size = actual.st_size + 1
        with mock.patch.object(prep.os, "fstat", side_effect=[actual, changed]):
            with self.assertRaisesRegex(ValueError, "changed while hashing"):
                prep.file_digest(path)

    def test_symlink_rejected_file_directory_child_and_component(self):
        link = self.cwd / "link"
        try:
            link.symlink_to(self.cwd / "src", target_is_directory=True)
        except (OSError, NotImplementedError) as exc:
            self.skipTest("symlink creation unavailable: " + str(exc))
        self.preserve_failure(inputs=["link/a.c"])
        self.preserve_failure(directories=["link"])
        (self.cwd / "src" / "alias").symlink_to(self.cwd / "build" / "a.h")
        self.preserve_failure(directories=["src"])

    def test_reparse_symlink_and_special_rejections_without_host_privilege(self):
        real_lstat = Path.lstat
        def reparse_lstat(path):
            info = real_lstat(path)
            if path.name == "a.c":
                wrapped = mock.Mock(wraps=info)
                wrapped.st_mode = info.st_mode
                wrapped.st_file_attributes = 0x400
                return wrapped
            return info
        with mock.patch.object(Path, "lstat", reparse_lstat):
            self.preserve_failure(inputs=["src/a.c"])
        for mode in [0o120777, 0o010644]:
            info = mock.Mock(st_mode=mode, st_file_attributes=0)
            entry = mock.Mock(name="entry")
            entry.name = "fixture"
            entry.path = "src/fixture"
            entry.stat.return_value = info
            scan = mock.MagicMock()
            scan.__enter__.return_value = iter([entry])
            with mock.patch.object(prep.os, "scandir", return_value=scan):
                self.preserve_failure(directories=["src"])

    def test_directory_joined_path_bound_matches_native_verifier(self):
        with self.assertRaisesRegex(ValueError, "child path exceeds"):
            prep.directory_digest(self.cwd / "src", "x" * 508)
        self.assertEqual(prep.directory_digest(self.cwd / "src", "x" * 507), sha(b"F\ta.c\n"))

    @unittest.skipUnless(hasattr(os, "mkfifo"), "FIFO is a POSIX-only fixture")
    def test_special_file_rejected(self):
        os.mkfifo(self.cwd / "src" / "fifo")
        self.preserve_failure(inputs=["src/fifo"])
        self.preserve_failure(directories=["src"])

    def test_cli_error_does_not_write_manifest(self):
        with mock.patch("sys.stderr", new_callable=io.StringIO) as error:
            with self.assertRaises(SystemExit) as exit_result:
                prep.main(["--cwd", str(self.cwd), "--manifest", "resources.manifest", "--output", "missing"])
        self.assertEqual(exit_result.exception.code, 1)
        self.assertIn("prepare_resources:", error.getvalue())
        self.assertFalse(self.manifest.exists())


if __name__ == "__main__":
    unittest.main()
