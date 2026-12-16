# xhccm make subset

`xhccm` is the compiler driver with an in-process C99 make subset:

```
xhccm make [TOOL] [-f file] [-C dir] [--resource-manifest FILE] [-n/-B/-s/-k] [NAME=VALUE] [targets]
xhccm arm-none-eabi-gcc -c source.c -o source.o
```

Unified `XHCC_PROGRESS=1` enables allocation-free stderr progress across make, resource validation, compilation and linking. Resource validation prints a file before hashing every 16th record (also the first), plus byte-read updates every 1 MiB for large files. `XHCC_PROGRESS_EVERY=1` shows every resource/object; `XHCC_PROGRESS_INTERVAL=65536` requests 64 KiB read updates (the minimum). Link messages identify scan/resolve/layout/relocate/write phases and current objects; large relocation sections update every 4096 records. Compiler messages identify actual preprocessing/parse/sema/IR/optimization/emission/assembly/object phases. A phase `end` means the operation returned, not that the entire compile succeeded; exit codes and the make overall event remain authoritative. Output is flushed before potentially slow file work, and logs contain escaped paths rather than source contents. No percentage, wall-clock ETA or heartbeat during a blocked OS call is promised.

`XHCC_MAKE_PROGRESS` and `XHCC_RESOURCE_PROGRESS` remain independently configurable and take precedence when explicitly present, including an explicit zero that disables that component. For example, WAMR accepts `iwasm --env=XHCC_PROGRESS=1 ... module.wasm ...`, while Wasmtime accepts `wasmtime run --env XHCC_PROGRESS=1 ... module.wasm ...`; runtime options must precede the module. The default without progress settings remains quiet. Progress performs additional serial output, so lower reporting frequency can help slow terminals.

Optional `XHCC_MAKE_PROGRESS=1` emits stderr command begin/end events and a final `overall code=...` with started, succeeded, failed, ignored-failure and planned counts. It is disabled by default and does not change exit codes. Events include the logical target and available input/output paths, never source contents. Builtins, generic compiler tools and explicit linker ELF/BIN events are distinguished; a compiler alias is conservatively labelled `phase=tool`. Dry-run recipes are `planned` and do not count as started or succeeded. No wall-clock timing claim is made by these events; the serial collector may add timestamps. Resource failures can therefore finish with zero commands started even when a background NSH prompt returned earlier.

The first form runs make; all other invocations call `xh_driver_main` directly. An optional [resource manifest](prepared-project-resources.md) validates declared input/output bytes and directory membership before parsing. Only verified output targets become satisfied leaves; no generators execute through this option. The host tool fingerprints already prepared files, while project-specific producer/profile closure remains the caller's responsibility.
For normal XHCC compilation, dependency text is prepared in a closed temporary spool after preprocessing and published only when that compilation succeeds. Syntax/sema/codegen/object-write failures discard the new spool, so an early `.P` does not block a no-replace retry. Existing outputs are never removed by this cleanup. `-M/-MM` still publish at preprocessing completion; dependency stdout cannot roll back. Object and dependency publication are **not an atomic pair**: if the object succeeds but dependency publication fails, compilation reports an incomplete state and preserves the object for explicit recovery. A standalone frontend API certifies only its frontend stage; an enclosing compile/IR-output scope defers publication through its complete operation. This is not persistent resume receipts or a content-addressed object cache. Current board kit rules must separately load their generated dependency files before header edits can drive precise rebuilding, and changed protected inputs still require an explicitly resealed resource manifest and safe output generation under no-replace.

An opt-in compiler building block is now available: `--build-receipt FILE --receipt-contract HEX` for one modern `-c` TU with `-MD/-MMD` and explicit non-stdout `-MF`. After both object and dependency publication succeed, it writes an immutable `XHRECEIPT1` receipt with actual source/all preprocessor-header/object/dependency SHA256 values (including system headers omitted from an MMD file). Receipt publication failure reports `incomplete build`, preserves existing files and does not certify the new outputs. The supplied lowercase 64-hex contract is a trusted build-plan responsibility: it must bind exact compiler/toolchain, target ABI, packages/engines and effective flags; the compiler does not infer cross-version compatibility. The bounded C receipt verifier reads and validates all content, ignores mtime, rejects incomplete/malformed receipts and returns old-object references only after success. No CLI example should encourage users to invent an arbitrary compatibility token.

Make now accepts explicit `--reuse-receipts PLAN` together with `--resource-manifest FILE`. The trusted caller includes the plan itself among that manifest's input records. Plan grammar is `XHREUSE1\n`, then `new-logical-target<TAB>expected-per-TU-contract<TAB>old-receipt-path\n`, up to 512 entries and 256 KiB. The current make integration accepts UTF-8 POSIX paths up to 511 bytes without whitespace or make/argv quoting metacharacters; this also applies to resolved object/dependency paths. Absolute paths remain subject to the existing preopen capability.

After the ordinary full resource gate and Makefile parsing, make validates the entire plan, rejects duplicate/phony/resource-output conflicts and any already-existing planned new target, then serially verifies receipts. Valid entries become satisfied logical nodes whose resolved paths reference the actual old objects; they do not copy objects. Missing, stale, incompatible or damaged receipts are cache misses and compile into unused new-generation paths. Link recipes must use resolved automatic prerequisites (`$^`, or a suitable filter); literal object arguments are not rewritten. Final ELF/BIN targets must also be unused new-generation names: even when every object is reused, the caller's graph must produce both new final links. `-B/--always-make` conflicts with this mode and is rejected; omit the reuse plan to force a fresh build.

The caller, not make, binds the per-TU contract to source identity, exact module/toolchain, ABI, packages/engine resources and effective codegen flags. Do not use the whole project manifest hash as every TU key: changing an unrelated header would invalidate everything. Changing protected inputs still requires an explicitly resealed current resource manifest; a receipt never replaces the resource gate. Receipt verification adds at most one serial 256 KiB core budget alongside live make/resource state, and rereads content, so reuse is not free of SD I/O. Existing board kit Makefiles do not automatically gain receipts or generation plans: their generator must emit the compiler receipt options, plan and new link targets. This new mechanism is not TU-internal checkpoints, cross-module compatibility inference, authentication or atomic object/dependency/receipt publication.

The optional leading TOOL is recognized through package discovery, including
package-provided names. It supplies the default `CC` (otherwise
`arm-none-eabi-gcc`). A makefile assignment to
`CC` can replace that default; a command-line `CC=...` overrides makefile
assignments. A compiler name written explicitly in a recipe selects that named
compiler, regardless of the default TOOL or `CC`. Package discovery uses
`XHCC_PACKAGE_ROOT` or `packages`; after `-C`, recipes must supply a suitable
`--package-root` or an absolute `XHCC_PACKAGE_ROOT`. TOOL recognition happens
before `-C`.

```
CC ?= arm-none-eabi-gcc
CFLAGS = -O2
.PHONY: all clean
all: one.o two.o
%.o: %.c
	$(CC) $(CFLAGS) -c "$<" -o "$@"
clean:
	rm -f one.o two.o
```

Supported syntax and behavior:

- Recursive `=`, immediate `:=`, conditional `?=`, and append `+=` variables.
  `$(NAME)`, `${NAME}`, and single-character variables expand; `$$` yields a
  literal dollar. Command assignments have priority over ordinary file assignments.
  `override NAME =`, `:=`, `+=`, and `?=` mark assignments with `override` origin
  and priority above command arguments. Conditional `?=` still preserves any
  existing definition. Ordinary `undefine NAME` removes file/default definitions
  but preserves command-line/override definitions; `override undefine NAME`
  removes those too. Undefine expands its one variable name and rejects extra
  names. Later ordinary assignments cannot replace an override definition.
  `value NAME` returns a variable's stored text without expanding it; `flavor NAME`
  reports `undefined`, `recursive`, or `simple`. Their name arguments expand,
  while a raw stored `$(error ...)` remains unevaluated when returned by value.
- One explicit target can define local variables using `target: NAME = value`,
  `:=`, `+=`, or `?=`, optionally `target: override NAME = value`. The local
  bindings apply during that target and inherit into its prerequisites; global
  values are restored afterwards. Command-line/override values retain priority
  unless a local override is specified. `?=` preserves a definition already
  visible in the inherited context. Immediate local `:=` expands when the
  makefile is read using the then-current global context; other bindings resolve
  when the target is entered, in declaration order. A shared prerequisite uses
  its first traversal's context, as it is built once. Variable-only declarations
  do not choose a default goal and cannot carry recipes. Multiple-target
  variable declarations remain unsupported.
  Pattern-specific forms such as `%.o: CFLAGS += -O1` and `src/%.o: CC = tool`
  use the same bindings and precedence. Matching patterns are applied from
  longest stem to shortest stem, with declaration order for equal stem lengths;
  explicit target bindings then apply. Patterns override ordinary inherited
  parent values, while command-line and override protections still apply.
  At most 128 variable patterns may match one target; multiple `%` characters
  in a variable pattern are rejected. Scope storage shares the make budget.
  GNU make 4.4.1 comparison confirms that `rv/unit.o` applies `%.o`, `rv/%.o`,
  then `%unit.o`: their stems have lengths 7, 4, and 3 respectively. Explicit
  target bindings apply after these, and ordinary inherited parent bindings
  are replaced by matching patterns. The integration tests exercise both
  directory-selected compiler architectures and restoration outside that scope.
- `define NAME` / `endef` store bounded multiline recursive variables. Define names expand immediately; bodies preserve tabs, blank lines, comments and literal text, with GNU-style define continuation folding and one final newline removed. Bare nested `define` directives balance closing `endef`; `override define` inside a body remains literal text. Inactive conditional bodies are consumed without evaluating them. `=`, `:=`, `+=`, `?=` and top-level `override define` use the existing variable priority rules; simple define bodies evaluate at definition time even when a command variable prevents assignment. Other operators, missing/stray terminators and excessive nesting diagnose.
- `call` invokes user-defined variables with at most 64 positional arguments. The name and arguments expand once before bindings are installed; argument spaces and empty comma fields are retained. `$(0)` is the function name; positional bindings have automatic origin and are restored on success or failure. A nested call masks inherited positions through the outer call's highest argument count; otherwise unbound global numeric variables remain visible. Calls to builtin function names are explicitly unsupported. Macro recursion shares the expansion-call-depth and make memory limits.
- Multiline recipe expansion dispatches each resulting command separately, preserving outer quiet/ignore prefixes and each line's own prefixes. Expansion occurs once; embedded literal dollars are not rescanned. Comment lines do not execute tools. Recursive recipe `+`, shell operators, pipes and redirection remain unsupported rather than being ignored. This supports actual multi-command C compilation macros without spawning a shell.
- Nested references and text functions `strip`, `addprefix`, `addsuffix`,
  `notdir`, `basename`, `subst`, `filter`, `filter-out`, `sort`, and `patsubst`.
  Function arguments can contain nested variable references/functions. `filter`
  and `filter-out` accept whitespace-separated patterns with one `%`; `patsubst`
  replaces matching words using the first `%` as the stem placeholder. `sort`
  uses deterministic byte ordering and removes duplicates. Substitution references
  `$(VAR:%.c=%.o)` and `$(VAR:.c=.o)` support pattern and word-suffix replacement.
  Text functions split words on whitespace; they do not interpret path quotes.
  `dir` returns each word's directory including `/`, or `./` without a slash;
  `suffix` returns its final dot suffix (excluding directory components).
  `word n,text` selects a one-based word or empty text when out of range, and
  `words text` counts words. A zero, negative, malformed or overflowing word index
  fails. Paths use `/`; these functions share the normal text and word limits.
  `lastword text` selects the final word or empty text; `abspath paths` performs
  lexical absolute-path normalization against the process cwd, collapsing `.`
  and `..` without requiring paths to exist. WASI uses guest `/` paths and no
  host-only path API. `info text` prints expanded text to stdout and yields empty
  text. `realpath` remains unsupported. Unknown functions and malformed references fail.
- `if condition,then[,else]` expands the condition, trims surrounding whitespace,
  and expands only the selected branch. Missing else yields empty text; errors
  or warnings in an unselected branch are not evaluated.
  `foreach variable,list,text` expands the name and word list, then expands text
  once per list word with a temporary simple variable. The local binding overrides
  file/command-line values during the loop, reports origin `automatic`, and is
  restored on exit (including failure). Nested loops are supported within the
  ordinary expansion-call-depth, 8192-word, 262144-byte and shared memory limits.
  `findstring find,in` returns the searched substring if present, otherwise empty.
  `join list1,list2` concatenates corresponding words, preserving unmatched words
  from the longer list. Both lists use normal whitespace splitting.
- `wildcard` enumerates existing paths with `*` and `?` in the final path
  component. Directory components must be literal; bracket classes, backslashes,
  and whitespace in discovered paths are rejected. Unmatched patterns contribute
  no words. Results from all patterns are byte-sorted and deduplicated, capped
  at 8192 paths and the shared text/memory limits. Hidden names require a pattern starting with
  `.`; `.` and `..` are omitted. This function reads directories through WASI/POSIX
  `opendir`/`readdir`; recipe arguments and ordinary prerequisites are not globbed.
- `origin NAME` returns `undefined`, `default`, `file`, `command line`, `override`, or
  `automatic` for the supported automatic variables during a recipe. Built-in
  `CC` and the TOOL default have origin `default`; file assignment changes it
  to `file`, while ignored `?=` and overridden file assignments preserve origin.
  Environment import and export directives remain unsupported.
- `error text` expands its message and stops with an error. `warning text`
  emits an expanded diagnostic and returns empty text. These work in recursive
  expansion, recipes, or as standalone `$(error ...)`/`$(warning ...)` lines;
  an inactive conditional branch does not evaluate them.
- `ifeq (left,right)`, `ifneq (left,right)`, `ifdef NAME`, `ifndef NAME`, `else`,
  and `endif`, up to eight nested blocks per file. Comparisons expand both sides;
  `ifdef` tests whether the named variable has a nonempty raw value. Inactive
  branches skip assignments, includes, rules, and recipes. Only parenthesized
  comparisons and two single/double-quoted arguments are supported, along with
  `else ifeq`/`else ifneq` chains. Only the first matching branch executes;
  comparisons in already-excluded branches are not expanded. A plain final else
  cannot be followed by another branch. Each included file balances its own conditions.
- Backslash/newline continuations, blank lines, `#` comments outside recipes,
  `include`, `-include`, and `sinclude`. Includes are only read; missing optional
  includes are ignored. Include paths follow the current working directory.
  `MAKEFILE_LIST` appends each main/included filename immediately after it is
  successfully opened and before its contents are parsed; missing optional
  includes contribute nothing. Immediate `:=` can snapshot this reading order.
- Target names may begin with variable references, for example
  `$(BUILD)/stamp: source | directory`. Rule separators are found outside nested
  make references, then target and prerequisite expressions expand once while
  reading the rule. Recipe expansion stays deferred until execution. Standalone
  diagnostic expressions can expand to empty; `eval` remains unsupported.
- Explicit rules with whitespace-separated prerequisites, `.PHONY`,
  one-percent pattern targets/prerequisites, `.c.o` suffix recipes, and a built-in
  `.c` to `.o` compilation recipe using `CC`, `CPPFLAGS`, and `CFLAGS`.
  Prerequisites after `|` are order-only: they are built and failures propagate,
  but their mtime/rebuilding does not trigger the target recipe. They are omitted
  from `$^`, `$<`, and `$?`; `$|` lists deduplicated order-only prerequisites.
  Repeated explicit declarations merge and deduplicate prerequisites, with a
  normal prerequisite taking precedence over an order-only occurrence. At most
  one declaration may supply recipes; a second nonempty recipe block fails.
  Multiple explicit targets on a line (for example `one.o two.o: shared.c`)
  receive the same prerequisites and recipe text. Each target independently
  checks timestamps and executes the recipe using its own automatic variables
  and target-specific bindings. These are independent targets, not grouped
  outputs: deleting one target rebuilds only that target. Repeated names in a
  declaration are deduplicated. Multiple pattern targets and multi-target
  variable declarations are rejected. Included `.d` prerequisites combine with
  a matching pattern recipe. Empty explicit dummy rules support `-MP` output.
  Includes accept multiple filenames, with missing files ignored for optional
  includes. Includes are read only; make does not regenerate or reread them.
- Tab-prefixed recipe lines; automatic `$@`, `$<`, `$^` (deduplicated), and `$*`. Suffix/pattern substitution references also read automatic values, including `$(@:.o=.d)` and `$(^:%.o=%.d)`. Automatic paths are copied without rescanning literal dollars; inside a recipe they take priority over ordinary variables with the same single-character name.
  `$?` lists deduplicated normal prerequisites that are newer than the target
  or were rebuilt during traversal, and lists all normal prerequisites when
  the target is missing. This includes coarse-timestamp rebuild propagation.
  `$|` lists order-only prerequisites once. Additional temporary list storage
  is allocated according to the actual dependency text length, shares the selected make request-memory
  budget, and is freed with the traversal frame. `$+` preserves repeated normal
  prerequisite occurrences and excludes order-only prerequisites. A separate
  canonical quoted list retains raw order using actual-length budgeted storage.
  For repeated explicit declarations, prerequisites on the recipe declaration
  come first, followed by the other declarations in order (GNU make behavior).
  A selected implicit pattern source precedes explicit supplemental dependencies.
  `$^` deduplicates this ordering; graph node caching avoids repeated builds.
  `$*` is the pattern/suffix stem and is empty for ordinary explicit rules.
  `$(@D)`, `$(@F)`, `$(<D)` and `$(<F)` select the directory or filename of
  target/first normal prerequisite. Automatic directories omit the final `/`
  and return `.` when there is no directory component.
- Dependency traversal, missing-file errors, cycle detection, mtime-based
  rebuilding, and propagation of recipe/dependency failures. Successful rebuilt
  prerequisites trigger their parents even on coarse timestamp filesystems.
- An empty `.DELETE_ON_ERROR:` declaration enables cleanup after an executed,
  unignored recipe command fails. Only that target is considered: a newly
  created or mtime-changed regular file is removed, with a diagnostic. Existing
  unchanged files and directories remain. `.PRECIOUS: names patterns...` exempts
  exact targets or single-`%` patterns. These special declarations cannot carry
  recipes, and `.DELETE_ON_ERROR` cannot carry prerequisites. Ignored failures,
  dry runs, and expansion/tokenization errors do not trigger cleanup.
  WASI/POSIX uses `lstat` to retain symlinks; WASI/Linux compares nanoseconds as
  well as seconds, while other ports use their available second-resolution
  timestamp. A changed file with a restored identical timestamp is retained.
  Cleanup does not remove prerequisites, and deletion failures are reported while
  the build remains failed. No automatic intermediate cleanup is implemented.
- `-n` prints without executing, `-B` rebuilds, `-s` suppresses recipe echo, `-k`
  continues independent prerequisites/targets. Recipe prefixes `@` and `-`
  suppress echo and ignore an executed command's failure respectively.
  `-j1` and `-j 1` select the existing serial execution; other job counts and bare
  `-j` fail explicitly. `.DEFAULT_GOAL` selects one expanded default target when
  no target argument was given; command-line target arguments take precedence.
  Long aliases are `--always-make`, `--dry-run`, `--silent`, `--keep-going`,
  `--file NAME`/`--file=NAME`, and `--directory DIR`/`--directory=DIR`.
- Recipe tokenization supports single/double quotes, quoted portions inside an
  argument, backslash escaping, and spaces in paths. Quote paths in rules too.
  This is a deterministic token parser, not an operating-system shell.

Compiler commands call `xh_driver_main` in the same process; package discovery
validates command names. A literal `xhlinker` recipe command (including
`$(LD)` expanding to `xhlinker`) calls the shared `xh_linker_main` CLI in process.
For example, `LD = xhlinker` with recipe
`$(LD) --target=riscv32 --package-root ../packages -e entry -o "$@" $^`
links prerequisite objects using the same bounded ELF linker as the standalone
command. `--package-root` identifies the package root, not a target subdirectory;
absolute guest paths such as `/packages` continue working after `-C`.
Compiler-command linking continues through the compiler driver. Link failures
propagate through the normal make recipe failure/cleanup handling. Linker target,
format and relocation support is determined by the shared linker CLI.
No shell, `system`, `popen`, or subprocess is used.
Unknown commands fail. The built-in commands are `echo [words...]`,
`mkdir -p paths...`, `rm -f files...`, and `cp source destination`. They perform
literal file operations without globbing or environment expansion. Shell
operators (`;`, `&`, `|`, `<`, `>`, backticks) are explicitly rejected, including
inside quotes. Literal dollars can be printed with `$$`; command substitution
is unsupported. An ignored command failure is reported, not silently swallowed.

This does **not** implement full GNU make: functions beyond the listed text functions and user-macro `call`,
conditionals beyond the listed forms, multiple-target variable declarations,
export/environment variable import, grouped targets (`&:`), multiple pattern
targets, double-colon/static pattern rules, inline recipes,
secondary expansion, implicit wildcard expansion outside the function,
parallel jobs, recursive make, shell
scripts, and arbitrary external linker commands are outside this subset. Unsupported statements fail.
Pattern rules select the first declared matching recipe whose prerequisites are available as existing local/search-path files, phony nodes or a finite exact explicit-rule graph. Unavailable candidates are skipped without executing them. This is not GNU's complete chained implicit-rule search/backtracking; duplicate pattern rules remain separate candidates.

`vpath PATTERN DIRECTORIES` appends an ordered selective search entry; `vpath PATTERN` clears matching entries and bare `vpath` clears all selective entries, independently of global `VPATH`. Directories use colon or whitespace separators. Local files take priority, then matching selective entries, then global VPATH. Selective directories expand immediately; global VPATH is expanded once after parsing in the global variable context and stored separately from later recipe variable contexts. Simple-variable literal dollars are preserved. Quoted/escaped search directories and nonempty GPATH are rejected in this subset; direct prerequisite paths with spaces remain supported. Target/pattern-specific VPATH or GPATH assignments are explicitly unsupported.

Node identity remains the logical target name. Resolved dependency paths feed timestamps, compiler arguments and automatic lists. A target found through search retains its found path while up to date; an actual recipe rebuild drops that path and writes the logical local target. Phony targets bypass file search. This does not provide canonical-file alias merging between distinct logical node names. Search and candidate temporaries share the make request-memory budget and are reclaimed after use.

Make state uses dynamically allocated, tracked storage: general builds allow 2 MiB requested memory, compact 64 KiB and large 4 MiB (`XH_MAKE_MEMORY`). Persistent graph allocations and temporary text, word vectors and traversal frames share this budget. Temporaries are tagged and reclaimed at their expansion/traversal scope; this does not free persistent variables or rules inserted during that scope. Buffer growth and argument vectors are dynamic, not enlarged recursive stack arrays.

Expanded values are limited to 262144 bytes (NUL is additional), word lists to 8192 entries, expansion call depth to 32, includes to eight levels, and dependency traversal to 32 levels. Depth measures implementation expansion calls, not a promise of 32 arbitrarily nested GNU functions. Limits and request-memory failures diagnose rather than truncate; the memory cap can reject an operation before a per-value/count cap. Paths retain a 2048-byte bound and at most 128 matching variable patterns are applied to one target. All make allocations are freed on exit and the entry restores its original current directory. Compiler static storage and temporary heaps coexist with make state inside the same application memory; the driver manages their lifetimes separately.

The real minimal MicroPython Makefile parses its 140-object, 5132-byte dependency declaration, and its compile plans have been compared with the GNU object/source set. With necessary Python resources prepared on the host and verified through the implemented [resource gate](prepared-project-resources.md), xhccm has actually compiled all 140 objects and performed both 148-input internal ELF/BIN links. On 2026-12-16 the user confirmed successful MPY resource validation, C compilation and internal ELF/BIN linking on physical hardware; see [board results](board-validation-results.en.md). The original pipe-based qstr producer remains a host-preparation responsibility: xhccm rejects shell operators and does not execute arbitrary Python recipes. Dry-run prints planned commands without executing them and remains separate from actual build acceptance.

Run `tests/test_make.py` after building `xhccm.wasm`. It defaults to Wasmtime and
`build/wasm/xhccm.wasm`; `XHCCM_COMMAND` accepts a JSON command array for
another built artifact. The tests execute two actual C compilations in one make
invocation, inspect ELF headers, verify incremental/forced rebuilds and variable
priority, test explicit compiler selection and quoted paths, and reject errors,
cycles, and unsupported shell commands. The test does not build the compiler.
