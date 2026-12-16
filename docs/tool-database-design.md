# Tool database design

Status: in progress. The storage module is `native/tool-database/`, built
into LinuxCNC by patch 0031; task keeps its tools in it from patch 0032.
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
Large writes reach task as a staged file named by a small NML command.

## gRPC additions

- Messages: `Magazine`, `Pocket`, `PocketRef`, `ToolLocation`, `Attributes`.
- `ToolEntry`: magazine, extents, location, attributes revision.
- Status: magazines (one delta unit), tool data generation.
- Commands: `set_magazine`, `delete_magazine`, `set_pocket`, `renumber_tool`.
  `SetTool` and `DeleteTool` are unchanged.
- `ToolDataService`: `Read`, `Apply`, `GetAttributes`, `SetAttributes`.

## Patch order

The design builds on upstream's `ToolTable`, backported ahead of the series.
0012 was dropped with the backport and 0007 (wear) was reworked onto
`ToolTable`, still at 0007; step 3 adds CRUD on `ToolTable` with the
database.

1. Rework 0007 (wear): drop its table-file writing code, with step 3.
2. New: storage module and version rules (0031, in 0012's former place).
3. Persist through the database, import, refuse `RANDOM_TOOLCHANGER`,
   README scope (0032). Tool update and delete commands wait for the
   client write interface.
4. Loaded-tool restore setting.
5. Magazine model, schema version 2.
6. Magazine status and commands on the wire.
7. Turret.
8. Fixed-pocket carousel.
9. Whole-data read and apply.
10. Attributes, schema version 3.
11. Random magazines (later).

## Open questions

1. To check against upstream source: does the interpreter, which reads
   `RANDOM_TOOLCHANGER` itself, need anything beyond the non-random layout?
   (The non-random loader takes `P0` rows as labels and a `T0` row as a real
   tool 0; import drops `T0` rows.)
2. Random magazines: pocket choice on unload, and oversized tools.
