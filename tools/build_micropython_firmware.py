#!/usr/bin/env python3
"""Host workflow: consume prepared minimal-mcu objects, then fixed-module xhlinker.

No preparation runs unless --prepare is explicit. Firmware schema 1 requires
ordered object_targets (BUILD/*.o), runtime_objects [{path, sha256}],
linker_script {path, sha256}, elf_target and bin_target (BUILD/*.elf / *.bin).
Optional entry is a literal symbol; absent entry uses the script's ENTRY.
Runtime records may carry producer/license/provenance metadata, retained verbatim
without asserting verified source provenance. No runtime/module/flag selection is
accepted here: the actual module is pinned by the prepared profile and C gate.
The general input cap is 256 including runtime objects; the measured MPY case is
140 compiled plus 8 caller-supplied runtime objects. Runtime licensing obligations
remain those of the supplied objects (including known GPL provenance).

--check-only writes only the external report, with no wrapper/module execution.
--dry-run executes both fixed-module make -n stages and C gates; link dry-run
requires existing object files because compile -n does not produce objects.
This host workflow does not change frozen NuttX 13.1.1 output policy or select a
runtime from metadata. Use a compatible host module for incremental replacement;
versioned output workflows are separate. Hashes do not lock concurrent writers.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

import prepare_micropython as prep
import run_prepared_micropython as consumer

FIELDS = {'schema', 'object_targets', 'runtime_objects', 'linker_script',
          'elf_target', 'bin_target', 'entry'}
WORD = re.compile(r'[A-Za-z0-9_./-]+\Z')
SYMBOL = re.compile(r'[A-Za-z_][A-Za-z0-9_]*\Z')


def word(text):
    if not isinstance(text, str) or not WORD.fullmatch(text) or len(text.encode()) > 511:
        raise ValueError('unsupported make/link word: ' + str(text))
    return text


def target(text, build, suffix):
    consumer.targets_checked([text])
    word(text)
    if not text.startswith(build + '/') or not text.endswith(suffix) or '/prepared/' in text:
        raise ValueError('target must be below BUILD with suffix ' + suffix)
    return text


def record(value, metadata=False):
    allowed = {'path', 'sha256'} | ({'producer', 'license', 'provenance'} if metadata else set())
    if not isinstance(value, dict) or set(value) - allowed or {'path', 'sha256'} - set(value):
        raise ValueError('invalid pinned input record')
    prep.absolute(value['path'])
    if not isinstance(value['sha256'], str) or not consumer.SHA.fullmatch(value['sha256']):
        raise ValueError('expected lowercase SHA-256')
    return value


def load_firmware(path, config):
    data = json.loads(path.read_text(encoding='utf-8'), object_pairs_hook=prep.unique_object)
    if not isinstance(data, dict) or set(data) - FIELDS or FIELDS - {'entry'} - set(data):
        raise ValueError('unknown or missing firmware config fields')
    if type(data['schema']) is not int or data['schema'] != 1:
        raise ValueError('firmware schema must be 1')
    objects = prep.strings(data['object_targets'], 'object_targets')
    if not objects:
        raise ValueError('at least one object target required')
    for text in objects:
        target(text, config['build'], '.o')
    runtimes = data['runtime_objects']
    if not isinstance(runtimes, list) or len(objects) + len(runtimes) > 256:
        raise ValueError('maximum 256 total link object inputs')
    for item in runtimes:
        record(item, metadata=True)
    record(data['linker_script'])
    runtime_paths = [str(prep.absolute(r['path'])) for r in runtimes]
    if len(set(runtime_paths)) != len(runtime_paths):
        raise ValueError('duplicate runtime object')
    for key, suffix in [('elf_target', '.elf'), ('bin_target', '.bin')]:
        target(data[key], config['build'], suffix)
    if 'entry' in data and (not isinstance(data['entry'], str) or not SYMBOL.fullmatch(data['entry'])):
        raise ValueError('entry must be a literal symbol')
    return data


def validate_live(firmware):
    for item in firmware['runtime_objects'] + [firmware['linker_script']]:
        if prep.stream_digest(prep.regular(Path(item['path']))) != item['sha256']:
            raise ValueError('live firmware input changed: ' + item['path'])


def unchanged(pins):
    for path, digest in pins.items():
        if prep.stream_digest(prep.regular(path, allow_hardlinks=True)) != digest:
            raise ValueError('workflow input changed: ' + str(path))


def snapshot(path, elf=False):
    path = prep.regular(path)
    if not path.stat().st_size:
        raise ValueError('empty firmware output: ' + str(path))
    if elf:
        with path.open('rb') as stream:
            if stream.read(4) != b'\x7fELF':
                raise ValueError('firmware output lacks ELF magic: ' + str(path))
    return {'path': str(path), 'sha256': prep.stream_digest(path),
            'bytes': path.stat().st_size, 'mtime_ns': path.stat().st_mtime_ns}


def link_plan(config, firmware, runtime):
    root, port, build, manifest, profile, pins, tools = consumer.checked_profile(config)
    package_root = prep.publisher._path(Path(os.path.commonpath([str(Path(p).parent) for p in config['packages']])))
    mappings = [(root, '/'), (package_root, '/packages')]
    runtime_paths = [Path(item['path']) for item in firmware['runtime_objects']]
    guests = []
    if runtime_paths:
        runtime_root = prep.publisher._path(Path(os.path.commonpath([str(p.parent) for p in runtime_paths])))
        mappings.append((runtime_root, '/runtime'))
        guests = [word('/runtime/' + p.relative_to(runtime_root).as_posix()) for p in runtime_paths]
    script = Path(firmware['linker_script']['path'])
    if prep.publisher._inside(script, root):
        script_guest = word('/' + script.relative_to(root).as_posix())
    else:
        mappings.append((script.parent, '/script'))
        script_guest = word('/script/' + script.name)
    for host, guest in mappings:
        if host == Path(host.anchor) or '::' in str(host):
            raise ValueError('unsafe preopen root')
    if config['environment'].get('XHCC_PACKAGE_ROOT', '/packages') != '/packages':
        raise ValueError('XHCC_PACKAGE_ROOT must be /packages')
    ordered = firmware['object_targets'] + guests
    dependencies = ' '.join(ordered + [script_guest, config['build'] + '/xhccm-firmware.mk'])
    lines = ['all: ' + firmware['elf_target'] + ' ' + firmware['bin_target'], '']
    for key in ('elf_target', 'bin_target'):
        output = firmware[key]
        command = 'xhlinker --target arm -T ' + script_guest
        if 'entry' in firmware:
            command += ' -e ' + firmware['entry']
        command += ' -o ' + output
        if key == 'bin_target':
            command += ' --oformat=binary'
        lines += [output + ': ' + dependencies, '\t' + command + ' ' + ' '.join(ordered), '']
    wrapper = ('\n'.join(lines) + '\n').encode()
    environment = dict(config['environment'], XHCC_PACKAGE_ROOT='/packages')
    command = [str(runtime), 'run'] + ['--dir=' + str(host) + '::' + guest for host, guest in mappings]
    command += [arg for key, value in environment.items() for arg in ('--env', key + '=' + value)]
    command += [config['module'], 'make', '--resource-manifest', config['build'] + '/prepared/resources.manifest',
                '-C', '/ports/minimal', '-f', config['build'] + '/xhccm-firmware.mk']
    return port, build, wrapper, command, environment, pins, tools


def link(config, firmware, runtime, report_path, report, dry_run, check_only):
    validate_live(firmware)
    port, build, wrapper, command, environment, pins, tools = link_plan(config, firmware, runtime)
    wrapper_path = prep.publisher._path(build / 'xhccm-firmware.mk')
    if wrapper_path.exists():
        prep.regular(wrapper_path)
    command += (['-n'] if dry_run else []) + [firmware['elf_target'], firmware['bin_target']]
    report.update(argv=command, cwd=str(port), environment=environment,
                  wrapper=str(wrapper_path), wrapper_sha256=hashlib.sha256(wrapper).hexdigest(),
                  started=False, dry_run=dry_run, check_only=check_only,
                  ordered_inputs=firmware['object_targets'] + [r['path'] for r in firmware['runtime_objects']])
    if check_only:
        report['host_validated'] = True
        return 0
    for name in firmware['object_targets']:
        prep.regular(port / name)  # A successful compile must actually leave its declared objects.
    if not wrapper_path.exists() or wrapper_path.read_bytes() != wrapper:
        wrapper_path.write_bytes(wrapper)
    stdout, stderr = Path(str(report_path) + '.stdout.log'), Path(str(report_path) + '.stderr.log')
    report.update(stdout=str(stdout), stderr=str(stderr), started=True)
    runtime_sha = prep.stream_digest(runtime)
    started = time.monotonic()
    with stdout.open('wb') as out, stderr.open('wb') as err:
        result = subprocess.run(command, cwd=port, env=dict(os.environ, **environment), stdout=out, stderr=err)
    report.update(returncode=result.returncode, elapsed_seconds=time.monotonic() - started,
                  stdout_sha256=prep.stream_digest(stdout), stderr_sha256=prep.stream_digest(stderr))
    for text, digest in pins.items():
        if prep.stream_digest(prep.regular(Path(text), text in tools)) != digest:
            raise ValueError('live declared input changed during link: ' + text)
    if prep.stream_digest(runtime) != runtime_sha:
        raise ValueError('runtime changed during link')
    validate_live(firmware)
    report['inputs_unchanged'] = True
    if not result.returncode and not dry_run:
        report['outputs'] = {key: snapshot(port / firmware[key], key == 'elf_target')
                             for key in ('elf_target', 'bin_target')}
    return result.returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('config', 'firmware-config', 'wasmtime', 'report'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--prepare', action='store_true', help='explicitly invoke the existing host producer first')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--check-only', action='store_true')
    mode.add_argument('--dry-run', action='store_true')
    args = parser.parse_args(argv)
    report = {'success': False, 'started': False, 'boundary': 'Trusted config author; hashes do not lock concurrent writers.'}
    report_path = None
    status = 1
    try:
        config_path = prep.regular(Path(args.config).absolute())
        firmware_path = prep.regular(Path(args.firmware_config).absolute())
        config = prep.load_config(config_path)
        firmware = load_firmware(firmware_path, config)
        runtime = prep.regular(Path(args.wasmtime).absolute(), allow_hardlinks=True)
        workflow_pins = {path: prep.stream_digest(path) for path in (config_path, firmware_path, runtime)}
        root = prep.absolute(config['project_root'])
        port = root / 'ports/minimal'
        # Validate every generated report/log name before invoking even the producer.
        proposed = prep.absolute(str(Path(args.report).absolute()))
        protected = {config_path, firmware_path, runtime}
        protected.update(prep.absolute(p) for p in config['packages'] + config['toolchain_inputs'] + [config['module']])
        protected.update(prep.absolute(t['path']) for t in config['tools'].values())
        protected.update(prep.absolute(item['path']) for item in firmware['runtime_objects'] + [firmware['linker_script']])
        if config.get('source_input_list'):
            protected.add(prep.absolute(config['source_input_list']))
        outputs = [port / firmware[k] for k in ('elf_target', 'bin_target')]
        object_paths = [port / p for p in firmware['object_targets']]
        wrappers = [prep.publisher._path(port / config['build'] / name)
                    for name in ('xhccm-consume.mk', 'xhccm-firmware.mk')]
        if set(outputs + object_paths + wrappers) & protected:
            raise ValueError('build output/wrapper would overwrite an input')
        for wrapper in wrappers:
            if wrapper.exists():
                prep.regular(wrapper)
        for suffix in ('', '.prepare', '.prepare.stdout.log', '.prepare.stderr.log',
                       '.compile.stdout.log', '.compile.stderr.log', '.link.stdout.log', '.link.stderr.log'):
            candidate = prep.publisher._path(Path(str(proposed) + suffix))
            if prep.publisher._inside(candidate, root) or not candidate.parent.is_dir():
                raise ValueError('reports require existing parent outside project_root')
            if candidate in protected:
                raise ValueError('report/log would overwrite an input')
            if candidate.exists():
                prep.regular(candidate)
        report_path = proposed
        if args.prepare and (args.check_only or args.dry_run):
            raise ValueError('--prepare cannot be combined with --check-only or --dry-run')
        report.update(firmware_config={'path': str(firmware_path), 'sha256': workflow_pins[firmware_path], 'config': firmware},
                      config={'path': str(config_path), 'sha256': workflow_pins[config_path]},
                      object_count=len(object_paths), runtime_object_count=len(firmware['runtime_objects']),
                      wasmtime={'path': str(runtime), 'sha256': workflow_pins[runtime]},
                      prior_outputs={str(p): snapshot(p) for p in outputs if p.exists()})
        validate_live(firmware)
        if args.prepare:
            prepare_report = Path(str(report_path) + '.prepare')
            status = prep.main(['--config', str(config_path), '--report', str(prepare_report)])
            report['prepare'] = {'report': str(prepare_report), 'returncode': status}
            if status:
                report['failed_stage'] = 'prepare'
                return finish(report_path, report, status)
            unchanged(workflow_pins)
        # Preflight both stages, including mappings, before consumer writes its wrapper.
        preflight = {}
        consumer.consume(config, runtime, Path(str(report_path) + '.compile'), preflight,
                         firmware['object_targets'], check_only=True)
        link_plan(config, firmware, runtime)
        report['compile'] = {'started': False}
        report['started'] = not args.check_only
        report['failed_stage'] = 'compile'
        started = time.monotonic()
        status = consumer.consume(config, runtime, Path(str(report_path) + '.compile'), report['compile'],
                                  firmware['object_targets'], args.dry_run, args.check_only)
        report['compile']['elapsed_seconds'] = time.monotonic() - started
        unchanged(workflow_pins)
        validate_live(firmware)
        if status:
            return finish(report_path, report, status)
        report['failed_stage'] = 'link'
        report['link'] = {'started': False}
        status = link(config, firmware, runtime, Path(str(report_path) + '.link'), report['link'], args.dry_run, args.check_only)
        unchanged(workflow_pins)
        if not status:
            report.pop('failed_stage', None)
            report['success'] = True
    except Exception as error:
        report['error'] = str(error)
        status = 1
    return finish(report_path, report, status)


def finish(path, report, status):
    if path is not None:
        try:
            prep.write_json(path, report)
        except OSError as error:
            report['report_error'] = str(error)
            status = 1
    print(json.dumps(report, sort_keys=True))
    return status


if __name__ == '__main__':
    sys.exit(main())
