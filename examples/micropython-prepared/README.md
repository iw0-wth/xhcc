# MicroPython prepared firmware configuration templates

These are schema-complete configuration templates for the trusted host entry in
[build_micropython_firmware.py](../../tools/build_micropython_firmware.py).
They are **not ready to execute**: source closure, package/toolchain inventories,
object targets, runtime members, hashes and all absolute paths require your own
prepared and audited inputs. The examples do not download sources, install tools,
extract GNU runtime objects or publish firmware.

Read [the prepared-resource contract and recorded validation](../../docs/prepared-project-resources.md)
for the supported profile and evidence boundaries. That record describes a real
49-resource, 140-compiled-object plus eight-runtime-object build. The user directly
confirmed successful MicroPython compilation and linking on physical hardware on
2026-12-16; see [board validation results](../../docs/board-validation-results.en.md)
for the board scenarios and measurement boundaries. These short examples do not
reproduce that complete configuration or its input closure.

## Files and path conventions

- [prepare.template.json](prepare.template.json) contains every required preparation
  field and the optional `source_input_list`. Empty `source_paths` is allowed;
  the input list and declared directories provide the copied sources.
- [firmware.template.json](firmware.template.json) contains every firmware field,
  including the optional literal `entry` symbol.
- [inputs.list.example](inputs.list.example) illustrates source-list syntax with a
  few real paths from the tested port. It is **not a complete input list**.

Copy the templates to your own configuration files and replace every
`/ABS/PATH/...` and `REPLACE...` value. The project root must be your MicroPython
checkout containing `ports/minimal`, not this xhcc repository. On Windows, replace
absolute placeholders with forward-slash paths such as `D:/work/micropython` and
`D:/tools/make.exe`. `/ABS/PATH/...` is deliberately a conspicuous placeholder;
it can fail the absolute-path check on Windows or the missing-project check on
other hosts. An untouched template must fail preflight, not start a build.
JSON has no comments; keep explanations outside the configuration files.

`source_paths`, `source_directories` and `producer_inputs` are normalized POSIX
paths relative to `project_root`. `build` is one directory name relative to
`ports/minimal`. Firmware target names are relative to that port and must begin
with the same `build` value. All other configuration filesystem paths are
absolute. Keep reports and their sibling logs outside `project_root`, in an
existing directory, and separate from all declared inputs.

## Replace the input inventories

1. Establish your source revision and port changes first. The environment in the
   template records only the historically tested source identity
   `32984f052c5917cbf22d336a4316fa4b5cb2fe0b`, tag
   `v1.30.0-preview.319.g32984f052c` and `SOURCE_DATE_EPOCH=1795450454`.
   Retain them only for that actual source/profile; otherwise replace them with
   truthful values for your source. They are declared version-header inputs,
   not verification that a checkout matches a git commit or a release guarantee.
2. Generate and audit your complete source input list from your selected upstream
   GNU make producer/compile graph and dependency information. Include the port
   configuration, make includes, Python producers and their imports, headers and
   other required resources. The example list is only a syntax/bootstrap sample;
   do not rename it and assume the closure is complete. Each line is one
   project-relative path, with no quoting or shell expansion. Keep a final LF.
   Place the resulting list at the configured `source_input_list` path. Do not
   repeat its entries in `source_paths`: duplicates are rejected.
3. Replace `source_directories` with the relevant audited directory membership
   inventory. Each listed directory adds its immediate files and binds immediate
   member names; it is not recursive dependency discovery. Cover relevant nested
   source/include/script directories explicitly. Do not include live BUILD,
   `prepared` or `genhdr` state. `producer_inputs` must include
   `ports/minimal/Makefile`, belong to the copied source set and describe your
   actual producer inputs; the short template list is a starting point only.
4. **Replace the entire `packages` list** with the full required package
   distribution resources: descriptors, aliases, encoding/rule files, driver
   resources and headers, including transitive package/include dependencies.
   The historical tested profile declared 235 package files; that count is
   evidence for that distribution, not a universal required count. The two
   descriptors in the template illustrate paths in different package directories
   so their common parent is the package root. Two descriptors are insufficient.
   The consumer derives `/packages` from the common parent of the declared files'
   parent directories. Declaring only `arm/package.ini` would map the `arm`
   directory as the root and break package lookup. Audit the derived root and all
   resources beneath it; a directory is not accepted in place of a file record.
5. Replace `toolchain_inputs` with every relevant producer toolchain input,
   including the actual external GCC headers. Its one header example is not the
   full inventory. Set `module` to the fixed compatible xhccm WASI module and all
   three tool paths to real executables. `version` is a required substring of
   that executable's `--version` output; use appropriate actual version strings.
   The examples `GNU Make`, `Python` and `arm-none-eabi` illustrate that API.

Preparation hashes declared files and snapshots external identities. It does not
collect an exhaustive closure automatically. Keep readers/writers excluded while
preparing, consuming or updating the profile. Declare needed environment
overrides explicitly; inherited undeclared environment is outside the recorded
reproducibility contract. A Windows MSYS setup may need its own declared `PATH`
and `MSYS2_ARG_CONV_EXCL` values; do not copy another machine's environment.

The ordered `cflags` match the recorded Cortex-M4 soft-float minimal profile,
including `-DXHCC_MCU_ONLY=1`, `-DMICROPY_MIN_XHCC_STARTUP=1`, `-I../..` and
`-I$(BUILD)/prepared`. Keep the prepared include path. The tools fix CROSS=1,
MCU-only mode, disabled frozen modules/compression and no compiler plugin.
Changing flags, their order, inventories or environment requires a new
preparation; the consumer compares the exact configuration to the published
profile.

## Replace the link inventory and SHA-256 values

Replace `REPLACE_WITH_FULL_OBJECT_LIST.o` with the complete ordered object-target
list from the selected GNU build graph. The recorded minimal profile has **140**
compiled objects; one placeholder is intentionally not a runnable abbreviated
link graph. Update the BUILD prefix everywhere if you change `build`.

Replace the entire `runtime_objects` array with your real, compatible runtime
members and their actual lowercase SHA-256 values. The historical validation
used eight external GNU runtime members; the single example record is only the
record shape. An empty array does not supply the unresolved arithmetic/runtime
helpers needed by that validated profile. Retain accurate `producer`, `license`
and `provenance` information for each member. Metadata is retained, not verified
as corresponding-source compliance. The historical GNU objects had GPLv3/GCC
Runtime Library Exception provenance with corresponding-source compliance
unverified; the template does not grant distribution rights.

Use the actual `ports/minimal/stm32f405-xhcc.ld` from your configured port and
hash its actual bytes. The optional `Reset_Handler` entry matches the example
startup symbol; verify your startup symbol and linker script together. The ELF
and BIN targets must remain below BUILD. All-zero SHA-256 strings in the template
are **placeholders, never expected hashes of real inputs**. Replace them using a
streamed SHA-256 of each file. Missing inputs or wrong runtime/script hashes fail
before compilation; JSON syntax/schema shape alone cannot establish readiness.

## Commands after completing and auditing configuration

Run these from the xhcc repository root, using your copied, completed JSON files.
All `/ABS/PATH/...` arguments below also require replacement. Use an existing
external report directory.

For the first complete preparation, compile and internal ELF/BIN link:

```text
python tools/build_micropython_firmware.py --config /ABS/PATH/CONFIG/prepare.json --firmware-config /ABS/PATH/CONFIG/firmware.json --wasmtime /ABS/PATH/TOOLS/wasmtime --report /ABS/PATH/REPORTS/first.json --prepare
```

For host preflight **after successful preparation already exists**:

```text
python tools/build_micropython_firmware.py --config /ABS/PATH/CONFIG/prepare.json --firmware-config /ABS/PATH/CONFIG/firmware.json --wasmtime /ABS/PATH/TOOLS/wasmtime --report /ABS/PATH/REPORTS/check.json --check-only
```

`--check-only` requires `BUILD/prepared/resources.manifest` and its published
identity/profile. It does not prepare anything or check raw source inputs before
first preparation. Failure on an unprepared directory is expected. It writes an
external report but no build wrapper and launches no module. It cannot be
combined with `--prepare`.

For an unchanged incremental compile/link, use the first command without
`--prepare` and with another external report path. For graph inspection, add
`--dry-run` without `--prepare`; it launches the fixed module's make `-n` stages
and requires existing objects for the link stage. A dry-run does not establish
successful compilation, linking or runtime behavior.

The separate underlying APIs are
[prepare_micropython.py](../../tools/prepare_micropython.py)
(`--config`, `--report`) and
[run_prepared_micropython.py](../../tools/run_prepared_micropython.py)
(`--config`, `--wasmtime`, `--report`, plus explicit targets or `--targets-file`).
A targets file is a bounded UTF-8 LF list of port-relative target names with a
final newline. The unified firmware entry obtains those targets from
`object_targets`; do not pass `--targets-file` to that entry.

## Regression after configuring real inputs

[test_micropython_firmware.py](../../tools/test_micropython_firmware.py) runs the
unified entry twice, verifies the second invocation issues zero compile/link
commands, checks that all BUILD files retain bytes, sizes and mtimes, and
independently compares the ELF PT_LOAD flattening with BIN. For an existing
prepared BUILD:

```text
python tools/test_micropython_firmware.py --config /ABS/PATH/CONFIG/prepare.json --firmware-config /ABS/PATH/CONFIG/firmware.json --wasmtime /ABS/PATH/TOOLS/wasmtime --report /ABS/PATH/REPORTS/regression.json
```

Add `--prepare` only when the first invocation should explicitly run producers.
The second invocation always omits preparation. For a fresh-build assertion,
choose a new unused BUILD name yourself, update both configuration files to
match, and add `--prepare --expect-fresh --expect-objects 140` for the recorded
140-object profile. `--expect-fresh` requires the first invocation to compile
all declared objects and issue two link commands; `--expect-objects 140` also
checks the declared object count. These flags are inappropriate for an already
built directory. The tool does not delete existing artifacts. Without these
flags, a successful incremental regression does not establish a fresh build.
The report's `fresh_requested` and `fresh_build_verified` fields distinguish
those cases.

The external report has sibling `.initial.json` and `.repeat.json` child
reports. This regression does not perform emulator or hardware probes.

These templates stop at a documented bootstrap. A complete, audited generated
configuration and real run of that configuration are still required for a new
workspace. Existing recorded builds do not validate your replacements, a
complete upstream dependency closure, all MicroPython ports or every hardware
configuration. The confirmed project board results remain recorded separately in
[board validation results](../../docs/board-validation-results.en.md).
