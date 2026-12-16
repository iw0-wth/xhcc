# Board validation results and memory records

[简体中文](board-validation-results.md)

This page records the project's board results as of **16 December 2026**. The maintainer personally ran and confirmed the completed MicroPython build and the measurements below. These are the current project results, superseding earlier statements that MCU compilation was only a goal or that board-side MPY validation, compilation and linking were incomplete. Earlier failures and host experiments remain historical records.

## Completed board functionality

- **MicroPython (MPY) has successfully completed resource validation, C compilation and internal linking on a board, producing ELF/BIN output.** Building a large project on an MCU is an implemented and successfully exercised capability.
- BK7258 running NuttX 13.1.1 / WAMR previously completed a multi-source demo through resource validation, actual compilation, internal linking and artifact verification.
- EC600U also completed a three-source demo with ELF/BIN linking, WASI exit code 0 and memory restored to its pre-run level after cleanup.
- MPY's Python generation steps currently run on the host using the original project scripts; the necessary prepared files are then deployed to SD. XHCC performs the C compilation and linking on the board. Host preparation does not negate the completed board build. Embedding a MicroPython core for internal make to invoke on relatively simple build scripts remains a future direction; a Python interpreter is not currently embedded.

Supported project configurations do not imply arbitrary ISA, ABI or upstream-configuration coverage. Language, object-format and argument contracts still apply.

## EC600U MPY build duration

MPY completed through multiple interrupted and resumed runs. The maintainer reports an **approximate accumulated duration of 2–3 days**. This is not a precisely timed uninterrupted run, a per-stage measurement or a fixed performance benchmark. SPI SD-read stability and filesystem/OS access failures interrupted earlier long tasks; resumed builds retained completed work.

## Measurement scenarios and versions

Standard WAMR operation is broadly in the **8–9 MiB range**, subject to board, linear-memory version, allocator and accounting scope. The older BK7258 snapshot used 9.29 MiB of PSRAM, so the broad range is not a strict upper bound.

| Board and scenario | Compiler linear-memory version | Runtime and accounting scope | Result |
| --- | --- | --- | --- |
| BK7258, classic-interpreter snapshot | **Older 8 MiB version** | Standard WAMR classic; includes system/runtime overhead | PSRAM used **9,740,240 B, approximately 9.29 MiB**; combined SRAM + PSRAM heap used approximately **9.51 MiB** in the same snapshot |
| BK7258, adapted fast-interpreter reference test | **Older 8 MiB version** | Adapted fast WAMR with SHA optimizations; **not standard WAMR** | Approximately **11 MB**; an approximate original record, not a measurement of the newer 7 MiB version |
| EC600U, three-source demo | **7 MiB version** | Separate 14 MiB PSRAM data heap; stage samples | Approximately **8.54 MiB used, 5.46 MiB free** after compilation/linking and before cleanup |
| EC600U, `--help` | **7 MiB version** | Ordinary unified USER heap; allocator high-water mark | `maxused` **9,200,400 B, approximately 8.77 MiB**; separate from the demo test |

The adapted fast-interpreter result is a brief tradeoff reference: optimizing WAMR, accelerating execution or optimizing SHA may increase memory use. Its approximately 11 MB must not be presented as standard WAMR overhead or attributed to the 7 MiB compiler version.

## EC600U: compiling three C sources with the 7 MiB version

The test successfully executed **five compilation/linking commands**, produced ELF/BIN and returned WASI exit code **0**. Firmware used RAM-loaded operation: **2 MiB of PSRAM was reserved for code loading**, leaving a **separate 14 MiB data heap**. The table measures that data heap, excluding the code-loading area.

| Stage | Data heap used | Data heap free |
| --- | ---: | ---: |
| Before execution | 368 B | 14,679,696 B |
| After Wasm module loading | 1,309,216 B (approximately 1.25 MiB) | Approximately 12.75 MiB |
| After instantiation | 8,689,872 B (approximately 8.29 MiB) | Approximately 5.71 MiB |
| Compilation/linking complete, before cleanup | 8,953,656 B (approximately 8.54 MiB) | Approximately 5.46 MiB |
| After cleanup | 368 B | 14,679,696 B |

There were **7,917 allocations**, **7,917 frees** and **zero allocation failures**. Used and free memory returned exactly to the pre-run values.

**These are stage samples, not the full-run peak or an MPY build peak.** They record successful real compilation/linking and cleanup recovery.

## EC600U: separate `--help` high-water test with the 7 MiB version

This test ran the same compiler's `--help` using the ordinary unified USER heap. It is separate from the three-source build.

| Metric | Result |
| --- | ---: |
| Total Umem | 14,732,604 B |
| Allocator high-water mark `maxused` | 9,200,400 B (approximately 8.77 MiB) |
| Used after returning to NSH | 23,020 B |
| Free after returning to NSH | 14,709,584 B |
| Comparison with pre-run state | Used/free unchanged; memory restored |

This high-water mark applies only to the `--help` scenario. It must not be combined with the separate PSRAM stage samples into one curve or labelled as the demo/MPY compilation peak.

## Accounting rules

- One MiB is 1,048,576 bytes. Exact byte counts and supplied approximate values are preserved. The approximately 11 MB fast-runtime observation has no exact byte count and is not converted with false precision.
- The 7 MiB and 8 MiB figures describe Wasm linear-memory configurations. System/runtime structures, WASI, task stacks, module storage and filesystem memory may reside outside them. Do not add linear memory again to a measured total that already includes it.
- Stage samples, allocator high-water marks and combined system-heap usage are different metrics tied to their own scenarios.
- Both BK7258 classic/fast records use the older 8 MiB version; both EC600U records use the 7 MiB version.
- This page records completed board builds and specified memory measurements without relabelling historical host experiments as board execution or altering original failure records.
