# Tool database storage

SQLite storage for the [tool database](../../docs/tool-database-design.md).
The same sources are built into LinuxCNC as `lib/libtooldatabase.a` by patch
0031; [`linuxcnc-patches/sources`](../../linuxcnc-patches/sources) lists where
they go in the tree. They use no LinuxCNC headers, so the module builds and is
tested here with only SQLite.

- Schema version 1: `meta`, `tools` and the one-row `spindle`. Write-ahead
  logging with `synchronous=FULL`; every commit increments `generation`.
- A database that fails to open, fails `quick_check` or cannot be written
  (a read-only file) is reported and never repaired or recreated. A new database appears complete or not at all.
- An additive migration raises `schema_version`. A breaking one first copies
  the database to `<name>.v<N>.db` and raises `min_reader_version`.
- A build that cannot read the database uses the newest copy it can. Its
  writes record a rollback sequence above every one seen so far. A build
  that can read the database restores the copy with the highest sequence,
  once, if that is above its own, and sets the database aside as
  `<name>.superseded.db`. A copy nobody wrote to is ignored.
- Other processes may open the database only read-only; a restore goes
  through SQLite in the open file.

```sh
cmake -S . -B build/tool-database -DLINUXCNC_GRPC_BUILD_SERVER=OFF
cmake --build build/tool-database --parallel
ctest --test-dir build/tool-database --output-on-failure
```
