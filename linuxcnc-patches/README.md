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
series before replacing any file, and refuses to remove patches implicitly.

Patch numbers are permanent identifiers, not positions:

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
- Python tool status and the interpreter's Python tool object
- Protobuf `ToolEntry.wearOffset`

Tool-table lines are limited to 510 characters. A longer line is refused
instead of being cut, and such a table is never saved over. A `G10`, M6 or M61
whose tool-table save fails is reported and aborts the program.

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

### 0012 — LinuxCNC-owned transactional tool CRUD

Adds NML commands to update part of a tool and to delete a tool. Task
validates the request against the changer, saves the table atomically
(fsync and rename, following symlinks) and only then publishes it. Random
changers address pockets directly and hold one tool per pocket; on other
changers the pocket number is a label that several tools may share.

- Requires a file-backed `[EMCIO]TOOL_TABLE`; `[EMCIO]DB_PROGRAM` is refused
  at startup, so upstream's `tests/tooldb` is skipped.
- A table with an invalid line does not load. Until a table loads, nothing
  saves over the file. A failed reload keeps the current table.
- A save is refused if the file changed since it was last loaded or saved.
- A refused edit or load fails only that command, with a reason.

Tests: `tool-table-load`, `tool-crud-refusal`, `tool-shared-pocket`.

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
`availability-mcodes-regressions`, `interp/g28.2`.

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

### 0034 — Pocket offsets for fixed-pocket tool changers

A fixed-pocket changer whose pockets sit at different positions (a lathe
turret, a gang slide, a fixed carousel) can give each pocket an offset:
`[EMCIO]POCKETS = N` and a `[POCKET_<n>]` section per pocket with
`X_OFFSET` to `W_OFFSET`, in machine units, X as a radius on a lathe. A
missing section or key is 0. Without `[POCKET_<n>]` sections nothing changes.

- G43, G43 H_n_, M6 and M61 apply the tool's geometry plus wear plus the
  offset of the pocket its tool-table `P` names (tool _n_'s for G43 H_n_),
  read from the table each time. G43.1 and G43.2 add no pocket offset; G49
  and T0 apply none. An aborted change drops it with the tool's offset, as
  0007 does.
- G10 L10 and L11 store the touched offset less the tool's pocket offset;
  G10 L1 stores the value given.
- The tool table, #5401-#5409 and #5430-#5438 hold each tool's own offsets;
  #5081-#5089 and `tool_offset` the whole applied offset.
- Status `pocket_offset` (NML `EMC_TASK_STAT::pocketOffset`, Python
  `stat.pocket_offset`, protobuf `TaskStat.pocket_offset`) is the pocket part
  of `tool_offset`, so a client can take it off.
- LinuxCNC does not start, with the reason, when a section names no pocket
  from 1 to `POCKETS`, holds an unknown or repeated key or a value that is
  not a number, or `POCKETS` is missing or `RANDOM_TOOLCHANGER = 1`. The
  native preview reads the same INI through the same interpreter and refuses
  it too.
- A tool whose `P` is past `POCKETS` would get no pocket offset. G43, G43
  H_n_, M6, M61 and G10 L10/L11 refuse it with the reason (M6 and M61 before
  the change), the tool update command refuses such a `P`, and a table
  holding one does not load, at startup or on reload.
- `read_pocket_offsets()` (`src/emc/rs274ngc/pocket_offsets.hh`) is the one
  reader of the offsets: the interpreter, task and the native server use it.
  The server publishes them as `IniSnapshot.pocket_offsets` (pocket 1 to
  `POCKETS`, nine axes, machine units; empty when none are set).
- Canon: `USE_TOOL_LENGTH_OFFSET` takes the pocket part as a second argument
  and `GET_EXTERNAL_TOOL_POCKET_OFFSET()` returns it; the Python `emccanon`
  call keeps one argument and applies no pocket part, so a remap calling it
  directly leaves `pocket_offset` at 0.

For integrators: copy each pocket's offset from the changer's documentation.
These are design values, so a tool moved to another pocket is roughly right
without measuring again; touch it off again where finish accuracy matters.

Tests: `interp/pocket-offsets`, `pocket-offsets-task`,
`pocket-offsets-refused`.

### 0037 — Put back the modes from before a program when it is over

A program could leave the operator in other modes than before cycle start.
Task now saves the modal state when it starts a program in AUTO (run, run from
a line, or the first single step; not Resume or further steps) and puts it
back when the program is over: after M2, M30, the end of the file or `%`,
and after an abort, an interpreter, motion or I/O error, E-stop and machine
off. A program that only sets modes therefore no longer leaves them set.

- Restored: G20/G21, plane, G90/G91, G90.1/G91.1, G7/G8, G93-G95 and F,
  G96 with its D limit, G97 and S for each spindle, G61/G61.1/G64 with P and
  Q, G98/G99 and G54-G59.3. Coordinate system offsets are never written.
  Cutter compensation always ends off.
- Not restored: M-code state (spindle, coolant, overrides, outputs), the
  motion mode, the tool length offset, G92, the G64 R planner type and
  switched kinematics. Nothing starts, stops or moves.
- A spindle still on when the program is over (an interpreter error, or a
  file that ends without M2 or M30) keeps the program's S and G96/G97;
  another speed would change how fast it turns. The other modes are restored.
- Every G95 feed (`G1`, `G2`, `G3`, `G38.n`) carries the spindle and the feed
  per revolution it follows, and motion applies them before it takes the move.
  So no G95 feed runs unsynchronized after a restore, an abort, E-stop,
  machine off or G33, all of which make motion forget the synchronization.
  Rapid moves no longer set it again. A feed that motion already is
  synchronized for changes nothing.
- A program can release the spindle (0018) that the restored G95 follows.
  Nothing is refused then, rapid moves work, and G95 feeds are refused until
  the spindle is back.
- The spindle of G95 is saved on its own, since G96 and G97 lines may name
  another one.
- Restore commands dropped by another abort are sent again until they are
  issued; a refused one never is.
- On a normal end the modes change once all queued motion is done. On an
  abort they change before `ON_ABORT_COMMAND`, which has the last word. No
  remap runs.
- M70-M73 work as before, but M72 and the M73 return no longer round F to 0.1
  and S to a whole number, or drop the D limit of G96.
- Run from a line sends the coordinate system, path control and feed mode at
  the start line. A G94 program started that way from G95 waited for the
  spindle forever.
- Interpreter-only users, such as a preview, never save and see no change.

Upstream `tests/statbuffer-g5x-abort` expects the coordinate system from
before the program after an abort; `tests/motion-logger/mountaindew` expects
the modes sent at its start line.

Tests: `restore-modes`, `interp/m72-exact`.
