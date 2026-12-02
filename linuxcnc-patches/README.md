# LinuxCNC patch series

`linuxcnc-ctrl` is purpose-built for LinuxCNC with the patches in this
directory. It is not compatible with an arbitrary stock LinuxCNC build.

## Baseline

The series is based on the LinuxCNC checkout currently used by this workspace:

- Repository: <https://github.com/LinuxCNC/linuxcnc>
- Revision: the commit recorded in [`base-revision`](./base-revision)
- Version line: LinuxCNC 2.10, tag `v2.10.0-pre2`

`base-revision` is the single source of truth used by the stack tooling and
CI. Patch files remain the reviewable source of truth in this repository, but
they are materialized into LinuxCNC as a linear Git history with exactly one
commit per patch. Changing the baseline requires rebasing and validating the
complete series.

## Continuous integration

Changes under `linuxcnc-patches/` or `linuxcnc-tests/` trigger the
[`LinuxCNC patch tests`](../.github/workflows/linuxcnc-patches.yml) workflow on
pushes and pull requests. The workflow materializes the complete series on the
pinned revision, builds a headless LinuxCNC in run-in-place mode, and runs the
regression suite with [`linuxcnc-tests/run.sh`](../linuxcnc-tests/run.sh),
which leaves out tests for features that are out of scope for this repository: GUIs
and GUI tools (`tests/build/ui`, `tests/glcanon`, `tests/pyvcp`,
`tests/tooledit`, `tests/ui-smoke`), older remote interfaces (`tests/halrmt`,
`tests/linuxcncrsh`, `tests/linuxcncrsh-tcp`) and tool database programs
(`tests/tooldb`).

## Tests

The regression tests for the patches live in
[`linuxcnc-tests/`](../linuxcnc-tests), not in the patches. Its layout mirrors
LinuxCNC's `tests/` directory. The patches only change upstream tests whose
expected output or setup they affect, and add `skip` files to upstream tests
for features this build refuses. Run both sets, without the out-of-scope
tests, against a run-in-place build of the patched LinuxCNC:

```sh
./linuxcnc-tests/run.sh /path/to/linuxcnc
```

Extra arguments go to LinuxCNC's `runtests`, for example `-p` to print the
output of failing tests. A single test still runs directly with
`scripts/runtests <test directory>` from the LinuxCNC checkout.

Tests that need files from the LinuxCNC tree find it through `$EMC2_HOME`,
which a run-in-place build sets to the LinuxCNC checkout.

## Applying the series

From a clean checkout of the baseline revision:

```sh
./linuxcnc-patches/apply.sh /path/to/linuxcnc
```

The script builds the complete series in a temporary worktree first, then
creates and checks out `linuxcnc-ctrl/patch-stack`. Every patch is applied with
`git am`, so `git log`, `git show`, rebase, revert, and bisect work normally.
It is safe to rerun for the exact stack, but refuses dirty, partial, stale, or
divergent checkouts.

CI and image builds use detached mode while retaining the same commit history:

```sh
./linuxcnc-patches/apply.sh --detach /path/to/linuxcnc
```

For a checkout produced by the former uncommitted workflow, `--adopt` is a
one-time migration. It succeeds only when the complete working tree exactly
matches a separately materialized series; it never absorbs extra changes:

```sh
./linuxcnc-patches/apply.sh --adopt /path/to/linuxcnc
```

If tracked patch files changed while a clean managed branch still contains an
older stack, rebuild it explicitly. The previous tip is retained under
`linuxcnc-ctrl/backups/`:

```sh
./linuxcnc-patches/apply.sh --rebuild /path/to/linuxcnc
```

## Developing the series

Follow the repository's
[`patch-linuxcnc` skill](../skills/patch-linuxcnc/SKILL.md) for the development,
finalization, and full-validation workflow. Keep each logical patch as one
commit on the managed branch and export commits with the repository tooling:

```sh
./linuxcnc-patches/refresh.sh /path/to/linuxcnc
```

`refresh.sh` requires a linear history rooted at `base-revision`, preserves
existing filenames by position, names newly appended patches from their commit
subjects, and replays the generated series before replacing any patch file. It
then normalizes the checked-out branch to those deterministic replayed commit
IDs, retaining its prior tip under `linuxcnc-ctrl/backups/` when the IDs
change. It refuses to remove patches implicitly.

Patch filenames begin with a four-digit sequence number. The filename order
and commit order must match. Numbers are permanent:

- A patch keeps its number for its whole life. The series is never renumbered.
- Removing a patch leaves a gap. Delete the patch file, and keep its entry in
  the patch inventory below with the heading struck through and a note saying
  when and why it was removed, so the inventory still records what was there.
- A removed patch's number is never reused. New patches take the number after
  the highest number the series has ever used, including removed patches.
  `refresh.sh` numbers an appended patch after the highest existing file, so
  check the inventory when the removed patch was the last one.

## Patch inventory

### 0001 — Export spindle speed feedback through spindle status

`spindle.N.speed-in` is already sampled by the motion controller into
`emcmotStatus.spindle_status[N].spindleSpeedIn`, but the value stops at the
motion/task boundary. Clients that only consume `EMC_STAT` therefore need a
second HAL connection solely to display actual spindle speed.

This patch adds `feedback` to `EMC_SPINDLE_STAT`, copies `spindleSpeedIn` into
it for every configured spindle, serializes it through NML, and exposes it as
`feedback` in the Python spindle status dictionary. The value is the signed
speed supplied to `spindle.N.speed-in`, converted from revolutions per second
to RPM to match the other spindle status speed fields.

The corresponding transport property is `motion.spindle[N].feedback`. Keeping
the feedback in spindle status gives GUI
and remote status consumers one coherent source without requiring direct HAL
access.

### 0002 — Expose interpreter coordinate data in task status

`EMC_TASK_STAT` already carries `g5x_offset` and `rotation_xy` for the
currently active coordinate system, but all other interpreter coordinate data
(G5x rotations, G28/G30 home positions, and the other eight G5x offsets) is
only reachable by syncing the RS274NGC parameter file or triggering a parameter
dump.

This patch adds the following fields to `EMC_TASK_STAT` and populates them
directly from the interpreter's parameter array every task status update:

- `g5x_offsets[9]` — all G5x coordinate system offsets (G54–G59.3)
- `g5x_rotations[9]` — all G5x XY rotation angles (G54–G59.3)
- `g28_position` — G28 home position
- `g30_position` — G30 home position

All pose values are in user units, consistent with the existing `g5x_offset`.
Index 0 of the arrays is G54, index 8 is G59.3. The fields are serialized
through NML and exposed in the Python `linuxcnc.stat` object as
`g5x_offsets`, `g5x_rotations`, `g28_position`, and `g30_position`.

The corresponding transport properties are `task.g5xOffsets[N]`,
`task.g5xRotations[N]`, `task.g28Position`, and `task.g30Position`.

### 0003 — Preserve G96/G97 modal state across task-mode switches

`Interp::synch()` is called on every MANUAL ↔ MDI task-mode transition and at
other interpreter synchronization points. It used to reset
`_setup.spindle_mode[s]` to `SPINDLE_MODE::CONSTANT_RPM` (G97) for every
spindle, even though the motion controller and canon layer retained the CSS
(G96) state. This made the interpreter model diverge from the actual machine
state, so the active-G-code display and subsequent MDI commands behaved as if
G97 were active.

This patch:

- Moves the default G97 initialization from `Interp::synch()` into
  `Interp::init()`, so all spindles start in CONSTANT_RPM at interpreter
  startup.
- Removes the unconditional reset in `Interp::synch()`, letting G96/G97
  survive task-mode switches and MDI command boundaries.
- Updates `Interp::convert_stop()` (M2/M30) to set
  `settings->spindle_mode[s] = SPINDLE_MODE::CONSTANT_RPM` after calling
  `SET_SPINDLE_MODE(s, 0)`, keeping the interpreter model consistent with
  canon when a program ends.
- Treats the interpreter's `css_maximum[s]` (the G96 `D` limit, which the
  G33/G76 pitch check reads) the same way: initialized in `Interp::init()`,
  preserved across `Interp::synch()`, and cleared by M2/M30. Canon keeps its
  own CSS limit across a mode switch, so resetting only the interpreter's copy
  would leave the two models disagreeing about the limit.

No new `EMC_STAT` fields or public transport fields are added.

### 0004 — Resumable Stop for active AUTO programs

Adds a dedicated `EMC_TASK_PLAN_STOP` command. Stop decelerates an active AUTO
program without clearing interpreter or motion queues, safely finishes
position-synchronized threading and rigid tapping, stops saved spindle and
coolant outputs, and restores them before Run, Resume, or Single Step continues
the program. The command is rejected when no AUTO program is active (the
interpreter is idle, also while task finishes an availability change or a tool
table edit); callers must issue `EMC_TASK_ABORT` explicitly when execution should be terminated.
Abort, E-stop, faults, mode changes, M0/M1, and Pause retain their existing
behavior.

Motion that cannot be interrupted part way runs to completion before Stop
reaches `STOPPED`:

- A position-synchronized move (`G33`, `G33.1`), together with the
  position-synchronized moves that follow it and continue the same spindle
  synchronization. Halting at the start of the next `G33` would leave the axis
  behind the turning spindle.
- A homing cycle queued from G-code with `G28.2`. Stop is accepted during it
  and stays in `STOPPING` until homing finishes.

An operation task has already handed to another subsystem also runs to its
end, as an M function runs to its completion signal on other controls, and
only then does Stop switch spindle and coolant off: a tool change or other
I/O controller command, and a user `M100`-`M199` program (patches 0013 and
0017 add executor requests and availability handshakes). These waits have no
timeout of their own; Abort, E-stop and Machine Off end them. While Stop is
`STOPPING`, and while a program is paused, `EMC_TASK_STAT.holdWait` (Python
`hold_wait`, protobuf `hold_wait`) names the operation the hold waits for.

`STOPPED` is reported only once the axes are at rest. While stopping, the
planner does not start a held move from rest, so a pending spindle at-speed
wait or a `G33` index search is not consumed while Stop has the spindle off.

Known limitation: position-synchronized threading (`G33`, `G33.1`, `G76`)
and rigid tapping always run on the trapezoidal planner, also when
`PLANNER_TYPE` selects the jerk-limited one, so they start and reverse
without jerk limiting. Their speed limit follows spindle feedback and drops
to zero while the spindle restarts after Stop or while a thread waits for its
index, and the jerk-limited (Ruckig) planner rejects a zero maximum speed.
Velocity-synchronized motion stays on the jerk-limited planner and uses
velocity control while its limit is zero. To be revisited with the Stop
rework.

The command is exposed as Python `command.program_stop()`, protobuf
`stop_program`, and `halui.program.stop`. Stop progress is
reported as `EMC_TASK_STOP_STATE` (`IDLE`, `STOPPING`, `STOPPED`, `STARTING`)
through Python `stop_state` and the task-status protobuf.

Resume, Run and Single Step from `STOPPED` restore spindle and coolant and
then wait, in `STARTING`, until every spindle that Stop switched off reports
at-speed before motion continues, so an interrupted feed or rapid never
restarts on a spindle that is still spinning up. An at-speed signal left over
from before the restore does not count: once the spindle has been seen not at
speed with its output on, task requires `spindle.N.at-speed` to drop and rise
again after the restore. A spindle whose at-speed has never read false (not
connected, or tied true) does not hold Resume. A second Stop, Abort, E-stop or
Machine Off end the wait. A next-feed at-speed wait that was pending before
Stop still holds after Resume, and a later `S` word change still arms one.
Resume or Run during a Stop leaves single-step mode entered by an earlier Step.
Setting the AUTO or MDI mode aborts the program, also when the mode does not
change, and so ends a Stop as Abort does.
Single Step from `STOPPED` continues the program; it never marks a program
that is still running as finished. With no motion queued (Stop during a dwell
or an M-code) motion is resumed instead and the interpreter steps the next
line.
Resume, Run and Single Step during `STOPPING` are refused with an operator
error, not remembered: the operator resumes once the machine has stopped.
A second Stop or a Pause during `STARTING` cancels the Resume: the program
returns to `STOPPED` with the restored outputs off. A spindle restored at commanded speed 0 does not
hold Resume; spindle override 0 still waits for at-speed.

While Stop waits for motion to come to rest, task issues only commands that
add to the motion queue. Spindle, coolant, I/O, dwell, tool-change and other
commands read behind the stopping motion run once, in program order, after
Resume, so an `M5` or `S` word after a thread is not undone by Resume's restore.

`STOPPED` also clears the planner's record of the current spindle
synchronization, so a `G33` that follows velocity-synchronized motion waits
for a fresh index after Resume instead of catching up the revolutions turned
during the Stop. Stop's spindle-off and spindle-on leave the at-speed and
spindle-state bookkeeping of later spindle commands untouched.

The `linuxcnc-tests/resumable-stop` LinuxCNC regressions run as four tests
(`general`, `threading`, `g76-stop`, `g76-step`) that share one driver, so they
run in parallel. With patches 0009 and 0011 they hold 42 scenarios with the
jerk-limited planner and five with the trapezoidal planner. They cover
Stop/Resume and Stop/Single-Step preserving the queued program, spindle and
coolant handling, the at-speed wait on Resume including a stale at-speed
signal, Pause while Resume is pending, Resume and Step refused while
stopping, Stop waiting for a running user M-code, Pause during an in-flight Step, Abort with an in-flight Step armed, Resume of a spindle restored at S0, commands queued behind a thread, `G33` threading including a chain of
`G33` moves and `G33`/`G95`/`G33`, `G33.1` rigid tapping, Stop during and after
an interrupted `G28.2`, and that `STOPPED` is never reported while moving.

### 0005 — Headless backend-only builds on top of `--disable-gui`

Upstream LinuxCNC provides the headless build itself through
`--disable-gui` and `--disable-manpages`. This patch adds what a backend-only
installation still needs on top of them. It no longer defines
`--enable-headless` or `--disable-build-manpages`.

- Without a GUI, Tcl is optional instead of skipped. When `tclConfig.sh` is
  found, the Tcl HAL and LinuxCNC bindings are built without Tk or Xinerama,
  and the Tcl runtime used by `haltcl`, `.tcl` HAL files, and `[HAL]TWOPASS` is
  installed. Tk, X11, and GL are never needed.
- Desktop menu entries are not installed.
- The launcher requires an explicit INI path, keeps its output on stdout and
  stderr when not attached to a terminal, and never runs `wish`. It still
  executes an external `[DISPLAY] DISPLAY` command.
- The Debian build profile `pkg.linuxcnc.headless` configures with
  `--disable-gui`, uses a backend-only package manifest, and drops the GUI
  build and runtime dependencies. The `nodoc` profile configures with
  `--disable-build-documentation --disable-manpages` and no longer needs
  `asciidoctor`.

A headless `make install` follows upstream's install rules, so it also
contains the sample configurations, `nc_files`, and some GUI-only helper
scripts; the Debian headless package leaves those out. With no options or
profiles, the existing GUI, documentation, manpage, and packaging behavior is
unchanged.

### 0006 — Ordered realtime component search path

Adds the trusted `HAL_RTMOD_PATH` runtime search path and the configure-time
`--with-extra-rtlib-dirs=DIR[:DIR...]` trust set. Ordinary realtime components
are resolved by name across the ordered path and the first regular-file match
is final, while the internal `rtapi` and `hal_lib` modules remain pinned to the
standard LinuxCNC realtime module directory. Invalid, relative, empty, and
unauthorized path configurations are rejected as a whole, and canonical path
checks prevent trusted-directory symlink escapes.

The shared resolver is used by `halcmd`, `halrmt`, userspace `rtapi_app`, shell
completion, and the setuid module helper. `linuxcnc` and `halrun` continue to
export `HAL_RTMOD_DIR` and only supply the standard `HAL_RTMOD_PATH` default
when the caller did not set one. No public transport changes are needed.

### 0007 — Native automatic tool wear offsets

Adds a separate nine-axis `wear_offset` to every tool record and extends tool
tables with `WX/WY/WZ/WA/WB/WC/WU/WV/WW`. `G10 L3` edits stored wear with
partial-axis semantics, while `G43` applies geometry plus wear. Built-in M6
and M61 activate the resulting combined offset automatically; G49 still
cancels compensation and same-block explicit G-codes take precedence. M6
decides whether a tool was loaded from the pocket it loaded, which the
interpreter resynchronises after an abort (as upstream `RETAIN_G43` does),
not from the last `T` word read.

Stored wear is available in interpreter parameters `#5430–#5438`, Python tool
status, and the interpreter Python tool object. On v2.10.0-pre2,
`#5401–#5409` hold the loaded tool's stored geometry and `#5081–#5089` the
applied offset (geometry plus wear), following upstream's split of those
parameters. The protobuf contract exposes `ToolEntry.wearOffset`, including
status deltas and partial `setTool` updates.

The automatic offset takes effect together with the tool: it travels with the
`EMC_TOOL_LOAD` or `EMC_TOOL_SET_NUMBER` message and task applies it when the
change completes, so an abort or E-stop during a change never leaves one
tool's offset applied with another tool loaded. M61 is refused under cutter
radius compensation, as M6 is.

The tool database protocol is v2.2. A tool-table line holds at most 510
characters before its newline. Loading, database replies, formatting, saving
and database notification refuse a longer line with an error instead of
cutting it; a table loaded with a refused line is not saved over until it is
reloaded without it, and an edit whose save or notification fails is rolled
back in memory. A `G10` whose save fails reports "tool N: offsets not stored,
tool table unchanged" and fails the command, so the program or MDI command
aborts. On a random toolchanger the table is saved after every M6 and
M61; if that save fails, the change is reported as an error ("tool table ...
not saved after the tool change") and the program aborts. The tools stay
swapped in memory, as they are on the machine, and the new tool's offset is
applied, but the file is unchanged and must be corrected before it is reloaded.
`linuxcnc-tests/tool-line-length-save` covers this. The G-code preview applies the same geometry-plus-wear offset
as the machine.

### 0008 — Tapered G76 drive lines and alternating infeed

Extends the RS274 G76 threading cycle with an optional X endpoint. X is the
normal final coordinate of the thread drive line and uses the interpreter's
existing G90/G91, coordinate-transform, and G7/G8 endpoint handling. Omitting X
retains the existing cylindrical cycle unchanged.

For an XZ drive line, every cutting and spring pass follows the programmed
taper. The synchronized path lead is increased geometrically so the axial Z
advance per spindle revolution remains the programmed P pitch. Compound infeed
offsets and E/L entry and exit tapers are constructed along the tapered drive
line, including their independently corrected synchronized leads. Interpreter
regressions cover external and internal threads, both taper directions,
absolute and incremental endpoints, radius and diameter modes, entry/exit
tapers in both Z directions, compound infeed, spring passes, and rejection of
Y endpoints. `G76.1` takes the same words as G76 and alternates roughing passes
across the final thread line; full-depth and spring passes remain centered, and
`Q0` keeps every pass on the centered line. A mirrored pass keeps its offset at
the start, which puts it on the other flank, but ends where the final pass ends,
so no pass cuts past the programmed Z. Status reports it as `G76`. `D` is
not accepted on either code, because upstream `master` uses it on G76 for a
spindle start angle. Both cylindrical and tapered alternating paths are
covered. No NML or public transport changes are required.

On v2.10.0-pre2 a tapered cycle passes upstream's synchronized-feed check:
every synchronized move of every pass (drive line, the feed in and angled move
of an entry taper, the angled move of an exit taper) is checked at its own lead
against the axis velocity limits, and in G96 at its own smallest radius.
Upstream's spindle-override hold covers all passes.

### 0009 — Safe G76 Stop clearance and two-stage Single Step

G76 marks each approach, synchronized cut, and particular clearance retract
with an internal pass ID. When Stop is requested during the cut or clearance,
the trajectory planner latches that pass and completes exactly its marked
retract before entering `STOPPED`, binding the target when it reaches motion
if necessary. This leaves the tool clear instead of cutting a groove at thread
depth, while ordinary G33, rigid tapping, and unrelated following rapids
retain their prior Stop boundaries. The clearance and the approach endpoint
are exact, non-blendable endpoints, so arc blending cannot trim them; with
later passes prequeued, the rapid back to the pass start therefore stops at
the approach point instead of rounding into the infeed. Synthetic blend arcs within a
synchronized cut inherit the pass owner, keeping Stop bound to that pass's
marked clearance.

Each generated cylindrical or tapered G76 pass is split into two Single Step
units. The first returns to the pass start and stops at the safe clearance
depth. The second performs
the infeed, synchronized thread, and marked clearance retract together. These
internal motion fences are active only while stepping, so uninterrupted
`AUTO_RUN` retains task readahead. Motion-level targeting preserves the same
safe-approach/infeed-thread-clearance sequence after Stop when later G76 passes
were already queued during normal `AUTO_RUN`; ordinary unmarked motion retains
source-line stepping. Twenty-five
runtime scenarios cover direct first passes, fresh and prequeued cylindrical
and tapered safe-approach/thread-clearance pairs, synchronized exit tapers,
arc-blend clearance endpoints, an unmarked post-G33 rapid, and repeated Stops
with deterministic cut-side timing near the cut/retract handoff. The internal
NML and motion fields add no public status or transport field.

On v2.10.0-pre2 the spindle-override lock that upstream issues before the first
G76 pass belongs to that pass's approach unit, so the first Single Step does
not stop after the lock alone. A Stop during plain `G33` threading still
finishes the synchronized run as patch 0004 describes; only G76 passes use the
marked clearance target.

### 0010 — Support for the native G-code preview

The native server records previews with its own implementation of LinuxCNC's
CANON API (`native/server/src/gcode/recording_canon.cc`). This patch adds what
that implementation needs inside LinuxCNC: the interpreter reports cutter
compensation being switched on and off through the existing canon calls, and
`tool_mmap_user()` is safe to call from several threads.

### 0011 — In-flight Single Step arming

`AUTO_STEP` is forwarded to motion while an AUTO program is already running.
The trajectory planner latches the active source block, or the active G76
approach or thread-plus-clearance unit supplied by patch 0009, and finishes it
before stopping at an exact boundary. As on most controls, when the end of the
active block is closer than the distance needed to stop from the current speed
(within the acceleration and, for the S-curve planner, jerk limits), Step stops
at the first later block end it can reach instead, and the planner lowers the
end speeds of the segments before that point so the machine never brakes
harder than its limits. During position-synchronized motion (`G33`) Step,
like Stop, ends at the end of the synchronized run, never between its moves,
which would leave the axis behind the spindle; when the run's next move is
queued after Step was armed, the stop moves to it. A blend already under way
when Step is armed is finished, so the earliest stop is the end of the segment
it blends into. A Step that is canceled
restores every segment it changed, including a stricter end condition (no
blend into a following `G33` or rapid) that motion queued later required.
Later motion remains queued and does not
begin, including when several following blocks or threading passes were
prequeued by readahead.

The temporary exact boundary is restored if Step is canceled by Resume, Stop or
Pause; Pause during an in-flight Step is an ordinary Pause. Motion's abort
also drops an armed Step, so the planner is not paused again afterwards; task's
second abort hides this today, so it guards a caller that aborts once. Existing paused source-line stepping and two-stage G76 stepping remain intact.
Runtime scenarios arm Step during an ordinary block with three later blocks
queued, at full speed among blocks shorter than the stopping distance (checking
the peak deceleration through HAL), and during an active G76 cut with later
passes queued, stepping on through the prequeued passes;
they are part of the resumable-stop tests described under patch 0004. During an
in-flight step, `single_stepping` reports the armed/active state while task and
motion remain unpaused; both paused flags become true only after motion reaches
the boundary.

### 0012 — LinuxCNC-owned transactional tool CRUD

Adds explicit NML commands for partial tool upserts and deletion. The task
process validates changer state, stages complete table snapshots, persists
file-backed tables through an fsync-and-rename save, and only then atomically
publishes the resulting mmap contents. Random changer pockets address their
exact mmap slots, while nonrandom loaded tools keep spindle slot zero
synchronized.

Remote CRUD supports LinuxCNC's native random and nonrandom table models for
file-backed configurations. Random support covers ATC-addressable pockets and
the spindle; it does not model off-machine tool inventory. This patched build
rejects `[EMCIO]DB_PROGRAM` during IO initialization and requires file-backed
`[EMCIO]TOOL_TABLE` configuration for managed tool data. The LinuxCNC tests
that need a database program (`tests/tooldb/*`, added upstream after the old
base) are therefore skipped. Saving keeps patch 0007's 510-character line limit
and its refusal to overwrite a table loaded with refused lines.

A tool-table file with an unrecognised line does not load at all, so no
partial table is ever published. At startup task reports "can't load tool
table ..." and runs with no tools; a failed reload keeps the previous table. In
both cases nothing saves over the file (G10, a random-changer M6, tool CRUD)
until a table loads successfully; a missing table file can still be created by
a save. A reload that is refused reports why and keeps the table in use. If the
refused file still matches that table, saves continue. Pocket numbers above the
changer limit are refused only on a random changer, where they address slots. On
a random changer a reload is also refused unless pocket 0 holds the tool in the
spindle, so a file left stale by a failed save cannot replace the real layout. CRLF line endings, whitespace-only lines and comment-only lines count as
blank. `linuxcnc-tests/tool-table-load` covers this.

A save replaces the table atomically and follows symbolic links, so a linked
table stays linked. LinuxCNC remembers the bytes it last loaded from or saved to
the configured file and refuses a save if the file now holds anything else,
including a file created after startup found none; reloading accepts the change.
A deleted file is created again. Only loading the configured file lifts a save
block. On a random changer, the first table to load after a failed startup sets
the spindle tool and `iocontrol.0.tool-number` from pocket 0.

A refused tool update, delete or table load tells the operator why and fails
only that command: spindle, coolant and an open program are unaffected.
`linuxcnc-tests/tool-crud-refusal` covers this.

Tool-table reload now preserves the live table when opening, parsing, or
validation fails. Read-only mmap clients detect inode replacement after a
LinuxCNC restart and remap under the same process lock used by all mmap
readers.

### 0013 — Composable executor standard glue

Adds transport-independent `executor_transact` and `executor_execute`
generators to LinuxCNC's curated Python `stdglue`. Machine configurations keep
ordinary, explicitly named remaps and pass an endpoint object into either
helper. `transact` owns cooperative waiting, timeout, release, and abort
cancellation while returning the terminal response for machine-specific
policy. `execute` adds the common policy that only a successful response
continues program execution. The default timeout is 10 seconds. A request
starts only after everything queued before it has finished, so in AUTO it
does not run ahead of earlier moves while the interpreter reads ahead. With
cutter radius compensation on the move before it is still held back, so both
helpers refuse a request then, as M54/M55 and tool changes are refused.

A request already started runs to its end when a resumable Stop (patch 0004)
or a Pause arrives, like any other M function: task keeps running the remap
that polls it while the program holds, reads nothing past it, and reports
`hold_wait` `EXECUTOR` meanwhile; in MDI an operation that finishes while paused
is reported done after Resume. Its timeout keeps counting, and a failure
or timeout while held ends the program as an execution error, which also
clears the Stop. A request that has not started yet starts after Resume.

The supplied `HalExecutor` endpoint adds namespaced request and response pins
to a HAL component provided and owned by the machine configuration. It neither
constructs the component nor calls `ready()`, allowing multiple endpoints and
machine-specific pins to share one component. HAL remains optional: an
integration regression exercises the same helpers with both the standard HAL
endpoint and an in-memory endpoint.

A Python remap generator that returns before its first `yield` ends normally,
as one that returns later does, so the helpers also work in the G-code
preview, where no request is made.

Python remap generators are closed during interpreter unwind so their
`finally` cleanup runs on task or operator abort. The regression also covers
success, raw failure handling, standard failure policy, timeout, stale
responses, monotonic request IDs, request release, cancellation, a request
read ahead of a running AUTO move, Stop and Pause during a request, a
timeout while stopping, and a request refused under cutter radius
compensation. Headless
installs now include the curated `stdglue`.

### 0014 — Publish modal CSS maximum in spindle status

Publishes the canonical G96 `D` limit through the existing
`EMC_SPINDLE_STAT.css_maximum` field when spindle mode changes. The value
survives M5 because it is modal state rather than a running-speed command, and
G97 clears it. Spindle `enabled` is now derived from the motion controller's
explicit on/off state instead of commanded speed, so a stopped spindle with a
nonzero CSS limit remains disabled and is not restarted by resumable Stop.

The `linuxcnc-tests/css-status` regression covers G96 while stopped, persistence across
M5, clearing on G97, and stopped-spindle enabled state. The patch exposes
`css_maximum` through Python spindle status; the canonical protobuf schema
already carries it, so no transport-contract change is required.

### 0015 — Pass spindle selectors to remaps

Adds `$` to the remap `argspec` grammar. When a remapped block includes a
spindle selector, named NGC parameters and Python keyword arguments receive it
as `spindle`; positional remaps receive it at the `$` position in the
argument specification. Omitting `$` omits the parameter, and each remap
retains responsibility for validating the spindle values it supports.
When `^` requires a positive spindle speed, `$` selects which spindle is
checked and supplied as `s`; omitting `$` preserves the spindle 0 default.

The `linuxcnc-tests/remap/dollar-argspec` regression covers omitted, numbered, and
all-spindle selectors through Python, named NGC, and positional NGC remaps,
plus selected-spindle behavior for `^`.

### 0016 — Motion joint-target preparation

Stages the entire inverse-kinematics target vector, forward-kinematics branch
flags, and cubic interpolation buffers before committing joint commands. Rejected
targets retain the previous branch flags; accepted targets publish the new flags. A failure at a later joint cannot
partially commit earlier targets. A small trajectory-planner helper resets an
axis planner at a stationary position while retaining its configured limits.
It also owns the motion-internal definition of joint release readiness, so
later availability code sees only blocked, draining, or ready states rather
than planner, interpolator, compensation, jog, homing, and probing internals.
This patch exposes no availability controls and builds independently of the
runtime feature.

`linuxcnc-tests/motion-target-preparation` compiles the production target-preparation
function with deterministic kinematics and the real cubic implementation. It
covers late invalid targets, interpolation failure, and no partial commitment.

### 0017 — Runtime joint and spindle availability

Adds runtime acquisition and release of individual joints and spindles, allowing
external hardware to hand physical resources to LinuxCNC and take them back.
Availability is separate from Machine On and amplifier enable: a resource must
be acquired before LinuxCNC can use it for ordinary motion or spindle commands.

Each resource opts in through `AVAILABILITY_CONTROL`. Spindle
`INITIAL_AVAILABILITY` selects whether Machine On acquires it; a controlled
joint always starts released and is acquired explicitly after Machine On.
`AVAILABILITY_TIMEOUT` limits the hardware handshake. HAL
`availability-request` and `availability-ack` pins coordinate the handoff;
additional pins expose availability, lifecycle state, and fault information.
NML and Python provide acquisition/release commands and status for application
control.

Releasing an availability-controlled joint freezes its motion-state position;
its raw HAL feedback pin remains live for diagnostics. Nonvolatile acquisition
checks that raw feedback still matches the held logical position within the
joint's existing `MIN_FERROR` tolerance. A mismatch faults the operation without
changing the held joint or Cartesian position. If the joint is unhomed,
acquisition treats hardware acknowledgment as an internal step, automatically
homes the joint, and reports AVAILABLE only after homing succeeds.
`VOLATILE_HOME` controls whether release invalidates that reference. Release
waits for queued, jog, joint interpolation, and compensation state to settle
before inhibiting outputs and completing the hardware handoff; global
`MOTION_INPOS` keeps upstream behavior.

Availability-controlled joints cannot define `HOME_SEQUENCE`; Home All skips
unavailable controlled joints and continues with its ordinary sequence.
Controlled joints are homed individually only by acquisition and reject user
HOME and UNHOME commands, so AVAILABLE implies a valid homed state.
Acquisition homing uses the home cycle LinuxCNC provides for `G28.2`: task
queues the joint home, waits in its homing state with the usual start timeout
(motion publishes the command number of the last home it started, so a home
that begins and ends between two task status reads counts as run; this also
applies to `G28.2` and is covered by `linuxcnc-tests/interp/g28.2/instant-home`),
and restores the task mode afterwards. Abort, E-stop and Machine Off cancel it
as they cancel a `G28.2`, and a resumable Stop (patch 0004) during it is
accepted and stays `STOPPING` until homing ends. A handshake waiting for its
hardware acknowledgment also runs to its end: Stop stays `STOPPING`, with
`hold_wait` `AVAILABILITY`, until the acknowledgment arrives (Abort ends the
wait). For an unhomed joint the acquisition home then starts only after
Resume. Once acknowledged, the home must start within
`AVAILABILITY_TIMEOUT`, not counting time paused or stopped; if it does not,
the trajectory mode is restored once Abort has cancelled the acquisition. A failed acquisition homing
reports the `G28.2` homing messages; the motion fault code is set as before.
Other resources can continue operating while a joint or spindle is released.
A released spindle counts as at speed, so its at-speed input, driven by its
external owner, does not hold the at-speed waits of the other spindles.
Coordinated and teleop motion are permitted only when inverse kinematics leaves
every unavailable joint at its held command position. Commands requiring an
unavailable spindle are rejected. Deliberately released joints do not block Run
or MDI solely because they are unhomed.

Direct API requests require an idle task, and only one acquisition or release
may be pending at a time. Abort cancels a pending operation; hardware handshake,
homing, or nonvolatile position-validation failures report a fault and inhibit
motion. Resources are managed independently, with no automatic pairing or
switching sequence. Patch 0018 adds the M54/M55 G-code interface to these
operations.

### 0018 — Standalone M54/M55 interface

Adds G-code commands for the runtime availability operations in patch 0017.
`M54` acquires a joint or spindle, and `M55` releases it. Programs can explicitly
hand resources to and from external hardware as part of an AUTO sequence or
through MDI.

Each command selects exactly one resource: `P` identifies a joint, and `$`
identifies a spindle. Selectors are zero-based integer indices, and the selected
resource must have availability control enabled. For example, `M54 P2` acquires
joint 2, while `M55 $0` releases spindle 0. Each command occupies its own block;
line numbers and comments are allowed, but other commands and parameter
assignments cannot share the block. Both are refused while cutter radius
compensation is on, because the compensation queue still holds the preceding
move, like other LinuxCNC codes that must wait for motion. Standalone validation uses the parser's
generic non-comment item count. The interpreter checks selector representation;
task and motion authoritatively validate configured resource topology and
availability ownership.

Execution waits for preceding work to finish before starting the handoff.
Acquisition then waits for hardware acknowledgment, homing if the joint is
unhomed, otherwise held-position validation, and normal task/interpreter
synchronization. Release waits for the resource to reach its released state.
Subsequent program blocks continue only after the operation completes
successfully; a fault stops execution. Abort cancels a pending operation through
the same runtime lifecycle as the direct API.

The commands use the configured availability policy and timeout for each
resource. They acquire and release resources independently, so the program
specifies the order of any multi-resource handoff. `REMAP` definitions can
replace either code with custom behavior and argument rules.

### 0019 — Concurrent individual joint homing

Positive individual joint HOME requests start that joint's existing homing
state machine without entering or modifying the global HOME ALL sequence
controller. Additional positive joints may therefore begin homing while other
individually requested joints remain active, and each publishes completion or
failure independently. Aggregate homing activity remains asserted until the
last joint finishes.

HOME ALL ordering and negative synchronized `HOME_SEQUENCE` groups retain the
global sequence controller. HOME ALL or a synchronized group cannot start
while independent homing is active, and independent requests cannot be mixed
into an active global sequence. Duplicate requests for an active joint are
rejected. An individual request is also refused while any other joint is
homing if either joint sets `HOME_IS_SHARED` or `HOME_IGNORE_LIMITS`: its home
input may be a shared switch or a limit chain that the other joint's motion
trips, latching a wrong home position. Such joints home one at a time when
homed individually; HOME ALL and synchronized `HOME_SEQUENCE` groups keep
upstream behavior. Homing modules export `get_home_is_exclusive()` for this
check (`homing.c` and both `homecomp.comp` variants). An abort or homing error affects only that joint during independent
homing, while sequence-controlled operations preserve their group-wide abort
behavior. No NML or protobuf interface changes are required.

On v2.10.0-pre2 an independently homed joint finishes upstream's bounded
homing return on its own, without waiting for other joints. A `G28.2` for one
joint completes when the aggregate homing status clears, so it also waits for
any other joint homing at the same time. Acquisition homing (patch 0017) and
independent user homing never overlap: each refuses to start while the other
is active.

### 0020 — Native lathe power jogging

Adds lathe-only HALUI power-feed and taper controls backed by native coupled
X/Z motion. Feed/rev is captured per held request, with live spindle feedback
and feed override. Both axes share acceleration and travel constraints.
Dedicated power-feed X/Z direction pins keep ordinary axis jogging separate.
Cancelled motion requires all direction buttons to release before rearming.
A `halui.power-feed.spindle` value too large for the command's spindle index
is sent as an invalid index, so motion refuses the jog. Like an ordinary
jog, a power jog stops just inside a soft limit (by 1e-6 machine units), so
motion does not report a teleop limit hit once the jog has ended.
Includes simulator coverage and HALUI pin documentation.

### 0021 — Cross-compile external HAL components

Adds explicit `halcompile` options for selecting a cross-tool prefix, sysroot,
compiler, relocatable linker, objdump, make executable, and
`Makefile.modinc`. Tool invocation uses an argument vector rather than a shell
command, so build paths are not interpreted as shell syntax. Explicit
compiler, linker, and objdump selections override the corresponding tools
derived from the cross prefix.

`Makefile.modinc` now uses configurable linker and objdump variables, uses
the configured include directory for native external components and the
corresponding directory in the supplied sysroot for cross builds. The sysroot
applies to realtime and userspace compilation and linking. With `--install`,
modules and userspace programs are installed below `DESTDIR` when it is set,
so packaging systems can stage the result, and below the sysroot otherwise.
`--install` with `--cross-prefix` requires `--sysroot`, so target binaries are
never installed into host directories.
Compiler paths, sysroot paths, and `Makefile.modinc` paths may contain spaces.
When cross-compiling from a run-in-place LinuxCNC checkout, pass `--modinc`
pointing to a `Makefile.modinc` configured for the installed target LinuxCNC;
the run-in-place file contains host checkout paths and is rejected with
`--sysroot`. The generated component Makefile includes its `Makefile.modinc` by absolute
path, because kbuild rereads it from inside the kernel tree. Cross builds
reject a `Makefile.modinc` without cross-compilation support for realtime and
userspace components alike. The kbuild recipe preserves paths containing
spaces when passing the compiler, kernel directory, module directory, and
symbol file to make. `--cc` and `--make` accept a command with arguments.
With no new options, native compilation retains the existing configured
compiler and standard `ld` and `objdump`, ignoring `LD`, `OBJDUMP` and
`SYSROOT` exported by a cross SDK environment. The accompanying regression test builds and
installs realtime and userspace components through argument-logging target
tool wrappers and checks that the target sysroot reaches compilation and
linking, and that installation honours `DESTDIR`. It also covers paths with
spaces and a kbuild build that rereads the component Makefile.

### ~~0022 — Raise HAL_NAME_LEN to 55~~

> **Removed** with the move to LinuxCNC v2.10.0-pre2. Upstream defines `HAL_NAME_LEN` as 55 there.
> The description below records what the patch did.

Raises the HAL name length from 47 to 55, the value LinuxCNC 2.10 uses, so
thread names with statistic suffixes and other long names fit. The name length
is part of the HAL shared-memory layout, so `HAL_VER` is bumped and mixed builds
refuse to attach. This patch is dropped when the series moves to a LinuxCNC base
that already has the longer names.

### 0023 — Native HAL thread period statistics

Each HAL thread measures its actual start-to-start interval, jitter, and
execution time inside the LinuxCNC scheduler and publishes them as read-only
HAL parameters such as `<thread>.period-max`, `<thread>.jitter-max`, and
`<thread>.missed`. The parameters are documented in the "HAL Thread
Parameters" section of `docs/src/hal/basic-hal.adoc` in the patched tree.

A writable `<thread>.stats-reset` parameter clears the statistics on the next
cycle; like `tmax`, it appears in `halcmd save` output. Initialization and
stopped intervals are not counted. Counts use signed 64-bit HAL parameters so
their decimal output can be read by existing statistics consumers. Thread names
of up to 41 characters receive statistics; a longer valid thread name still
creates its thread, without them, and logs a warning. The statistics code uses
`rtapi_limits.h`, so it also builds as a 64-bit kernel module; 32-bit kernels
are not supported.

Known limitation, shared with the existing thread `tmax` and `time` handling:
a failure while creating the parameters leaves a partially created thread.

### 0024 — Drop interrupted MDI call state on every interpreter reset

An MDI command whose remap or O-word call has to wait for its queue to drain
leaves task with continuation state that resumes the call once the queue is
empty. Only some abort paths cleared it: E-stop, machine off, a mode change
to MDI or AUTO and a drop out of the ON state reset the interpreter, which
unwinds the call, but kept the state. When the machine was back in MDI, task
resumed a call that no longer existed, which crashed milltask in
`Interp::execute_call()` for a Python remap and left an NGC remap's MDI command
hanging. Commands queued behind it also survived and ran after the machine was
re-enabled; they are now dropped.

`emcTaskAbort()` now runs `mdi_execute_abort()` after its interpreter reset.
`linuxcnc-tests/remap/mdi-remap-abort` interrupts a waiting NGC and Python remap with
each of these and with an abort followed by an `EMC_TASK_PLAN_INIT` once idle,
and checks that an MDI command queued behind it never runs and that MDI still
works.

This patch does not handle an `EMC_TASK_PLAN_INIT` that arrives during
active work; 0025 refuses that. The bug is present in plain v2.10.0-pre2; the
fix touches only upstream code paths.

### 0025 — Interpreter reset only on an idle machine

Upstream `EMC_TASK_PLAN_INIT` (`reset_interpreter()` in Python) re-initializes
the interpreter at once, whatever task is doing: it reloads the INI settings
and runs `RS274NGC_STARTUP_CODE`, so an MDI command, dwell, queued motion or
jog that is still running suddenly sees the startup modes.

Task now refuses the reset with an operator error unless the interpreter, task,
the MDI queue and motion are all at rest and no joint is homing or availability
change is in progress. The check runs in `emcTaskPlan()`, where task handles
the command, so no client can start work between the check and the reset.
Abort first, wait for the machine to stop, then reset. Right after startup task
is busy for a few cycles, and a reset sent then is refused too. A tool table
edit holds the interpreter until it is done, and only a reading interpreter or
an MDI call used to release that hold; task now releases it once it is idle,
so an edit does not leave an idle machine looking busy.

`linuxcnc-tests/task/interp-reset-requires-idle` checks that resets are refused during
an MDI move, a dwell and a jog without changing the modes, and accepted again
once the machine is idle, including after tool edits made while idle and
during an MDI move. The native server additionally refuses a reset while
a command it wrote earlier is still in progress, because task may not have
seen that command yet.

### 0026 — Identify the command an operator error rejects

`EMC_OPERATOR_ERROR` gains `command_serial`. While task plans or issues a new
command read from the command channel, operator errors it raises carry that
command's serial number. This includes the interpreter error for an MDI line
that fails when it is issued and errors that refuse a command while LinuxCNC
still reports it done, such as a mode switch during an AUTO program. Errors
raised elsewhere carry 0: program readahead, queued MDI and subroutine
continuation, execution of queued interpreter commands, motion and IO faults,
and operator messages relayed from the command channel. The configured
`ON_ABORT_COMMAND` also raises its errors with 0, because it runs after the
abort, machine-off, or E-stop that triggered it has taken effect. The field is
serialized through NML. Python's `error_channel.poll()` keeps its two-element
result.

The corresponding transport field is `LinuxCNCError.command_sequence`, which
lets the server resolve a refused command with LinuxCNC's own reason.
