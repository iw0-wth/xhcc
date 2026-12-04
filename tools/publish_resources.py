"""Publish an already prepared directory; never run generators or commands.

The caller must bind resource and manifest paths to this ONE directory. Existing
BUILD-level manifests and genhdr outputs cannot become one transaction until
that integration is done. Manifest contents/logical paths are never rewritten
or checked: prepare_resources must prepare them before calling this tool.

This is a rollback transaction, NOT crash-atomic or reader-concurrent-safe:
renaming live to backup leaves a short interval with no live directory.
Callers must serialize writers and exclude readers. Directory parent mtimes
are not preserved. All validation and hashing precede the first live rename.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import tempfile
import uuid

MAX_PATH_BYTES = 511
MAX_FILES = 8192
MAX_BYTES = 256 * 1024 * 1024


def _plain(info):
    return not (stat.S_ISLNK(info.st_mode) or
                getattr(info, 'st_file_attributes', 0) & 0x400)


def _path(value):
    path = Path(os.path.abspath(value))
    for part in [path, *path.parents]:
        if os.path.lexists(part) and not _plain(part.lstat()):
            raise ValueError('symlink/reparse path: ' + str(part))
    return path


def _inside(path, root):
    return path == root or root in path.parents


def _inventory(root):
    if not root.is_dir():
        raise ValueError('directory required: ' + str(root))
    files, count, size = {}, 0, 0
    for base, dirs, names in os.walk(root, followlinks=False):
        seen = set()
        for name in dirs + names:
            path = Path(base) / name
            relative = path.relative_to(root)
            info = path.lstat()
            if not _plain(info) or not (stat.S_ISDIR(info.st_mode) or
                                        stat.S_ISREG(info.st_mode)):
                raise ValueError('special file/reparse path: ' + str(path))
            # Case-fold collisions are rejected on every host for portable output.
            key = name.casefold()
            if key in seen:
                raise ValueError('case-colliding names: ' + str(path))
            seen.add(key)
            if len(relative.as_posix().encode('utf-8')) > MAX_PATH_BYTES:
                raise ValueError('relative path exceeds 511 UTF-8 bytes')
            if stat.S_ISREG(info.st_mode):
                count += 1
                size += info.st_size
                if count > MAX_FILES or size > MAX_BYTES:
                    raise ValueError('directory exceeds file/byte limits')
                files[relative] = info
    return files


def _hash(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(64 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def _owned(path, parent, owned):
    # Every destructive operation is restricted to an exact recorded sibling.
    if path not in owned or path.parent != parent or not path.name.startswith('.publish-'):
        raise ValueError('unowned temporary path: ' + str(path))
    if os.path.lexists(path) and (not _plain(path.lstat()) or not path.is_dir()):
        raise ValueError('temporary path replaced: ' + str(path))
    return path


def publish(staging, destination):
    """Return a JSON-serializable report; errors raise and attempt live rollback.

    If rollback itself fails, live may be absent: the exception identifies the
    backup_retained path holding the old state. Candidate cleanup failure adds
    candidate_retained and cleanup_warning attributes to the original exception.
    Cleanup errors after installation return published=True plus a warning and
    backup_retained. Concurrent modifications of any involved path are unsupported.
    Staging bytes and mtimes remain untouched (reads may update access times).
    """
    staging, destination = _path(staging), _path(destination)
    if _inside(staging, destination) or _inside(destination, staging):
        raise ValueError('staging and destination must be disjoint')
    parent = destination.parent
    if not parent.is_dir():
        raise ValueError('destination parent must already exist')
    source = _inventory(staging)
    existed = os.path.lexists(destination)
    old = _inventory(destination) if existed else {}
    owned = set()
    candidate = Path(tempfile.mkdtemp(prefix='.publish-candidate-', dir=parent))
    owned.add(candidate)
    backup = parent / ('.publish-backup-' + uuid.uuid4().hex)
    owned.add(backup)
    report = {'published': False, 'staging': str(staging),
              'destination': str(destination), 'files': len(source),
              'bytes': sum(info.st_size for info in source.values()),
              'sha256': {}, 'warnings': [], 'backup_retained': None}
    backed_up = False
    try:
        # copytree includes empty directories, and copy2 preserves changed-file mtimes.
        shutil.copytree(staging, candidate, dirs_exist_ok=True, copy_function=shutil.copy2)
        copied = _inventory(candidate)
        if copied.keys() != source.keys():
            raise ValueError('candidate inventory differs from staging')
        for relative, info in source.items():
            digest = _hash(staging / relative)
            if _hash(candidate / relative) != digest:
                raise ValueError('candidate differs from staging: ' + str(relative))
            report['sha256'][relative.as_posix()] = digest
            if relative in old and old[relative].st_size == info.st_size:
                if _hash(destination / relative) == digest:
                    current = (candidate / relative).stat()
                    os.utime(candidate / relative,
                             ns=(current.st_atime_ns, old[relative].st_mtime_ns))
        if existed:
            _owned(backup, parent, owned)
            if os.path.lexists(backup):
                raise ValueError('backup path already exists')
            os.replace(destination, backup)
            backed_up = True
        try:
            os.replace(_owned(candidate, parent, owned), destination)
        except Exception:
            if backed_up:
                try:
                    os.replace(_owned(backup, parent, owned), destination)
                    backed_up = False
                except Exception as rollback_error:
                    failure = RuntimeError('rollback failed; live state unavailable; '
                                           'old state retained at ' + str(backup))
                    failure.backup_retained = str(backup)
                    raise failure from rollback_error
            raise
        report['published'] = True
        if backed_up:
            try:
                shutil.rmtree(_owned(backup, parent, owned))
            except Exception as error:
                report['backup_retained'] = str(backup)
                report['warnings'].append('backup cleanup failed: ' + str(error))
        return report
    except Exception as error:
        if os.path.lexists(candidate):
            try:
                shutil.rmtree(_owned(candidate, parent, owned))
            except Exception as cleanup_error:
                # Keep the original exception/type and expose retained state to CLI/API.
                error.candidate_retained = str(candidate)
                error.cleanup_warning = 'candidate cleanup failed: ' + str(cleanup_error)
        raise


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--staging', required=True)
    parser.add_argument('--destination', required=True)
    parser.add_argument('--report', help='optional external JSON report path')
    args = parser.parse_args(argv)
    report_path = None
    try:
        if args.report:
            report_path = _path(args.report)
            for root in (_path(args.staging), _path(args.destination)):
                if _inside(report_path, root) or _inside(root, report_path):
                    raise ValueError('report must be outside staging and destination')
            if not report_path.parent.is_dir() or report_path.is_dir():
                raise ValueError('report requires an existing parent and a file path')
        report = publish(args.staging, args.destination)
    except Exception as error:
        failure = {'published': False, 'error': str(error)}
        for key in ('backup_retained', 'candidate_retained', 'cleanup_warning'):
            if hasattr(error, key):
                failure[key] = getattr(error, key)
        print(json.dumps(failure))
        return 1
    if report_path:
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8',
                                             dir=report_path.parent,
                                             prefix='.publish-report-', delete=False) as stream:
                temporary = Path(stream.name)
                stream.write(json.dumps(report, indent=2) + '\n')
            # This exact path was allocated by NamedTemporaryFile in the report parent.
            os.replace(temporary, report_path)
        except Exception as error:
            report['warnings'].append('report write failed: ' + str(error))
        finally:
            if temporary and temporary.exists():
                try:
                    temporary.unlink()
                except OSError as error:
                    report['warnings'].append('report temporary retained at ' +
                                              str(temporary) + ': ' + str(error))
    print(json.dumps(report, sort_keys=True))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
