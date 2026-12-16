# LinuxCNC patch series

`linuxcnc-ctrl` is built for LinuxCNC with the patches in this directory. It is
not compatible with a stock LinuxCNC build.

Each entry below says what a patch adds and how it is used. The patch's commit
message and its tests in [`linuxcnc-tests/`](../linuxcnc-tests) hold the
details and edge cases.

## Baseline

- Repository: <https://github.com/LinuxCNC/linuxcnc>
- Revision: the commit in [`base-revision`](./base-revision), tag
  `v2.10.0-pre2`

`base-revision` is the single source of truth for the stack tooling and CI.
[`series`](./series) lists the patch files in the order they apply, one per
line; every patch file must be listed. The patches are applied to LinuxCNC as a
linear history with one commit per patch. Changing the baseline means rebasing
and validating the whole series.

Upstream work the series needs before the baseline reaches it is backported
as one `upstream-<name>.patch` per piece of work, unchanged apart from
mechanical conflict resolution. Its commit message lists the upstream pull
requests and commits and says when to drop it. Backports come first in
`series` and are deleted when the baseline includes them.

## Continuous integration

Changes under `linuxcnc-patches/` or `linuxcnc-tests/` run the
[`LinuxCNC patch tests`](../.github/workflows/linuxcnc-patches.yml) workflow.
It applies the series to the pinned revision, builds a headless run-in-place
LinuxCNC and runs the regression suite.

## Tests

The regression tests for the patches live in
[`linuxcnc-tests/`](../linuxcnc-tests), whose layout mirrors LinuxCNC's
`tests/`. The patches only change upstream tests whose expected output they
affect, and add `skip` files to upstream tests for features this build refuses.
Run both sets against a run-in-place build of the patched LinuxCNC:

```sh
./linuxcnc-tests/run.sh /path/to/linuxcnc
```

Extra arguments go to LinuxCNC's `runtests` (for example `-p`). A single test
runs with `scripts/runtests <test directory>` from the LinuxCNC checkout.

`run.sh` leaves out tests for features outside this repository's scope: GUIs
and GUI tools (`tests/build/ui`, `tests/glcanon`, `tests/pyvcp`,
`tests/tooledit`, `tests/ui-smoke`), older remote interfaces (`tests/halrmt`,
`tests/linuxcncrsh`, `tests/linuxcncrsh-tcp`) and tool database programs
(`tests/tooldb`).

## Applying the series

From a clean checkout of the baseline revision:

```sh
./linuxcnc-patches/apply.sh /path/to/linuxcnc
```

This builds the series in a temporary worktree, then creates and checks out
`linuxcnc-ctrl/patch-stack`, one `git am` commit per patch. It is safe to rerun
and refuses dirty, partial, stale or divergent checkouts. Options:

- `--detach` checks out the same history detached (CI and image builds).
- `--rebuild` replaces a managed branch whose patches changed; the previous tip
  is kept under `linuxcnc-ctrl/backups/`.
- `--adopt` converts a checkout made by the old uncommitted workflow, only if
  it matches the series exactly.

The series needs `native/tool-database/` from this repository: after the
patches, `apply.sh` adds the files listed in [`sources`](./sources) to the
tree in one more commit, so a change to them also needs `--rebuild`.
`apply.sh` reads those files at their paths relative to the parent of the
patches directory, so a copy of `linuxcnc-patches/` alone must bring them
along at the same relative paths.

## Developing the series

Follow the [`patch-linuxcnc` skill](../skills/patch-linuxcnc/SKILL.md). Keep
each patch as one commit on the managed branch and export with:

```sh
./linuxcnc-patches/refresh.sh /path/to/linuxcnc
```

`refresh.sh` needs a linear history rooted at `base-revision`. It matches
commits to existing patch files by subject, so a patch keeps its filename when
it is edited, moved or has patches inserted before it; a patch whose subject
changed keeps its file when it is the only unmatched one. It names new patches
from their subjects, writes `series` in commit order, replays the generated
series before replacing any file, and refuses to remove patches implicitly. To
add a backport, write its file with `git format-patch` and list it in `series`
before refreshing.
It leaves the sources commit out of the export and makes it again after the
patches; change those files in this repository, not in the LinuxCNC tree.

Patch numbers are permanent identifiers, not positions. Upstream backports
take no number:

- A patch keeps its number for its whole life; the series is never renumbered.
  Its place in the series is set by `series` alone, so a patch can be inserted
  anywhere.
- Removing a patch leaves a gap. Delete the file and its `series` line, and
  keep its inventory entry with the heading struck through and a line saying
  when and why it was removed.
- A number is never reused. A new patch takes the number after the highest
  ever used, including removed patches. `refresh.sh` numbers after the highest
  existing file, so check the inventory when the last patch was removed.

## Patch inventory

In series order.

### upstream-tool-table-rework — Upstream LinuxCNC's tool table rework

From upstream master, for `v2.10.0-pre3`: pull requests #4814, #4827, #4826,
#4828, #4824 and #4830, with the tool mmap fixes of #4658, #4768 and #4976.
Task keeps the tool table by tool number in
`ToolTable` and exports it to the tool mmap whole; the interpreter, canon,
`iocontrol` and status address tools by number, and pocket fields hold pocket
numbers. Python status adds `loaded_tool`.

### 0001 — Export spindle speed feedback through spindle status

Adds `feedback` to `EMC_SPINDLE_STAT`: the signed speed from
`spindle.N.speed-in`, in RPM, for every spindle. Python spindle status
`feedback`; transport `motion.spindle[N].feedback`.

### 0002 — Expose interpreter coordinate data in task status

Adds the interpreter's coordinate data to `EMC_TASK_STAT`, in user units:

- `g5x_offsets[9]` and `g5x_rotations[9]`, index 0 = G54, 8 = G59.3
- `g28_position`, `g30_position`

Python `linuxcnc.stat` uses the same names; transport `task.g5xOffsets[N]`,
`task.g5xRotations[N]`, `task.g28Position`, `task.g30Position`.

### 0003 — Preserve G96/G97 modal state across task-mode switches

G96/G97 and the G96 `D` limit survive MANUAL/MDI switches instead of being
reset to G97 whenever the interpreter synchronizes. They are set to G97 at
interpreter startup and by M2/M30.

### 0004 — Resumable Stop for active AUTO programs

Adds `EMC_TASK_PLAN_STOP`. Stop holds the program as Pause does and, once
motion is at rest, parks it: spindle and coolant are switched off. Run, Resume
or Single Step switch them back on, wait for spindle at-speed and continue the
program where it was held. Stop while paused parks in place. Pause is a feed
hold only and never switches spindle or coolant. Stop is refused when no AUTO
program is active; use Abort to end a program.

A hold, from Pause or Stop, decelerates on the path. Work that cannot stop part
way finishes first: a run of `G33`/`G33.1` synchronized moves, a rigid tap, a
`G28.2` homing cycle, a tool change or other I/O command, and a running user
M-code (`M100`–`M199`, executor requests, availability handshakes). Commands
behind the hold (`M5`, `S`, `M9`, ...) run in program order after Resume. A
`G4` dwell is frozen while held, by Pause or Stop; its rest runs after
Resume.

Manual spindle and coolant commands work while `STOPPED`; Resume restores
what the Stop saved and leaves other outputs as the operator set them. A
manual spindle or coolant command while `STARTING`, like Stop or Pause,
returns to `STOPPED`; a restored spindle found off or reversed when motion
would continue does too, with an operator error.

Interface:

- Python `command.program_stop()`, protobuf `stop_program`,
  `halui.program.stop`
- `stop_state` (`IDLE`, `STOPPING`, `STOPPED`, `STARTING`) in Python and
  task-status protobuf; `STOPPED` is reported only at rest. `interp_state` is
  `PAUSED` throughout a Stop.
- `hold_wait` names what a Stop or Pause is waiting for
- Raw `EMC_TRAJ_PAUSE` is refused outside AUTO PAUSED and raw
  `EMC_TRAJ_RESUME` in AUTO PAUSED; use the task-level Pause and Resume

Limitations: Resume, Run and Step, and manual spindle and coolant commands,
are refused while `STOPPING`. Threading support needs 0027 and 0028 (without
them `rigid-tap` fails with Ruckig invalid-limits errors).

Tests: `resumable-stop/{general,threading,g76-stop,g76-step}`.

### 0005 — Headless backend-only builds on top of `--disable-gui`

Adds what a backend-only install needs on top of upstream's `--disable-gui`
and `--disable-manpages`:

- Tcl is optional and built without Tk, so `haltcl`, `.tcl` HAL files and
  `[HAL]TWOPASS` still work. Tk, X11 and GL are never needed.
- No desktop menu entries.
- The launcher requires an INI path, logs to stdout/stderr and never runs
  `wish`.
- Debian profiles `pkg.linuxcnc.headless` (backend-only package) and `nodoc`
  (no `asciidoctor`).

Without these options the build is unchanged.

### 0006 — Ordered realtime component search path

Adds the `HAL_RTMOD_PATH` runtime search path and the configure-time
`--with-extra-rtlib-dirs=DIR[:DIR...]` set of trusted directories. Components
resolve to the first match along the path; `rtapi` and `hal_lib` always load
from the standard module directory. An invalid or untrusted path is rejected
as a whole.

Tests: `rtmod-path`.

### 0007 — Native automatic tool wear offsets

Adds a nine-axis `wear_offset` to every tool, stored in the tool table as
`WX`–`WW`. `G10 L3` edits wear per axis; `G43`, M6 and M61 apply geometry plus
wear, and the offset changes together with the tool, so an abort never leaves
one tool's offset with another tool loaded.

Interface:

- Parameters `#5430`–`#5438` (stored wear), `#5401`–`#5409` (stored geometry),
  `#5081`–`#5089` (applied offset)
- Python tool status (`wxoffset`–`wwoffset`) and the interpreter's Python tool
  object
- Protobuf `ToolEntry.wearOffset`

Tool-table lines are limited to 510 characters. A longer line is refused
instead of being cut, with an operator error, and such a table is never saved
over. The table is saved by writing a temporary file next to it and renaming
it over the table, so a failed save leaves the file as it was. A `G10` whose
tool-table save fails is reported and aborts the program. With
`[EMCIO]TOOL_DATABASE`, 0032 keeps tools in the database instead.

Built on upstream's `ToolTable`: the wear words are parsed in
`tooldata_parse_line()`, and duplicate tool numbers, file order and the write
path follow upstream.

Tests: `interp/tool-wear`, `interp/tool-line-length`, `tool-wear-abort`,
`tool-wear-restart`, `tool-wear-task`, `tool-line-length-save`.

### 0008 — Tapered G76 drive lines and alternating infeed

- `G76` takes an optional `X` endpoint for a tapered thread. Every pass follows
  the taper and keeps the programmed Z pitch.
- `G76.1` takes the same words and alternates roughing passes between the
  flanks. Full-depth and spring passes stay centered, and `Q0` centers every
  pass. Status reports it as `G76`.

Both take 0029's start angle `D`.

Tests: `interp/g76-tapered`, `g76-tapered-pitch`.

### 0009 — Safe G76 hold clearance and two-stage Single Step

Pause or Stop during a G76 cut finishes that pass's clearance retract, so the
tool ends clear of the thread. Single Step runs each G76 pass in two steps: to
the safe start point, then infeed, thread and retract. Plain `G33` keeps
0004's behavior.

Tests: `resumable-stop/g76-stop`, `resumable-stop/g76-step`.

### 0010 — Support for the native G-code preview

Adds what the native server's preview canon
(`native/server/src/gcode/recording_canon.cc`) needs: cutter compensation
on/off is reported through canon, and `tool_mmap_user()` is thread-safe.

### 0011 — In-flight Single Step arming

`AUTO_STEP` works while a program is running. The program stops at the end of
the current block, or at the first later block end it can reach within the
acceleration and jerk limits. A G33 run or G76 step unit is finished first.
Resume, Stop or Pause cancel the step. `single_stepping` shows an armed step;
the paused flags go true once motion reaches the stop point.

Tests: `resumable-stop/general`, `resumable-stop/threading`,
`resumable-stop/g76-step`.

### 0031 — SQLite tool database storage

Builds the storage module for the [tool database](../docs/tool-database-design.md)
as `lib/libtooldatabase.a` and makes SQLite a build dependency. Its sources
live in [`native/tool-database/`](../native/tool-database) and reach
`src/emc/tooldata/` through [`sources`](./sources). Task keeps its tools in
it from 0032.

Tests: `native/tool-database/tests`, run by `ctest`.

### ~~0012 — LinuxCNC-owned transactional tool CRUD~~

Removed with the backport of upstream's tool table rework, which replaced the
code it changed. Tool update and delete return on upstream's `ToolTable` with
the tool database.

### 0013 — Composable executor standard glue

Adds `executor_transact` and `executor_execute` to `stdglue` for remaps that
hand work to external hardware. `transact` waits for the response, with a
timeout (10 s by default) and abort cancellation. `execute` also stops the
program unless the response is a success. A request starts only after earlier
queued motion finishes, and is refused under cutter radius compensation.

`HalExecutor` adds request/response pins to a HAL component owned by the
machine configuration. Any other endpoint object works too, so HAL is
optional. A running request finishes during Stop or Pause (`hold_wait`
`EXECUTOR`).

Tests: `remap/executor`.

### 0014 — Publish modal CSS maximum in spindle status

`EMC_SPINDLE_STAT.css_maximum` (Python `css_maximum`) reports the G96 `D`
limit: kept through M5, cleared by G97. Spindle `enabled` now follows the
spindle's on/off state rather than commanded speed.

Tests: `css-status`.

### 0015 — Pass spindle selectors to remaps

Adds `$` to the remap `argspec`. A block's spindle selector reaches the remap
as `spindle` (named NGC parameters and Python) or at the `$` position
(positional NGC). With `^`, `$` selects the spindle whose speed is checked.

Tests: `remap/dollar-argspec`.

### 0016 — Motion joint-target preparation

Motion prepares all joint targets and kinematics flags before committing any of
them, so a failure at one joint never commits part of a move. It also adds the
planner and joint-release helpers that 0017 builds on. No interface change.

Tests: `motion-target-preparation`.

### 0017 — Runtime joint and spindle availability

Joints and spindles can be acquired and released at runtime, so external
hardware can take them over and give them back. A resource opts in with
`AVAILABILITY_CONTROL`; it is usable only while acquired.

- INI: `AVAILABILITY_CONTROL`, `AVAILABILITY_TIMEOUT`, spindle
  `INITIAL_AVAILABILITY`, joint `VOLATILE_HOME`
- HAL: `availability-request`/`availability-ack` handshake, plus state and
  fault pins
- NML and Python acquire/release commands and status

A released joint holds its position. Acquiring it checks feedback against that
position, or homes it (the `G28.2` cycle) if it is unhomed. Controlled joints
cannot use `HOME_SEQUENCE` or be homed by the user. Requests need an idle task,
one at a time; Abort cancels them. Motion that would move an unavailable joint
and commands that need an unavailable spindle are refused.

Tests: `runtime-availability`, `runtime-availability-regressions`,
`interp/g28.2`.

### 0018 — Standalone M54/M55 interface

`M54` acquires and `M55` releases one resource through 0017: `P` selects a
joint and `$` a spindle (`M54 P2`, `M55 $0`). Each must be alone in its block
and is refused under cutter radius compensation. The program waits until the
operation completes; a failure stops it. Both can be remapped.

Tests: `interp/availability-mcodes`, `availability-mcodes`,
`availability-mcodes-regressions`.

### 0019 — Concurrent individual joint homing

Individual HOME requests for different joints can run at the same time, and
each reports its own result. HOME ALL and `HOME_SEQUENCE` groups keep upstream
behavior and cannot overlap individual homing. A joint with `HOME_IS_SHARED` or
`HOME_IGNORE_LIMITS` homes alone. Homing modules export
`get_home_is_exclusive()`.

Tests: `homing-concurrent`.

### 0020 — Native lathe power jogging

Adds lathe power-feed and taper controls to halui, driving X and Z together
at a feed per revolution that follows spindle feedback and feed override. The
power-feed direction pins are separate from ordinary jogging, and all direction
buttons must be released before a cancelled jog can start again.

Tests: `power-jog`.

### 0021 — Cross-compile external HAL components

Adds `halcompile` options for cross builds: `--cross-prefix`, `--sysroot`,
`--cc`, `--ld`, `--objdump`, `--make` and `--modinc`. With `--install`, files
go below `DESTDIR` if set, otherwise below the sysroot. Paths may contain
spaces. Without these options native builds are unchanged.

Tests: `halcompile`.

### ~~0022 — Raise HAL_NAME_LEN to 55~~

Removed with the move to `v2.10.0-pre2`, where upstream already defines
`HAL_NAME_LEN` as 55.

### 0023 — Native HAL thread period statistics

Each HAL thread publishes measured period, jitter and execution time as
read-only parameters (`<thread>.period-max`, `<thread>.jitter-max`,
`<thread>.missed`, ...); writing `<thread>.stats-reset` clears them. They are
documented under "HAL Thread Parameters" in `docs/src/hal/basic-hal.adoc`.
Threads with names over 41 characters get no statistics.

Tests: `thread-period-stats`, `thread-period-stats-arithmetic`.

### 0024 — Identify the command an operator error rejects

- `EMC_OPERATOR_ERROR` gains `command_serial`: the serial of the command that
  raised the error, or 0 for errors not caused by a client command.
- `EMC_TASK_STAT` gains `finishedCommandSerial[8]` and
  `finishedCommandResult[8]`: the last eight commands that task queues
  and finishes later, newest first, as done, failed or dropped
  (by abort, E-stop or machine off). `echo_serial_number` only reports the
  newest command, so it cannot report these.

Transport: `LinuxCNCError.command_sequence`. The server uses both to give each
command its own result.

### 0025 — Drop interrupted MDI call state on every interpreter reset

An MDI remap or O-word call interrupted by E-stop, machine off or a mode change
is now discarded, together with MDI commands queued behind it. Previously
milltask could crash, or the MDI command hang, when the machine came back.
This bug is also present in plain `v2.10.0-pre2`.

Tests: `remap/mdi-remap-abort`.

### 0026 — Keep spindle-synchronized feed moving under spindle speed noise

With the S-curve planner, a feed-per-revolution (`G95`) move no longer stalls
when spindle feedback is noisy (#177). Slowing to a lower feed limit no longer
starts the blend into the next segment early, and the synchronized speed during
a blend accounts for the next segment's velocity instead of its distance. Both
are upstream planner bugs, also present in plain `v2.10.0-pre2`.

Tests: `sync-feed-noise`.

### 0027 — Run position-synchronized moves trapezoidal with the S-curve planner

Backport of upstream commit 44685c2. With `PLANNER_TYPE = 1`, `G33`, `G33.1`
and `G76` moves run on the trapezoidal planner, so they follow the spindle
instead of oscillating around it; they are not jerk limited.

Tests: upstream `tests/motion/spindle-sync-scurve`.

### 0028 — Avoid Ruckig failures in spindle-synchronized moves

With `PLANNER_TYPE = 1`, a `G95` move whose spindle feedback reads 0 (spindle
stopped, or just after `M3`) waits in velocity control instead of failing in
Ruckig, and the final retract of a rigid tap runs trapezoidal like the rest of
the tap.

Tests: `scurve-sync-start`.

### 0029 — Spindle start angle (`D`) for `G33` and `G76`

Backport of upstream commits dae3be8 and 284e4ef. `D` on `G33`, `G76` and
`G76.1` is the start angle in degrees past the spindle index pulse: each
synchronized cut, every `G76` pass included, holds at rest after the index
until the spindle has turned through it. No `D` is 0; a negative `D` is used
as its magnitude; 360 or more is not reduced. `START_SPEED_FEED_SYNCH()` takes
a defaulted angle argument. The sync origin stays on the index, so a thread no
longer shifts with spindle speed.

Stop or Pause while a `G76` pass waits for its index or its angle holds it
there; Resume waits for a fresh index and the full angle. A `G33` run finishes
first, as in 0004.

Tests: upstream `tests/interp/g76-d-word`, `tests/motion/spindle-angle-offset`;
`interp/g76-d-word-series`, `resumable-stop/start-angle`.

### 0030 — Spindle position and index reference in status

Spindle status (NML, Python `stat.spindle`, protobuf `SpindleStat`) gains
`position`: `spindle.N.revs` as motion reads it, signed revolutions,
unmodified.

The spindle `homed` flag, unused upstream, now means the encoder has cleared
an `index-enable` that motion armed, so `position` counts from an index pulse.
Every `G33`, `G76` and rigid tap index search sets it. Release of the spindle's
availability (0017, also on Machine Off for a controlled spindle) and E-stop
clear it; Machine Off alone does not. Spindle homing stays unimplemented.

A spindle-on command (a start, a speed change or a restore after Stop) while
the spindle is not homed, available and not position-synchronized arms
`index-enable` once, so the first index after it resets `spindle.N.revs`
once. Spindle off and orient (`M19`) drop that arm unless a planner index
search shares it; a shared arm serves the search and its `D` angle. With
`index-enable` unconnected the spindle stays unhomed and nothing waits.
E-stop drops a pending arm; task sends the clear, after its trajectory abort,
for a spindle its last status shows homed or armed.

Limits: the encoder needs one index pulse per spindle revolution; an encoder
count reset outside motion goes unnoticed; LinuxCNC's software `encoder`
component counts in 32 bits and wraps on very long runs (hostmot2 counts in
64 bits).

Upstream `tests/motion/spindle-angle-offset` skips the index reset of its
opening spindle start.

Tests: `spindle-index-reference`.

### 0032 — Keep tools in the tool database

Task keeps its tools in the SQLite database at `[EMCIO]TOOL_DATABASE`
(0031) and then never writes the tool table file.

- The first start, with no database at that path, imports
  `[EMCIO]TOOL_TABLE` with the usual parser, wear included, or creates an
  empty database without one. The import takes every line or none: a line
  it would skip creates no database, and the operator is told which line.
  `T0` is left out and pocket numbers are not kept, so every tool is off
  the machine and `iocontrol.0.tool-prep-pocket` is 0 for every tool. A
  configuration whose carousel or turret is driven from that pin must not
  set `TOOL_DATABASE` until pockets are kept.
- Each change, `G10 L1/L3/L10/L11`, M6 and M61, is committed before it is
  published. A `G10` whose commit fails changes nothing, is reported and
  aborts the program. A tool change the database does not record is
  reported and fails, and the spindle still holds the tool.
- `load_tool_table` reads the database again. If it did not open, it tries
  again as at startup, which imports a file once corrected. A file to load
  is refused. A refused load fails only that command.
- A database that cannot be used, a read-only file among them, leaves task
  with no tools, storing nothing; a `G10` then reports that the database is
  not open.
- `[EMCIO]DB_PROGRAM` and `[EMCIO]RANDOM_TOOLCHANGER = 1` stop task at IO
  initialization. Upstream's random changer tests are skipped; the
  `abort/*-crazy-move` and `motion/g0` tests run non-random.
- Without `[EMCIO]TOOL_DATABASE` task keeps the tool table file as upstream
  does: read at startup and saved on each `G10`, replaced atomically (0007).

The loaded tool is recorded, not restored: task starts with the spindle
empty.

Tests: `tool-database`, `tool-wear-restart`, `tool-wear-task`.

### 0033 — Apply a list of tool changes at once

`EMC_TOOL_APPLY_CHANGES` names a file listing tool changes, puts and
deletes, and the tool table it was made against: `toolTableEpoch` and
`toolTableSerial`. `EMC_TOOL_STAT::toolTableEpoch` is new: drawn at random
above 0 when task starts, it tells the tables of two starts apart, as the
serial starts over. With `[EMCIO]TOOL_DATABASE` open and the table unchanged,
task applies the whole list in one database transaction, with the loaded tool
it holds, and exports the table once, so the serial moves by one; otherwise,
or if any change is refused, nothing changes and the command fails with an
operator error naming the change. A changed table finishes the command as
`EMC_TASK_COMMAND_RESULT::STALE`, any other refusal as `ERROR`. A put sets
every field of the tool but its pocket and may add a tool; a delete may not
remove the loaded tool. Impossible values are refused: tool numbers below 1,
orientations outside 0 to 9, numbers that are not finite and comments of 40
bytes or more.

The file format is `src/emc/tooldata/tool_changes.hh`. Task removes the file
once it has handled the command; the sender removes it if the command is
dropped (`CANCELLED`). The command is accepted where
`EMC_TOOL_LOAD_TOOL_TABLE` is. The native server's `ApplyToolChanges` sends
it; G10, M6 and M61 keep their own paths.

Tests: `native/server/tests/grpc_live_tools.cc`, run by `ctest`.
