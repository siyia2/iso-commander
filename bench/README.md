# Local ISO Commander checks

Run these checks as an
ordinary user from the project root. Bash 5+, GNU coreutils, awk and the project's
usual GCC 15+ module toolchain are required. The PTY benchmark uses native C++ and POSIX APIs. No network access is needed.

```bash
bash bench/run.sh
bash bench/run.sh --stats
bash bench/run.sh --storage /path/to/writable/directory
bash bench/run.sh --usb-only
bash bench/run.sh --only rendering
bash bench/run.sh --only rendering --baseline ../iso-commander-8.0.145
bash bench/run.sh --cli-only
bash bench/run.sh --core-only
bash bench/run.sh --list
bash bench/run.sh --only sort_100k
bash bench/run.sh --only filter_100k --baseline ../iso-commander-8.0.130
bash bench/run.sh --baseline ../iso-commander-8.0.135
bash bench/run.sh --usb-only --baseline ../iso-commander-8.0.135
bash bench/sanitizers.sh
```

The optional baseline is a separate source tree. Only the current checkout
needs bench/. Use paths without whitespace for Make builds.

The runner skips older trees missing the USB monitor fixture or required
monitor interfaces. If the first CLI warm-up exits with status 1 and reports
an unknown action for the requested command, that benchmark is skipped for
that tree. For example, a release without import can still run c2iso.
When only one tree supports a benchmark, its median is retained in the
corresponding comparison column; the unavailable timing and percentage change
are shown as N/A. Unsupported features alone do not fail a run.

By default the runner builds optimized binaries in each selected source tree.
The USB-only command builds the monitor driver without rebuilding the app.
The CLI build updates the root isocmd executable. Use --no-build to reuse
existing release binaries only when they are current and built with matching
settings. Never run these scripts concurrently in the same checkout.

## Reading the results

The runner takes 2 warm-ups and 16 measured samples per build. Each row
reports a median. For comparisons the baseline is on the left. The two
builds alternate starting order. Percentages report execution-time change: negative values indicate faster execution and positive values indicate a slowdown.
CLI, rendering and backend regressions over 10% generate a warning. A USB slowdown over 10% must
recur in a second round with reversed starting order to generate a warning.
Timing warnings are advisory and are collected in a performance regression summary before the peak RSS reports. A runtime or correctness failure is reported
in a dedicated failure summary and returns a nonzero status. Unavailable timings are shown as N/A; successful measurements from the other build are retained. Build failures
still stop the run. USB schedule messages and runtime skip diagnostics are
collected in the dedicated `Benchmark notes` section when present.
For meaningful comparisons use the same machine and compiler,
close other workloads and repeat surprising results.

The default run covers 35 benchmarks. Use --only with a name from --list.
The nine USB monitor rows run under usb and the three rendering rows under rendering.
Backend and CLI times are milliseconds (ms). USB and rendering times are microseconds (us). To convert a
512 MiB result into MiB/s, divide 512000 by the elapsed milliseconds.

## Temporary storage

The runner creates a private `bench/temp_bench_files/run.XXXXXXXX` directory with
its own home, database, configuration, fixtures, logs and measurement helpers.
The run directory is removed on exit; the parent `bench/temp_bench_files/` remains
and is ignored by Git. Concurrent runs use separate directories. Allow 300 MiB
of free space and about 51,000 free inodes on the filesystem containing `bench/`.
The CRC test allocates a 512 MiB memory buffer. Discovery, conversion, Windows
detection and database benchmarks still use temporary files. The runner sets
TMPDIR to its private run directory. Optional `--storage DIR` fixtures remain
on the explicitly selected filesystem so that storage measurements are meaningful.
The runner builds release binaries in each checkout.

## Backend benchmarks

Import suffixes count files scanned. Merge suffixes count incoming entries,
including duplicates. The old selectors `import`, `database_merge` and
`image_cache_merge` remain aliases for `--only`.

`bash bench/run.sh --only bg_import_40k --stats` times worker launch, history
parsing, recursive discovery, persistence and join. Setup, pool initialization
and checks of worker state and the complete database are outside the timer.
Each sample uses a fresh database. A single saved root prevents widening the
scan beyond the fixture. This measures neither multi-root grouping nor UI latency.
Rebuild before using `--no-build` for this new workload.


The C++ driver links the project's release objects. Each sample runs in a
fresh process and uses a steady clock around the operation. Fixture setup
and result checks are outside that interval. Checks include output bytes,
sorted paths, filter indices, database rows, checksum
and task results.

| Row | Work measured per sample |
| --- | --- |
| pending_selection | Resolve 1,000 staged paths against a reversed 100,000-path list ten times |
| image_cache_merge_40k | Merge 20,000 overlapping and 20,000 new paths into a 100,000-entry image cache, including snapshot and return-copy costs |
| database_cleanup | Validate up to 10,000 rows, with 10% missing files and 10% file symlinks; fit complete ten-row groups within the database byte limit |
| filename_sort_100k | Naturally sort 100,000 shuffled paths by unique basenames |
| bg_import_40k | Scan the same 40,000 files as CLI import from one saved root, persist and verify all 400 ISO paths |
| sort_100k | Naturally sort 100,000 shuffled mixed-case alphanumeric paths |
| filter_100k | Run four queries across 100,000 paths, including negation and alternatives |
| database_load | Load 10,000 rows totaling 1,040,000 bytes |
| database_merge_12k | Submit 10,000 duplicates and 2,000 new paths to a 10,000-row database |
| database_unchanged | Resubmit all 10,000 existing paths |
| crc64_512m | Checksum a 512 MiB memory buffer against a known CRC-64 reference |
| threadpool | Submit and retrieve 100,000 lightweight tasks on eight workers |
| windows_detection | Scan two synthetic 8 MiB ISO images, one positive and one negative |
| daa_decode | Decode 512 compressed 16 KiB chunks into an 8 MiB ISO |
| uif_decode | Decode 4,096 compressed 2 KiB sectors into an 8 MiB ISO |
| verbose_sort | 20,000 mixed-case failure messages through production verbose result emission; validates exact order |
| tab_completion | Sort, deduplicate and compute the common prefix of 20,000 completion candidates using the production editor helper; excludes filesystem discovery and terminal painting |

The CRC row skips CPUs without PCLMULQDQ or SSSE3. The runner recognizes
older module names and the legacy database save API. The backend rows
share one driver, so a missing required backend detected before compilation
skips that group for the affected checkout.

## CLI benchmarks

CLI timings include process startup and any database persistence, except
empty_submissions and pagination_refresh, which use a native C++ PTY harness
and the existing private-lock terminal test app.
Fixture creation and result checks run separately.

| Row | Work measured per sample |
| --- | --- |
| empty_submissions | Submit 32 empty lines on an up-to-10,000-entry ISO selection screen and wait for each synchronized prompt; excludes startup and fixture creation |
| pagination_refresh | Eight page round trips, live filter commit and a background refresh adding and removing matching entries in an up-to-10,000-entry database |
| startup | Launch isocmd --version and capture its output |
| import_40k | Scan 40,000 files in 100 directories and import 400 ISO paths |
| conversion_scan | Search that tree for convertible images with c2iso and find none |
| c2iso | Convert a 73.5 MiB Mode 1 IMG into a 64 MiB ISO |

The runner checks the version text, imported paths, empty scan result,
converted payload and conversion database entry.

## Rendering benchmarks

Run `bash bench/run.sh --only rendering` to build just the driver and the
production text-width module. Each sample averages 2,000 in-memory frames of
32 rows. The driver validates the final frame bytes and progress row widths
after timing. Inputs include ANSI colors and UTF-8 characters.

| Row | Work measured per frame |
| --- | --- |
| render_progress_40 | Clip progress rows inside the device path, record widths and assemble the frame |
| render_progress_120 | Retain complete progress rows, record widths and assemble the frame |
| render_list_long | Append long list rows and fit each to 80 columns with an ellipsis |

The progress cases use `clippedPrefix` when available and the original
`clipToWidth` plus `visibleWidth` path on earlier checkouts. Trees lacking the
required text-width module are skipped. The measurements exclude fixture
creation, device discovery, terminal output and terminal emulator redraws.

## USB benchmarks

USB measurements use the existing integration adapter, local datagrams and
temporary metadata. The monitor opens /proc/self/mounts read-only. No real
device, real mount operation or privileged test runner is used.

| Row | Work measured per operation |
| --- | --- |
| idle_poll | Nonblocking poll and scheduling decision |
| mount_status | Injected mount readiness and status decision |
| usb_event | Receive and classify one queued USB add, remove or change |
| ignored_event | Receive and reject one unrelated loop event |
| mixed_burst_64 | Drain 16 relevant and 48 unrelated events in one tick |
| discover_0, discover_1, discover_32 | Enumerate synthetic drives and compare disk generations |
| mount_snapshot_32 | Read 144 mount entries once and check 32 drives, 16 mounted |

Per sample, the driver runs 30,000 polls per polling case, 6,000 individual
events per event case, 300 bursts, 256 discovery passes for zero and one drive,
32 passes for 32 drives and 256 mount snapshots. A separate simulated minute
at 100 ms intervals checks 60 monitored scans, 180 status-only updates and
200 fallback scans. These assertions track the v8.0.135 refresh policy.
USB timings exclude datagram preparation, physical hotplug delivery, editor
wait and terminal redraws. They do not measure total idle CPU usage.

## Sanitizers

The separate script runs unit, converter and integration suites under ASan,
TSan and UBSan sequentially. It attempts every configuration and returns
nonzero if any failed. It reuses the project build directories and never calls
make clean. Run make again to restore the normal release executable afterward.

## Changing benchmarks

- When measured behavior, module names, exported APIs or build targets change,
  update the affected drivers, fixtures and documentation together. Keep
  compatibility code in `bench/`.
- Use Bash for local orchestration and C++ for backend measurements. Exercise
  production entry points with isolated synthetic fixtures, and keep setup and
  result checks outside timed regions.
- Avoid storage-intensive workloads in the default suite, such as repeated large
  file copies or bulk moves. Prefer in-memory workloads or small temporary fixtures,
  and account for cumulative writes across warm-ups, measured runs and both builds.
  Optional storage probes run only when explicitly requested with `--storage DIR`.
- Preserve skips for features unsupported on older releases. Report unexpected
  skips, build errors and incorrect results.

### Memory, dispersion and optional storage

`--stats` adds a statistics legend and four metrics for the same 16 measured
samples:

- Min: fastest measured sample.
- Max: slowest measured sample.
- MAD: median absolute deviation, the median of absolute deviations from
  the sample median.
- CV: population coefficient of variation, the population standard deviation
  divided by the mean and expressed as a percentage.

Lower MAD and CV indicate more consistent measurements. Baseline and candidate
statistics appear on separate indented lines beneath each timing comparison,
with blank lines between workloads. Timing units for Min, Max and MAD match
the median column. The final RSS summary reports the maximum of the measured
samples (not the median). Monitor and rendering workloads share their respective
processes, so their RSS is reported per group, not per individual case. PTY
workloads report the application child's RSS; other workloads report the process
high-water mark including setup and any waited-for descendants (not aggregate
simultaneous memory). RSS is reported once per workload, in descending peak RSS order
(execution order breaks ties),
with a separate summary for each revision and the highest peak at the bottom.
The `crc64_512m` RSS remains visible but is marked fixture-heavy and excluded
from the highest-peak calculation because it allocates a 512 MiB input buffer.
If no eligible workload was measured, the highest peak is reported as N/A.
CLI timings now include the native measurement wrapper overhead; compare using
this same driver for both revisions.

`--storage DIR` is disabled by default and optionally runs three single-sample 256 MiB regular-file
throughput tests in a private temporary directory on the selected filesystem:
direct read, direct write with fdatasync (source may be cached), and direct copy
with fdatasync. Output is checked byte-for-byte outside timing. Direct I/O must
be supported by the filesystem; no raw devices are written. These are storage
probes, not production ISO conversion or CRC throughput benchmarks. Storage
results are not attributed to either source revision and are not part of the
RSS summary. Device caches can still affect direct I/O measurements.

The cleanup fixture uses shortened paths under the shared run directory. Both revisions use the same fixture path; for revisions with the same database byte limit, the row count is identical. Long checkout paths may reduce the row count.

The PTY fixtures use compact paths under the shared run directory and fit up to 10,000 serialized rows within 1 MiB, reserving room for the refresh insertion. Pagination assertions use the actual row count. Reduced counts are reported on stderr. Both revisions use the same fixture path and count for the current 1 MiB database policy. At least 1,000 rows are required for the filter target.
