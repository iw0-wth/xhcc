#!/usr/bin/env python3
"""Fingerprint resources already prepared by a caller; never run producers or copy files.

The caller must actually run its producer first, with outputs already at their
logical make target paths. Use --cwd for make's cwd after -C. Record paths are
preserved exactly, including ../ and a/../b: they are not rewritten identities.
Only relative POSIX paths are portable between the host and WASI preopens;
absolute paths, Windows drives, backslashes and colons are rejected.

The caller owns the declared input/include closure and recursive source directory
list. A directory binds *all direct* children (including hidden names), not their
contents or recursive descendants. Create output/build directories before taking
source directory snapshots. Do not record a directory containing the manifest as
a direct child: writing the manifest/temp sibling would invalidate that snapshot.

A profile/producer identity/ordered argv/environment description can be written
by the caller to a separate metadata file and bound using --input. --input-list
expands UTF-8, LF-separated paths verbatim (no comments, escapes or empty lines);
the list file itself is only fingerprinted if also explicitly passed as --input.
This tool does not discover dependencies, execute commands, import outputs, bind
live command-line flags, or authenticate the manifest author. Workspace mutation
must be prevented by the caller while producers run and hashes are captured.
Per-file stat checks detect some concurrent changes; they are not a workspace lock.

Format: XHRESOURCES 1 LF, then kind TAB lowercase-SHA256 TAB path LF.
Kinds are input, output, directory, emitted in that order and in argument order
within each kind. Same-kind duplicate strings fail; cross-kind bindings are valid.
Directory digest: SHA256 of concatenated F TAB basename LF or D TAB basename LF,
sorted by the unsigned UTF-8 bytes of each basename. Symlinks/special files fail.
Limits match the native verifier: 8192 records, 512 outputs, 512 directories,
8192 direct children/directory, 511 UTF-8 bytes/path, 1 MiB manifest. The verifier
also has a 1 MiB live heap limit: unusually large directory/name combinations may
need smaller caller-declared closures even within these independent limits.
"""

import argparse
import hashlib
import os
from pathlib import Path
import stat
import sys
import tempfile

MAX_RECORDS = 8192
MAX_OUTPUTS = 512
MAX_DIRECTORIES = 512
MAX_DIRECTORY_ENTRIES = 8192
MAX_PATH_BYTES = 511
MAX_MANIFEST_BYTES = 1024 * 1024
CHUNK_BYTES = 65536


class ResourceError(ValueError):
    """Invalid resource declaration or changing resource snapshot."""


def validate_path(text):
    """Validate without normalizing the caller's logical target spelling."""
    try:
        encoded = text.encode("utf-8")
    except UnicodeError as exc:
        raise ResourceError("path is not valid UTF-8") from exc
    if not encoded or len(encoded) > MAX_PATH_BYTES:
        raise ResourceError("path must contain 1..511 UTF-8 bytes: {!r}".format(text))
    if text.startswith("/") or any(c in text for c in "\\:\t\r\n\0"):
        raise ResourceError("expected relative POSIX path: {!r}".format(text))
    return text


def checked_path(cwd, text):
    """Reject symlinks in every component, including components before '..'."""
    current = cwd
    for component in text.split("/"):
        if not component or component == ".":
            continue
        current = current / component
        info = current.lstat()
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
            raise ResourceError("symlink/reparse point is unsupported: {}".format(text))
    return current


def fingerprint(info):
    # On Windows path stat may expose creation time while fstat exposes change
    # time via st_ctime; compare mtime instead. POSIX ctime is comparable.
    return (info.st_dev, info.st_ino, info.st_mode, info.st_size,
            info.st_mtime_ns, info.st_ctime_ns if os.name != "nt" else 0)


def file_digest(path):
    before = path.stat()
    if not stat.S_ISREG(before.st_mode):
        raise ResourceError("expected regular file: {}".format(path))
    digest = hashlib.sha256()
    with path.open("rb") as source:
        opened = os.fstat(source.fileno())
        # Windows can refresh cached path timestamps on opening a handle. Compare
        # identity/size here, then use that handle's timestamps as the baseline.
        if fingerprint(before)[:4] != fingerprint(opened)[:4]:
            raise ResourceError("file changed before hashing: {}".format(path))
        while True:
            chunk = source.read(CHUNK_BYTES)
            if not chunk:
                break
            digest.update(chunk)
        after = os.fstat(source.fileno())
    if fingerprint(opened) != fingerprint(after) or fingerprint(opened) != fingerprint(path.stat()):
        raise ResourceError("file changed while hashing: {}".format(path))
    return digest.hexdigest()


def directory_digest(path, logical_path=None):
    before = path.stat()
    if not stat.S_ISDIR(before.st_mode):
        raise ResourceError("expected directory: {}".format(path))
    children = []
    with os.scandir(path) as entries:
        for entry in entries:
            if len(children) >= MAX_DIRECTORY_ENTRIES:
                raise ResourceError("directory exceeds 8192 direct children: {}".format(path))
            try:
                name = entry.name.encode("utf-8")
            except UnicodeError as exc:
                raise ResourceError("directory name is not UTF-8") from exc
            if any(c in name for c in (b"\\", b":", b"\t", b"\r", b"\n", b"\0")):
                raise ResourceError("directory basename contains an unsupported path byte")
            if logical_path is not None and len(logical_path.encode("utf-8")) + 1 + len(name) > MAX_PATH_BYTES:
                raise ResourceError("directory child path exceeds 511 UTF-8 bytes")
            info = entry.stat(follow_symlinks=False)
            if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & 0x400:
                raise ResourceError("directory contains symlink/reparse point: {}".format(entry.path))
            if stat.S_ISREG(info.st_mode):
                kind = b"F"
            elif stat.S_ISDIR(info.st_mode):
                kind = b"D"
            else:
                raise ResourceError("directory contains special file: {}".format(entry.path))
            children.append((name, kind))
    digest = hashlib.sha256()
    for name, kind in sorted(children):
        digest.update(kind + b"\t" + name + b"\n")
    if fingerprint(before) != fingerprint(path.stat()):
        raise ResourceError("directory changed while hashing: {}".format(path))
    return digest.hexdigest()


def read_input_list(path):
    """Require LF records; accept an optional final LF but no empty record."""
    data = path.read_bytes()
    try:
        text = data.decode("utf-8")
    except UnicodeError as exc:
        raise ResourceError("input list must be UTF-8: {}".format(path)) from exc
    lines = text.split("\n")
    if lines[-1] == "":
        lines.pop()
    if not lines or any(not line for line in lines):
        raise ResourceError("input list contains an empty record: {}".format(path))
    return [validate_path(line) for line in lines]


def same_file_or_path(left, right):
    if left.resolve() == right.resolve():
        return True
    return left.exists() and right.exists() and os.path.samefile(left, right)


def prepare_manifest(cwd, manifest, inputs=(), outputs=(), directories=()):
    """Validate and atomically write; all logical resource paths resolve at cwd."""
    cwd = Path(cwd).resolve(strict=True)
    if not cwd.is_dir():
        raise ResourceError("cwd is not a directory")
    validate_path(manifest)
    groups = [("input", list(inputs)), ("output", list(outputs)),
              ("directory", list(directories))]
    if sum(len(paths) for _, paths in groups) > MAX_RECORDS:
        raise ResourceError("manifest exceeds 8192 records")
    if len(groups[1][1]) > MAX_OUTPUTS or len(groups[2][1]) > MAX_DIRECTORIES:
        raise ResourceError("manifest exceeds 512 outputs or 512 directories")
    manifest_path = cwd / manifest
    # Parent must already exist; creating it could change source membership.
    checked_path(cwd, str(Path(manifest).parent).replace("\\", "/"))
    if manifest_path.exists() or manifest_path.is_symlink():
        checked_path(cwd, manifest)
        if not manifest_path.is_file():
            raise ResourceError("manifest destination must be a regular file")
    resolved = []
    for kind, paths in groups:
        seen = set()
        for text in paths:
            validate_path(text)
            if text in seen:
                raise ResourceError("duplicate {} path: {}".format(kind, text))
            seen.add(text)
            path = checked_path(cwd, text)
            if kind == "directory":
                if path.resolve() == manifest_path.parent.resolve():
                    raise ResourceError("manifest is a direct child of recorded directory: {}".format(text))
            elif same_file_or_path(path, manifest_path):
                raise ResourceError("manifest cannot fingerprint itself: {}".format(text))
            resolved.append((kind, text, path))
    content = bytearray(b"XHRESOURCES 1\n")
    for kind, text, path in resolved:
        digest = directory_digest(path, text) if kind == "directory" else file_digest(path)
        content.extend((kind + "\t" + digest + "\t" + text + "\n").encode("utf-8"))
        if len(content) > MAX_MANIFEST_BYTES:
            raise ResourceError("manifest exceeds 1 MiB")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", prefix=".xhresources-",
                                         dir=manifest_path.parent, delete=False) as target:
            temporary = target.name
            target.write(content)
            target.flush()
            os.fsync(target.fileno())
        os.replace(temporary, manifest_path)
        temporary = None
    finally:
        if temporary is not None:
            os.unlink(temporary)
    return len(resolved)


class InputAction(argparse.Action):
    def __call__(self, parser, namespace, values, option_string=None):
        items = list(getattr(namespace, self.dest, None) or [])
        items.append((option_string == "--input-list", values))
        setattr(namespace, self.dest, items)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cwd", default=".", help="make cwd used for all relative paths")
    parser.add_argument("--manifest", required=True, help="relative manifest destination (parent must exist)")
    parser.add_argument("--input", dest="input_specs", action=InputAction, metavar="PATH")
    parser.add_argument("--input-list", dest="input_specs", action=InputAction, metavar="FILE")
    parser.add_argument("--output", action="append", default=[], metavar="PATH", help="existing logical target path")
    parser.add_argument("--directory", action="append", default=[], metavar="PATH", help="direct child membership snapshot")
    args = parser.parse_args(argv)
    try:
        cwd = Path(args.cwd).resolve(strict=True)
        inputs = []
        for is_list, text in args.input_specs or []:
            validate_path(text)
            inputs.extend(read_input_list(checked_path(cwd, text)) if is_list else [text])
        prepare_manifest(cwd, args.manifest, inputs, args.output, args.directory)
    except (OSError, ValueError) as exc:
        parser.exit(1, "prepare_resources: {}\n".format(exc))
    return 0


if __name__ == "__main__":
    sys.exit(main())
