# Tool database design

Status: in progress. The storage module is `native/tool-database/`, built
into LinuxCNC by patch 0031; task keeps its tools in it from patch 0032, and
clients change them through `ApplyToolChanges` from patch 0033.
A decision record; each patch specifies its own details.

## Problem

- A `CANON_TOOL_TABLE` row is a tool and a pocket at once; with
  `[EMCIO]RANDOM_TOOLCHANGER` the array index is the pocket, index 0 the
  spindle, and every change swaps rows and rewrites the file.
- There is one implicit magazine, no empty or unusable pocket, no tool
  without a pocket, and no stored tool location.
- A hand-editable file forces whole-file rewrites and code that only guards
  against edits by others.
- Clients have nowhere to keep data LinuxCNC does not act on.

## Decisions

**Storage.** SQLite linked into task, at `[EMCIO]TOOL_DATABASE`, WAL with
`synchronous=FULL`. Not `[EMCIO]DB_PROGRAM`: it keeps the row model and adds a
second writer.

**Single writer.** Task validates, commits, then publishes to the existing
shared-memory table. The interpreter, status and server keep reading that
table; `rs274ngc` is unchanged. The server may read the database read-only.

**Schema.**

| Table | Purpose |
| --- | --- |
| `meta` | Schema version, minimum reader version, generation counter. |
| `tools` | Number, geometry, wear, comment, optional pocket, extents. |
| `spindle` | The loaded tool, so "must exist" is a constraint. |
| `magazines` | Id, kind, pocket count, whether the ends are neighbours. |
| `pockets` | One row per pocket, so empty pockets exist; an `unusable` flag. |

Location is derived: loaded, in its pocket, or off the machine (no pocket).

**Typed column or attribute.** If LinuxCNC acts on a value it is a typed
column; if only clients read it, it goes in one opaque attributes blob per
tool, pocket and magazine. Task never parses it. It is capped at 64 KiB, written
with compare-and-set on a revision, and deleted with its row; only the
revision is published in status.

**Magazine kinds.** `fixed` (a tool owns its pocket) and `turret` (a station
may hold several tools) are designed now. `random` exists in the schema but is deferred, and task refuses
`RANDOM_TOOLCHANGER` at IO initialization; this may be revisited. A tool with
no pocket is a manual change. Existing `iocontrol` pins keep their meaning;
`tool-prep-magazine` and `tool-from-magazine` are added, 0 meaning manual.

**Room for random.** Adding random magazines later needs no breaking
migration. A tool's pocket is optional and updatable, so a swap is the loaded
tool plus two pocket updates in the one commit every change already makes.
Occupancy is checked by task, not a unique index. `tool-from-*` name where
the outgoing tool goes. An oversized tool that must keep its pocket needs one
flag, an additive column added then.
A task without random support refuses `M6` and `M61` for a tool in a random
magazine (only reachable after a rollback). With random support, `M61` stays
the recovery command for every kind: it declares the loaded tool without the
handshake, the tool leaves its pocket, and an outgoing tool with no certain
destination goes off the machine; pockets are then corrected with
`set_pocket`.

**Oversized tools.** A tool records how many neighbouring pockets it takes on
each side. Task derives blocked pockets and validates placement; clients set
only `unusable`.

**Loaded tool at restart.** `[EMCIO]RESTORE_LOADED_TOOL`, off by default. A
client may restore it instead; enable one.

**Rollback-safe versions.** The database outlives a system-image rollback.
Additive migrations leave the minimum reader version alone. A breaking
migration raises it and first copies the database to
`<name>.v<N>.db`. An older task that cannot read the database uses the newest
copy it can and raises an operator error. When the newer task returns, the
database written last wins.

**Migration.** The tool table file is imported once and never written again.
No existing machine has an automatic changer, so every tool becomes
off-machine and old pocket values are discarded.

**Whole-data access.** A consistent full read and an all-or-nothing apply of
many changes, so a client can export and re-import in its own file format.

**One client write interface.** Clients change tool data only through
`ApplyToolChanges(expected_generation, changes[])`. Each change is a oneof;
later kinds (pockets, magazines, renumbering, attributes) are new cases, not
new RPCs. The server always stages the list in a file under
`--tool-changes-directory` (written under a temporary name and renamed) and
sends `EMC_TOOL_APPLY_CHANGES` naming it. Task validates the whole list as
`G10` would (impossible values only), commits it in one transaction, with the
loaded tool task holds, and publishes once; any refusal applies nothing and
names the change.

**Outcome.** Task removes the staged file once it has handled the command,
applied or refused. The server removes it as well once the outcome is known
(task may lack the right to, or dropped the command) and leaves it while the
outcome is unknown, so a list task may still read is never taken away;
leftovers go at the next server start. The RPC answers OK with the new
generation, `ABORTED` when the generation is stale (found by the server or by
task, which reports `EMC_TASK_COMMAND_RESULT::STALE`), `FAILED_PRECONDITION`
when task refused or dropped the list, and `UNKNOWN` when the list was sent
but no report came in time or status was lost: the client reads status again.

**Generation.** `tool_table_generation` is upstream's
`EMC_TOOL_STAT::toolTableSerial` in its low 32 bits and
`EMC_TOOL_STAT::toolTableEpoch` in its high 32 bits. Task increments the serial
whenever the exported table changes, from any path, and draws the epoch at
random (1 to 2^31 - 1) when it starts, so a restart, which starts the serial
over, does not bring an earlier generation back (two starts share an epoch
with a chance of 1 in 2^31). An applied list publishes once, so the response's
generation is the expected one with the serial one above, which the client can
chain its next list against. The server reads the generation before the table,
so a client never sees a generation newer than the table. It is reported in
every mode; without a tool database `ApplyToolChanges` is refused anyway.

The database's own commit counter (meta `generation`) is not used: the exported
table also holds the spindle's entry, which a restart empties at the same
database generation and a tool change the database fails to record changes
without a commit, and a database that is not open has no counter at all.

## gRPC additions

- `ApplyToolChanges` with `put_tool` and `delete_tool` (0033); `SetTool` and
  `DeleteTool` are removed. Status: `tool_table_generation`.
- Messages: `Magazine`, `Pocket`, `PocketRef`, `ToolLocation`, `Attributes`.
- `ToolEntry`: magazine, extents, location, attributes revision.
- Status: magazines (one delta unit).
- `ToolChange` cases: `set_magazine`, `delete_magazine`, `set_pocket`,
  `renumber_tool`, attributes.
- A consistent whole-data read.

## Patch order

The design builds on upstream's `ToolTable`, backported ahead of the series.
0012 was dropped with the backport and 0007 (wear) was reworked onto
`ToolTable`, still at 0007; step 3 adds CRUD on `ToolTable` with the
database.

1. Rework 0007 (wear): drop its table-file writing code, with step 3.
2. New: storage module and version rules (0031, in 0012's former place).
3. Persist through the database, import, refuse `RANDOM_TOOLCHANGER`,
   README scope (0032).
4. Client write interface: `ApplyToolChanges`, put and delete (0033).
5. Loaded-tool restore setting.
6. Magazine model, schema version 2.
7. Magazine status and changes on the wire.
8. Turret.
9. Fixed-pocket carousel.
10. Whole-data read.
11. Attributes, schema version 3.
12. Random magazines (later).

## Open questions

1. To check against upstream source: does the interpreter, which reads
   `RANDOM_TOOLCHANGER` itself, need anything beyond the non-random layout?
   (The non-random loader takes `P0` rows as labels and a `T0` row as a real
   tool 0; import drops `T0` rows.)
2. Random magazines: pocket choice on unload, and oversized tools.
