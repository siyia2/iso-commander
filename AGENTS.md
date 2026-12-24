# AGENTS.md

Instructions for AI coding agents and automated contributors working on ISO Commander (`isocmd`). Apply these rules throughout the repository.

## Project scope

- ISO Commander is a terminal-first Linux application written in C++23, with named modules, an interactive interface and a scriptable CLI.
- The project is feature-complete and in maintenance mode. Prioritize correctness, reliability, compatibility, security, and measurable performance improvements.
- Keep changes small and confined to the requested scope. Do not introduce features, dependencies, broad refactors, unrelated formatting changes or speculative abstractions without maintainer approval.
- Preserve existing user-visible behavior unless the task explicitly changes it. Architectural decisions, feature scope and releases remain under the maintainer's direction.
- Do not modify version identifiers, packaging checksums or release metadata unless requested.

## Maintainer-controlled files

- Do not modify the repository-root `README.md` or `src/ui/info/help.cpp` unless explicitly requested by the maintainer.
- This restriction applies to all changes, including documentation synchronization, formatting, corrections and refactoring.
- If a change makes either file inaccurate or outdated, report the required updates to the maintainer instead of editing the file.
- Other documentation files remain subject to the normal documentation maintenance rules.

## Read before editing

- [ARCHITECTURE.md](ARCHITECTURE.md): component boundaries, execution flows and invariants.
- [tests/README.md](tests/README.md): test commands, coverage and safety restrictions.
- [README.md](README.md): supported functionality, dependencies and attribution.
- [man/isocmd.1](man/isocmd.1) and [man/isocmd.conf.5](man/isocmd.conf.5): CLI and configuration contracts.
- [Native editor guide](src/input/lineEditor/README.md): required when changing input, completion, history or prompt rendering.

Inspect the actual implementation and relevant callers before editing. Documentation is a guide, not a substitute for source inspection.

## Architecture and coding conventions

- Keep module interfaces in `modules/isocmd/` and implementations in `src/`, following existing responsibility-based paths and naming.
- Use `import std;` and explicit imports of the project modules providing the required declarations. Keep the module graph acyclic; avoid compatibility re-exports, umbrella modules and unnecessary exports.
- Export declarations from their owning interface. Begin each implementation unit with `module isocmd.…;` after any global module fragment. Import other modules explicitly. Prefer `isocmd.platform.posix` for Linux/POSIX APIs; keep specialized library headers in the relevant implementation.
- Preserve the hybrid unity build and separate compilation support (`UNITY=0`). Avoid relying on declarations made available only by unity grouping.
- Keep CLI and interactive orchestration distinct, reusing shared operation backends, batch execution and structured result counters. Do not force USB execution into the synchronous batch abstraction.
- Keep subsystem state with its current owner. Preserve `ImageCacheStore`, `RefreshState`, existing mutex ownership and thread-affinity contracts. Do not introduce new mutable globals without a demonstrated need.
- Limit functions and constructors to at most 9 parameters, including tests. Group cohesive inputs into named types or split independent responsibilities; do not hide unrelated parameters in generic bundles.
- Keep cyclomatic complexity (CCN) at 15 or lower per function, including tests. Split complex functions into focused helpers without changing behavior or weakening validation. Do not suppress complexity warnings to bypass this limit.
- Follow local naming, indentation, ownership and error-handling conventions. Prefer RAII, explicit ownership and narrow interfaces. Avoid unnecessary copies, allocations and filesystem traversal in hot paths.
- Preserve the native editor and native converter implementations. Do not introduce Readline, converter subprocesses or additional runtime dependencies as shortcuts.

## C and C++ formatting

- Use compact 1TBS (One True Brace Style) throughout production sources, module interfaces, headers and tests. Attach opening braces to function, method, constructor, destructor, namespace, class, struct, enum, lambda, export and control-statement headers. Keep standalone scope blocks on their own line.
- Use `} else {` and `} catch (...) {`. Use braces for new or modified single-statement control bodies; do not mechanically rewrite existing unbraced statements if their scope or behavior is uncertain.
- Use hard tabs for indentation; preserve intentional continuation indentation and horizontal alignment. Keep existing naming conventions.
- Do not pad block bodies with blank lines immediately after the opening brace or before the closing brace. Separate logical statement groups and adjacent definitions with a blank line. Keep short inline definitions compact where readable.
- Preserve comments, string literals, preprocessor directives, macro continuations and behavior. Apply these rules to new and modified code without unrelated formatting churn.

```cpp
bool validateDevice(const Device& device) {
	if (!device.available) {
		return false;
	}

	return true;
}
```

## Behavioral and safety contracts

### Shared operations and persistence

- Trace both interactive and CLI callers of any shared backend. Preserve CLI syntax, exit status, `--silent`, `--verify`, existing error codes, verbose formatting and summary semantics.
- Keep success, failure, skip and cancellation distinct. A skipped item is not a success; a cancellation request does not prove that an operation observed it or finished cleanup.
- Preserve path-based selections across filtering, sorting and refresh. Never silently change the target of an already staged operation.
- Preserve database locking, atomic replacement and batched imports of successful outputs and existing regular ISO destinations from conversion skips and copy/move conflicts, including partial batches. Preserve conflict reporting and overwrite protection; do not import paths from cancelled tasks, other failures or incomplete outputs.
- Preserve FolderPath history semantics: ImportISO and Convert2ISO save searched paths; copy/move prompts recall paths without persisting edits.
- Keep automatic destination directory creation, filesystem permission behavior, conflict handling and same-device move semantics. Use filesystem paths rather than manual string concatenation.

### Concurrency and terminal behavior

- Preserve configured worker limits and existing scheduling policies. Declare `WorkerGroup<Result>` after the objects its workers borrow so those objects remain alive until the group finishes. Snapshot final counters after workers finish.
- Ordinary operations use `GlobalState::g_operationCancelled` and `observeCancellation()`. USB batches use the latched stop source in `WriteSync` and per-row stop tokens.
- USB cancellation may return to the UI before workers finish. Preserve shared ownership and drain management; never capture short-lived references in asynchronous tasks that can outlive their caller. Active progress rows must not move.
- Restore descriptors, mounts, buffers, threads, signal handlers, keybindings and terminal attributes on all relevant exit paths.
- Keep editor hooks and bindings confined to the UI thread; preserve the distinction between an empty submission and EOF. Maintain UTF-8 editing, completion and history behavior.
- Preserve nesting-aware `SyncOutput` scopes, construct buffered frames before opening a scope, overwrite progress rows before clearing stale tails, and never hold a synchronized frame while waiting for input. Avoid redundant redraws and preserve fallback behavior on terminals without synchronized output support.

### USB writing and conversion

- Treat destructive operations as safety-critical. Preserve device identity, target validation, mounted-device checks, capacity checks and confirmation requirements. Never bypass these checks for convenience.
- Preserve the raw and Windows write paths, partition layouts, file routing, buffered/direct I/O semantics, alignment, short-transfer recovery, exact logical sizes and flush/verification ordering unless the task specifically requires changes.
- Use native libmount/libblkid APIs consistently. Check relevant return values; signature wiping requires a writable descriptor, and a failed probe or wipe must not be reported as successful cleanup.
- Preserve CRC-64/ECMA-182 verification semantics: `writeCompleted` means the write and final flush succeeded; `completed` additionally requires successful verification when requested.
- Keep converter-specific parsing separate from shared sector extraction and decompression (`modules/isocmd/converters/decoding/`). DAA/GBI and UIF must not depend on one another.
- Preserve output naming, size estimates, byte-exact extraction, validation and incomplete-output cleanup. Treat malformed image metadata and truncated input as untrusted; do not weaken validation to accommodate unsupported images.
- Preserve GPL-3.0-or-later licensing and all original upstream copyright, license and public-domain notices.

## Build and test

Requires GCC 15+ with the libstdc++ C++23 standard library module. The primary linked libraries are libmount and libblkid. The Windows writer has optional external partitioning/formatting dependencies.

```sh
make                     # optimized dynamic build
make FAST=1              # development build without LTO
make UNITY=0             # separate compilation
make STATIC=1            # static build (requires static libraries)
make test-unit           # unit and CLI behavioral regressions
make test-converters     # byte-exact converter and CLI dispatch regressions
make test-integration    # filesystem, cancellation, USB, import and PTY regressions
sh tests/nativeEditor/run.sh  # standalone native editor PTY tests
```

- Run builds and tests as an ordinary user. Do not run independent make invocations concurrently for the same build variant.
- Use `SANITIZE=1` for AddressSanitizer or `SANITIZE=2` for ThreadSanitizer where appropriate.
- `make test-privileged` is optional and invokes sudo only for its isolated runner. Do not run it without explicit maintainer authorization. Never use physical devices, live mount targets or real user data in automated tests; use temporary fixtures and disposable loop devices only.
- Add focused regression tests for changed behavior. Use the existing `CHECK(...)` harness and `TempDir`; register new cases in the appropriate test runner. Reuse production code and existing test-only fault-injection infrastructure.
- For converter and writer changes, verify actual output bytes and reported outcomes, not merely successful exit status. Test both direct and buffered modes when shared I/O behavior changes.
- Do not weaken assertions, disable tests, change compiler flags or alter production behavior solely to make tests pass. Do not commit generated binaries, build output or `.std-cache/`.
- Report unavailable toolchains, skipped tests and failed checks explicitly. Static inspection, synthetic fixtures and sanitizer runs are not proof of physical USB bootability or absence of all regressions.

## Before finishing

1. Review the diff for unrelated edits, new dependencies, unnecessary imports and accidental behavior changes.
2. Run the relevant tests; run all unprivileged suites for changes affecting shared infrastructure when the toolchain is available.
3. Keep documentation consistent with changed contracts. Update manuals, help, architecture or test documentation only where affected and subject to the maintainer-controlled file restrictions. Do not rewrite unaffected documentation.
4. Summarize changed files, behavior, validation results and remaining limitations. Distinguish observed results from assumptions; never claim an unexecuted test passed.
5. Leave release management and commits to the maintainer unless explicitly asked to perform them.
