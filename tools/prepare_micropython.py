#!/usr/bin/env python3
"""Prepare the declared minimal MCU profile in a bounded, disposable shadow.

This is a trusted host adapter, not dependency discovery or a generic MPY port
runner. Config paths in source_paths/source_directories/producer_inputs are
project-root relative POSIX names. Other filesystem paths are absolute. Packages,
module and toolchain originals are host-pinned before/after preparation; the C
manifest verifies their published identity copies, not live external originals.
The caller must exclude concurrent readers/writers during preparation/publication.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import stat
import subprocess
import sys
import tempfile

import prepare_resources as resources
import publish_resources as publisher

MAX_FILES = 30000
MAX_BYTES = 512 * 1024 * 1024
HEADERS = ('mpversion.h', 'qstrdefs.generated.h', 'moduledefs.h', 'root_pointers.h')
FIELDS = {'schema', 'profile', 'project_root', 'build', 'source_paths',
          'source_input_list', 'source_directories', 'producer_inputs', 'packages',
          'module', 'toolchain_inputs', 'tools', 'environment', 'cflags'}
REQUIRED = FIELDS - {'source_input_list'}


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate JSON field: ' + key)
        result[key] = value
    return result


def strings(value, label):
    if not isinstance(value, list) or any(not isinstance(x, str) or not x or '\0' in x for x in value):
        raise ValueError(label + ' must be an array of nonempty strings')
    if len(set(value)) != len(value):
        raise ValueError('duplicate ' + label)
    return value


def relative(text):
    resources.validate_path(text)
    if any(p in ('', '.', '..') for p in text.split('/')):
        raise ValueError('expected normalized project-relative path: ' + text)
    return text


def absolute(text):
    if not isinstance(text, str) or not Path(text).is_absolute():
        raise ValueError('expected absolute filesystem path: ' + str(text))
    return publisher._path(text)


def load_config(path):
    config = json.loads(path.read_text(encoding='utf-8'), object_pairs_hook=unique_object)
    if not isinstance(config, dict) or set(config) - FIELDS or REQUIRED - set(config):
        raise ValueError('unknown or missing config fields')
    if type(config['schema']) is not int or config['schema'] != 1 or config['profile'] != 'minimal-mcu':
        raise ValueError('only schema 1 / minimal-mcu is supported')
    root = absolute(config['project_root'])
    if not (root / 'ports/minimal').is_dir():
        raise ValueError('project_root must contain ports/minimal')
    relative(config['build'])
    if len(PurePosixPath(config['build']).parts) != 1:
        raise ValueError('build must be one directory name relative to ports/minimal')
    for key in ('source_paths', 'source_directories', 'producer_inputs'):
        for text in strings(config[key], key):
            relative(text)
    for key in ('packages', 'toolchain_inputs'):
        for text in strings(config[key], key):
            absolute(text)
    absolute(config['module'])
    if 'source_input_list' in config:
        absolute(config['source_input_list'])
    if not isinstance(config['tools'], dict) or set(config['tools']) != {'make', 'python', 'gcc'}:
        raise ValueError('tools requires make, python, gcc')
    for tool in config['tools'].values():
        if not isinstance(tool, dict) or set(tool) != {'path', 'version'} or not isinstance(tool['version'], str) or not tool['version']:
            raise ValueError('each tool requires executable path and expected version substring')
        absolute(tool['path'])
    env = config['environment']
    if not isinstance(env, dict) or any(not isinstance(k, str) or not k or '=' in k or '\0' in k or not isinstance(v, str) or '\0' in v for k, v in env.items()):
        raise ValueError('environment must contain string names/values')
    flags = config['cflags']
    if not isinstance(flags, list) or any(not isinstance(x, str) or not x or '\0' in x or '\n' in x for x in flags):
        raise ValueError('cflags must be an ordered array of nonempty strings')
    if '-I$(BUILD)/prepared' not in flags or '-DXHCC_MCU_ONLY=1' not in flags:
        raise ValueError('cflags require -I$(BUILD)/prepared and -DXHCC_MCU_ONLY=1')
    if any(x == '-I$(BUILD)' or ('XHCC_MCU_ONLY' in x and x != '-DXHCC_MCU_ONLY=1') for x in flags):
        raise ValueError('unsupported old include root or MCU override')
    return config


def regular(path, allow_hardlinks=False):
    path = publisher._path(path)
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or (info.st_nlink != 1 and not allow_hardlinks):
        raise ValueError('regular non-hardlinked file required: ' + str(path))
    return path


def stream_digest(path):
    # Windows stat(path) synthesizes .exe permission bits differently from fstat.
    # Compare file type plus identity/size/mtime, rather than those permission bits.
    def stamp(info):
        return (info.st_dev, info.st_ino, stat.S_IFMT(info.st_mode), info.st_size,
                info.st_mtime_ns, info.st_ctime_ns if os.name != 'nt' else 0)
    before = path.stat()
    result = hashlib.sha256()
    with path.open('rb') as stream:
        opened = os.fstat(stream.fileno())
        if stamp(before) != stamp(opened):
            raise ValueError('file changed before hashing: ' + str(path))
        for block in iter(lambda: stream.read(65536), b''):
            result.update(block)
        if stamp(opened) != stamp(os.fstat(stream.fileno())):
            raise ValueError('file changed while hashing: ' + str(path))
    if stamp(opened) != stamp(path.stat()):
        raise ValueError('file changed after hashing: ' + str(path))
    return result.hexdigest()


def pin(paths, readonly_tools=()):
    return {str(p): stream_digest(regular(p, p in readonly_tools)) for p in paths}


def write_json(path, value):
    path.write_text(json.dumps(value, sort_keys=True, indent=2) + '\n', encoding='utf-8')


def prepare(config, report_path, report):
    root = absolute(config['project_root'])
    port = root / 'ports/minimal'
    build = port / config['build']
    live = build / 'prepared'
    # This one live namespace creation precedes every directory membership seal.
    publisher._path(build)
    build.mkdir(exist_ok=True)
    selected = list(config['source_paths'])
    if config.get('source_input_list'):
        selected += [relative(p) for p in resources.read_input_list(regular(Path(config['source_input_list'])))]
    if len(set(selected)) != len(selected):
        raise ValueError('duplicate source path')
    files = set(selected)
    directories = set(config['source_directories'])
    child_dirs = set()
    membership = {}
    for text in sorted(directories):
        path = publisher._path(root / text)
        if not path.is_dir():
            raise ValueError('source directory required: ' + text)
        membership[text] = resources.directory_digest(path)
        for child in path.iterdir():
            child = publisher._path(child)
            if child.is_file():
                files.add(child.relative_to(root).as_posix())
            elif child.is_dir():
                child_dirs.add(child.relative_to(root).as_posix())
            else:
                raise ValueError('unsupported source child: ' + str(child))
    build_rel = build.relative_to(root).as_posix()
    for text in files | directories:
        relative(text)
        if text == build_rel or text.startswith(build_rel + '/'):
            raise ValueError('live BUILD files/directories cannot be source inputs')
        # Never seed a shadow with historical generated resources.
        if 'genhdr' in PurePosixPath(text).parts or 'prepared' in PurePosixPath(text).parts:
            raise ValueError('generated state cannot be a source input: ' + text)
    if not config['producer_inputs'] or 'ports/minimal/Makefile' not in config['producer_inputs'] or not set(config['producer_inputs']) <= files:
        raise ValueError('producer_inputs must include Makefile and belong to copied source files')
    externals = [Path(p) for p in config['packages'] + config['toolchain_inputs']]
    readonly_tools = {Path(t['path']) for t in config['tools'].values()}
    externals += [Path(config['module'])] + list(readonly_tools)
    if config.get('source_input_list'):
        externals.append(Path(config['source_input_list']))
    sources = [root / p for p in sorted(files)]
    # Cap the actual copy closure, including implicit immediate-directory files.
    copied = sources + externals
    total = sum(regular(p, p in readonly_tools).stat().st_size for p in copied)
    if len(copied) > MAX_FILES or total > MAX_BYTES:
        raise ValueError('shadow exceeds 30000 files / 512 MiB')
    before = pin(copied, readonly_tools)
    report.update(source_files=len(sources), source_bytes=sum(p.stat().st_size for p in sources), host_pins=before)
    with tempfile.TemporaryDirectory(prefix='xhcc-mpy-') as temporary:
        shadow = Path(temporary) / 'project'
        cwd = shadow / 'ports/minimal'
        stage = cwd / config['build'] / 'prepared'
        identity = stage / 'identity'
        identity.mkdir(parents=True)
        for text in sorted(directories | child_dirs):
            (shadow / text).mkdir(parents=True, exist_ok=True)
        for source in sources:
            target = shadow / source.relative_to(root)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
            if resources.file_digest(target) != before[str(source)]:
                raise ValueError('source changed during copy: ' + str(source))
        for text, digest in membership.items():
            if resources.directory_digest(shadow / text) != digest:
                raise ValueError('shadow directory membership differs: ' + text)
        snapshots = []
        snapshot_map = []
        groups = [('packages', config['packages']), ('toolchain', config['toolchain_inputs']), ('module', [config['module']])]
        if config.get('source_input_list'):
            groups.append(('source-list', [config['source_input_list']]))
        for group, paths in groups:
            for index, text in enumerate(paths):
                source = Path(text)
                target = identity / group / (str(index) + '-' + before[str(source)] + '.bin')
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(source, target)
                if resources.file_digest(target) != before[str(source)]:
                    raise ValueError('identity changed during copy: ' + text)
                logical = target.relative_to(cwd).as_posix()
                snapshots.append(logical)
                snapshot_map.append({'original': text, 'sha256': before[str(source)], 'snapshot': logical})
        # Only the explicitly declared overrides are persisted in the profile.
        # Unlisted inherited environment is outside the reproducibility contract.
        environment = dict(os.environ, **config['environment'])
        commands = []
        for name, tool in config['tools'].items():
            command = [tool['path'], '--version']
            result = subprocess.run(command, cwd=cwd, env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            commands.append({'argv': command, 'returncode': result.returncode, 'stdout': result.stdout.decode('utf-8', 'replace'), 'stderr': result.stderr.decode('utf-8', 'replace')})
            report['versions'] = commands
            if result.returncode or tool['version'] not in commands[-1]['stdout'] + commands[-1]['stderr'] or (name == 'make' and 'GNU Make' not in commands[-1]['stdout']):
                raise ValueError('tool version mismatch: ' + name)
        logical_build = config['build']
        argv = [config['tools']['make']['path'], '-B', 'CROSS=1', 'XHCC_MCU_ONLY=1', 'MICROPY_ROM_TEXT_COMPRESSION=0', 'MICROPY_USE_COMPILER_PLUGIN=none', 'FROZEN_MANIFEST=', 'BUILD=' + logical_build, 'HEADER_BUILD=' + logical_build + '/prepared/genhdr', 'PYTHON=' + config['tools']['python']['path'], 'CC=' + config['tools']['gcc']['path'], 'CFLAGS=' + ' '.join(config['cflags'])]
        argv += [logical_build + '/prepared/genhdr/' + name for name in HEADERS]
        report['producer_argv'] = argv
        stdout_path, stderr_path = Path(str(report_path) + '.stdout.log'), Path(str(report_path) + '.stderr.log')
        report.update(stdout=str(stdout_path), stderr=str(stderr_path))
        with stdout_path.open('wb') as out, stderr_path.open('wb') as err:
            result = subprocess.run(argv, cwd=cwd, env=environment, stdout=out, stderr=err)
        report['producer_returncode'] = result.returncode
        if result.returncode:
            raise ValueError('producer failed with exit ' + str(result.returncode))
        if pin(copied, readonly_tools) != before:
            raise ValueError('live declared input changed during preparation')
        for entry in snapshot_map:
            if stream_digest(regular(cwd / entry['snapshot'])) != entry['sha256']:
                raise ValueError('producer modified identity snapshot: ' + entry['snapshot'])
        for source in sources:
            if stream_digest(regular(shadow / source.relative_to(root))) != before[str(source)]:
                raise ValueError('producer modified declared shadow input: ' + str(source))
        for text, digest in membership.items():
            if resources.directory_digest(root / text) != digest or resources.directory_digest(shadow / text) != digest:
                raise ValueError('declared source membership changed: ' + text)
        generated = publisher._inventory(stage / 'genhdr')
        for name in HEADERS:
            regular(stage / 'genhdr' / name)
        outputs = [(stage / 'genhdr' / p).relative_to(cwd).as_posix() for p in sorted(generated)]
        fragment_dirs = [(Path(base)).relative_to(cwd).as_posix() for base, _, _ in os.walk(stage / 'genhdr')]
        source_names = [os.path.relpath(p, port).replace('\\', '/') for p in sources]
        (identity / 'input.list').write_text(''.join(p + '\n' for p in source_names), encoding='utf-8')
        profile = {'config': config, 'producer_argv': argv, 'host_pins': before, 'snapshots': snapshot_map,
                   'boundary': 'Declared tested minimal profile only; no exhaustive include closure discovery. C gate checks published identity copies, not live external originals or arbitrary consumer flags. Module is hashed, never executed.'}
        write_json(identity / 'profile.json', profile)
        metadata = [(identity / n).relative_to(cwd).as_posix() for n in ('input.list', 'profile.json')]
        manifest = logical_build + '/prepared/resources.manifest'
        source_dirs = [os.path.relpath(root / p, port).replace('\\', '/') for p in sorted(directories)]
        report['manifest_records'] = resources.prepare_manifest(cwd, manifest, source_names + snapshots + metadata, outputs, source_dirs + sorted(fragment_dirs))
        # Manifest hashing itself is read-only; recheck originals at the publication boundary.
        if pin(copied, readonly_tools) != before or any(resources.directory_digest(root / p) != d for p, d in membership.items()):
            raise ValueError('live declared input changed before publication')
        report['outputs'] = {p: resources.file_digest(cwd / p) for p in outputs}
        report['publication'] = publisher.publish(stage, live)
        report['published'] = True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', required=True)
    parser.add_argument('--report', required=True, help='external JSON evidence path; parent must exist')
    args = parser.parse_args(argv)
    report = {'published': False}
    report_path = None
    try:
        config_path = regular(Path(args.config).absolute())
        config = load_config(config_path)
        proposed_report = absolute(str(Path(args.report).absolute()))
        root = absolute(config['project_root'])
        if publisher._inside(proposed_report, root) or not proposed_report.parent.is_dir():
            raise ValueError('report and sibling logs require an existing parent outside project_root')
        for path in (proposed_report, Path(str(proposed_report) + '.stdout.log'), Path(str(proposed_report) + '.stderr.log')):
            publisher._path(path)
            if path.exists() and not path.is_file():
                raise ValueError('report/log destination must be a regular file')
        report_path = proposed_report
        prepare(config, report_path, report)
    except Exception as error:
        report['error'] = str(error)
        for key in ('backup_retained', 'candidate_retained', 'cleanup_warning'):
            if hasattr(error, key):
                report[key] = getattr(error, key)
    if report_path is not None:
        try:
            write_json(report_path, report)
        except OSError as error:
            report['report_error'] = str(error)
    print(json.dumps(report, sort_keys=True))
    return 0 if report['published'] else 1


if __name__ == '__main__':
    sys.exit(main())
