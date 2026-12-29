# Local ISO Commander checks

Run these checks as an
ordinary user from the project root. Bash 5+, GNU coreutils and the project's
usual GCC 15+ module toolchain are required. No network access is needed.

```bash
bash bench/run.sh
bash bench/run.sh --usb-only
bash bench/run.sh --only rendering
bash bench/run.sh --only rendering --baseline ../iso-commander-8.0.141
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
When only one tree supports a benchmark, its median is labeled standalone
and no percentage is calculated. Unsupported features alone do not fail a run.

By default the runner builds optimized binaries in each selected source tree.
The USB-only command builds the monitor driver without rebuilding the app.
The CLI build updates the root isocmd executable. Use --no-build to reuse
existing release binaries only when they are current and built with matching
settings. Never run these scripts concurrently in the same checkout.

## Reading the results

The runner takes 2 warm-ups and 16 measured samples per build. Each row
reports a median. For comparisons the baseline is on the left. The two
builds alternate starting order. Positive percentages indicate a slowdown.
CLI, rendering and backend regressions over 10% generate a warning. A USB slowdown over 10% must
recur in a second round with reversed starting order to generate a warning.
Timing warnings are advisory. A runtime or correctness failure is reported
after the remaining groups run and returns a nonzero status. Build failures
still stop the run. For meaningful comparisons use the same machine and compiler,
close other workloads and repeat surprising results.

The default run covers 26 benchmarks. Use --only with a name from --list.
The nine USB monitor rows run under usb and the three rendering rows under rendering.
Backend and CLI times are milliseconds (ms). USB and rendering times are microseconds (us). To convert a
512 MiB result into MiB/s, divide 512000 by the elapsed milliseconds.

## Temporary storage

The runner uses a private directory under TMPDIR (normally /tmp) with its
own home, database and configuration. Allow 300 MiB of free space and
about 41,000 free inodes. The CRC test allocates a 512 MiB memory buffer.
Discovery, conversion, Windows detection and database benchmarks still use
temporary files. To keep these fixtures in memory, choose a writable tmpfs
with sufficient space, for example `env TMPDIR=/dev/shm bash bench/run.sh`.
The runner builds release binaries in each checkout.

## Backend benchmarks

The C++ driver links the project's release objects. Each sample runs in a
fresh process and uses a steady clock around the operation. Fixture setup
and result checks are outside that interval. Checks include output bytes,
sorted paths, filter indices, database rows, checksum
and task results.

| Row | Work measured per sample |
| --- | --- |
| sort_100k | Naturally sort 100,000 shuffled mixed-case alphanumeric paths |
| filter_100k | Run four queries across 100,000 paths, including negation and alternatives |
| database_load | Load 10,000 rows totaling 1,040,000 bytes |
| database_merge | Submit 10,000 duplicates and 2,000 new paths to a 10,000-row database |
| database_unchanged | Resubmit all 10,000 existing paths |
| crc64_512m | Checksum a 512 MiB memory buffer against a known CRC-64 reference |
| threadpool | Submit and retrieve 100,000 lightweight tasks on eight workers |
| windows_detection | Scan two synthetic 8 MiB ISO images, one positive and one negative |
| daa_decode | Decode 512 compressed 16 KiB chunks into an 8 MiB ISO |
| uif_decode | Decode 4,096 compressed 2 KiB sectors into an 8 MiB ISO |

The CRC row skips CPUs without PCLMULQDQ or SSSE3. The runner recognizes
older module names and the legacy database save API. The backend rows
share one driver, so a missing required backend detected before compilation
skips that group for the affected checkout.

## CLI benchmarks

CLI timings include process startup and any database persistence.
Fixture creation and result checks run separately.

| Row | Work measured per sample |
| --- | --- |
| startup | Launch isocmd --version and capture its output |
| import | Scan 40,000 files in 100 directories and import 400 ISO paths |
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
- Avoid storage-intensive benchmarks such as repeated large file copies or bulk
  moves. Prefer in-memory workloads or small temporary fixtures, and account for
  cumulative writes across warm-ups, measured runs and both builds.
- Preserve skips for features unsupported on older releases. Report unexpected
  skips, build errors and incorrect results.
