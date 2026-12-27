# AGENTS.md

Repository-wide instructions for ISO Commander (`isocmd`), a feature-complete Linux C++23 CLI/TUI in maintenance mode.

## Scope

- Prioritize correctness, safety, reliability, compatibility and measurable performance. Keep changes minimal and task-scoped; no unsolicited features, dependencies, refactors or abstractions.
- Preserve user-visible behavior unless requested otherwise. Do not change versions, packaging checksums or release metadata, or commit changes, without authorization.
- Never edit root `README.md` or `src/frontend/tui/info/help.cpp` without explicit permission; report needed updates instead.

## Navigation

Inspect relevant implementations and callers before editing. Consult documentation as needed, not indiscriminately:
- `ARCHITECTURE.md`: affected subsystem boundaries and invariants.
- `tests/README.md`: relevant tests and safety restrictions.
- `README.md`, `man/isocmd.1`, `man/isocmd.conf.5`: affected public contracts.
- `src/frontend/util/editor/README.md`: required for editor, completion, history or prompt changes.

## Code

- Interfaces: `modules/isocmd/`; implementations: `src/`. Follow responsibility-based paths and naming.
- Use named modules, `import std;`, explicit imports and minimal exports from owning interfaces. Keep imports acyclic; no umbrella modules or compatibility re-exports. Implementation units declare their module after any global module fragment. Prefer `isocmd.backend.platform.posix` for POSIX APIs; localize specialized headers.
- Preserve hybrid unity and `UNITY=0` builds; no implicit unity-only dependencies.
- Keep CLI/TUI orchestration under `frontend/cli/` and `frontend/tui/`, shared presentation under `frontend/util/`, and execution subsystems under `backend/` in both trees. Module names mirror paths. Neither frontend imports the other; frontend/util imports neither CLI nor TUI; backend imports no frontend. Application startup may import both. Copy/move/remove, mount/unmount, conversion, USB validation and configuration persistence publish structured diagnostics; frontend/util owns their rendering, themes and source-path labels. USB execution remains asynchronous, not a synchronous batch.
- Preserve state ownership, mutex and thread-affinity contracts (`ImageCacheStore`, `RefreshState`); avoid new mutable globals.
- Maximum 9 parameters and CCN 15 per function/constructor, including tests. Split responsibilities or group cohesive inputs; never bypass limits with generic bundles or warning suppression.
- Prefer RAII, explicit ownership, narrow interfaces and allocation-efficient hot paths. Preserve native editor/converters; no Readline or converter subprocesses.
- Preserve GPL-3.0-or-later and upstream copyright, license and public-domain notices.

## Formatting

Compact 1TBS throughout C/C++ sources, interfaces, headers and tests:
- Attached opening braces for definitions, lambdas, exports and control statements; standalone scopes on separate lines.
- `} else {`, `} catch (...) {`; braces around every control body.
- Hard tabs; preserve continuation alignment. No blank lines immediately inside blocks; separate logical groups and adjacent definitions. Compact short inline definitions where readable.
- Use `lowerCamelCase` for function and method names (e.g., `validateDevices`, `formatFileSize`), except where external APIs or C++ language rules require otherwise.
- Inside function bodies, use only `//` comments when necessary; no block or Doxygen comments. Outside functions, use existing Doxygen `/** ... */` conventions for descriptions and comments (except namespace-closing comments, license notices and required tool directives).
- Close named namespaces with `} // namespace name` (use the actual namespace name) and anonymous namespaces with `} // namespace`.
- Preserve literals, directives and macro continuations. No unrelated formatting churn.

## Invariants

**Operations and persistence**
- Check both CLI/TUI callers of shared backends. Preserve CLI syntax, exit/error codes, `--silent`, `--verify`, verbose output and summaries. Distinguish success, failure, skip and cancellation; a cancellation request is not completed cleanup.
- Preserve path-based selections through sorting/filtering/refresh and staged target identity.
- Preserve DB locking, atomic replacement and batched imports (including partial batches): successful outputs and existing regular ISO destinations from conversion skips or copy/move conflicts only. Never import cancelled, failed or incomplete outputs.
- Interactive ImportISO/Convert2ISO persist searched FolderPath history; copy/move recall without persisting edits. CLI automation does not modify interactive history.
- Preserve destination creation, permissions, overwrite protection, conflict reporting and same-device moves. Use filesystem paths.

**Concurrency and terminal**
- Preserve worker limits and scheduling. Declare `WorkerGroup<Result>` after borrowed objects; collect final counters after workers finish.
- Ordinary operations: `GlobalState::g_operationCancelled` / `observeCancellation()`. USB: latched `WriteSync` stop source and per-row tokens.
- USB cancellation may return before workers finish: preserve shared ownership, draining and fixed active rows; no dangling asynchronous captures.
- Restore descriptors, mounts, buffers, threads, signals, keybindings and terminal attributes on relevant exit paths.
- Editor hooks/bindings stay on UI thread; distinguish empty submission from EOF; preserve UTF-8, completion and history.
- Preserve nested `SyncOutput`, buffered frames built before scopes, row overwrite before stale-tail clearing, fallback behavior and efficient redraws. Never hold a synchronized frame while waiting for input.

**USB and conversion**
- Never bypass destructive-operation identity, availability/mount, capacity, validation or confirmation checks.
- Preserve raw/Windows layouts, file routing, direct/buffered I/O, alignment, short-transfer recovery, exact logical sizes and flush/verification ordering.
- Use native libmount/libblkid; check returns. Signature wiping requires writable descriptors; failed probes/wipes are not successful cleanup.
- CRC-64/ECMA-182: `writeCompleted` requires successful write and final flush. When verification is requested and supported, `completed` also requires a passing checksum. If requested verification is unavailable on this CPU, skip readback, set `verificationUnavailable` and `completed` after a successful flush, and count the N/A row as written but unverified.
- Keep format parsing separate from shared `backend/converters/decoding/`; DAA/GBI and UIF remain independent. Preserve naming, size estimates, byte-exact extraction, malformed/truncated-input validation and incomplete-output cleanup.

### Security invariants

- Preserve S01–S10 safeguards documented in the source.
- Retain restrictive mount options and trusted executable lookup.
- Preserve private conversion staging and atomic no-replace publication.
- Apply ownership changes through file descriptors. Same-filesystem
  renames preserve existing ownership.
- Preserve database path validation and privileged state-file checks.
- Escape untrusted terminal text before applying ANSI styling.
- Preserve Windows image entry validation and decoder allocation limits.
- Revalidate USB identity and capacity before destructive operations,
  including raw sector padding.
- Update relevant regression tests and Doxygen documentation whenever
  changing these safeguards.

## Validation

GCC 15+ with libstdc++ C++23 module; libmount/libblkid; optional Windows partitioning/formatting tools.

- Build: `make`; variants `FAST=1`, `UNITY=0`, `STATIC=1` (static libraries required).
- Tests: `make test-unit`, `make test-converters`, `make test-integration`; editor: `sh tests/nativeEditor/run.sh`.
- Sanitizers: `SANITIZE=1` (ASan), `SANITIZE=2` (TSan), `SANITIZE=3` (UBSan). Run all three sequentially with `bash bench/sanitizers.sh` for the unit, converter and integration suites.
- Run as ordinary user; no concurrent independent make invocations for the same variant. `make test-privileged` requires explicit authorization (isolated sudo runner). Automated tests use temporary fixtures/disposable loop devices only, never physical devices, live mounts or real user data.
- Add focused regressions using `CHECK(...)`, `TempDir`, existing fault injection and registered runners. Test actual converter/writer bytes and outcomes; cover direct and buffered modes for shared I/O changes.
- Keep CLI behavioral assertions in `tests/cli/` using the shared C++ runner. Use `ExpectedText` where the format is defined and `CHECK_EQ(actual, expected)` for value comparisons.
- Avoid `std::regex` in `tests/cli/`. GCC 15 can fail to compile regex operations with `import std;`. Prefer direct string checks for CLI output.
- Keep `tests/run.sh`, `tests/converters/run.sh` and their shared sandbox setup compatible with `/bin/sh`. The privileged Write2USB runner still requires Bash.
- Exercise the actual application executable for CLI regressions. Preserve checks for exit status, stdout, stderr and filesystem changes.
- Keep shell scripts focused on sandbox setup, fixture generation, process orchestration, privileged device isolation and cleanup.
- Preserve source locations, production implementation hints and raw stdout and stderr in failure reports.
- Never weaken assertions, disable tests, change compiler flags or alter production behavior merely to pass tests. Do not commit generated output or `.std-cache/`.

## Benchmarks

- Consult `bench/README.md` when changing measured behavior, module names, exported APIs or build targets. Update affected drivers, fixtures and documentation together. Keep compatibility code in `bench/`.
- Use Bash for local orchestration and C++ for backend measurements. Exercise production entry points with isolated synthetic fixtures. Keep setup and result checks outside timed regions.
- Avoid storage-intensive benchmarks such as repeated large file copies or bulk moves. Prefer in-memory workloads or small temporary fixtures. Account for cumulative writes across warm-ups, measured runs and both builds.
- For performance-sensitive changes, use `bash bench/run.sh --list` and run affected cases with `bash bench/run.sh --only NAME` (`usb` runs the monitor group). Add `--baseline DIR` to compare against a separate checkout with matching build settings.
- Preserve skips for unsupported features on older releases. Report unexpected skips, build errors and incorrect results. Treat timing warnings as advisory and repeat surprising comparisons.

## Finish

Review diff; run relevant tests (all unprivileged suites for shared infrastructure when available). Update only affected documentation, respecting protected files. Report changed files, behavior, actual validation, skipped/failed tests and toolchain limitations. Do not claim untested success, physical USB bootability or absence of regressions from inspection, fixtures or sanitizers alone.
