# Native LinuxCNC gRPC server foundation

`linuxcnc-grpc-domain` contains transport-neutral C++20 building blocks for
the standalone daemon: serialized command coordination, typed status replay,
bounded position history, exact-width HAL values, secure program workspaces,
and exclusive/coalesced scope frames. These classes do not include Node,
protobuf, or gRPC headers.

With `LINUXCNC_GRPC_BUILD_WIRE=ON`, `linuxcnc-grpc-server` is a real listener:
it registers the generated `linuxcnc.v1` Machine, INI, Program, HAL, and Scope
services, enables standard gRPC health, optionally enables reflection, and
supports plaintext/TLS/mTLS credentials. The NML adapter mechanically maps all
command oneof cases except the [tool edits](#tool-table), including spindle
indices, operator messages, and immutable-workspace program opens. It publishes
the complete status surface extracted from the pinned LinuxCNC status
structures and emits typed task, trajectory, joint/axis/spindle, I/O, and
tool-table deltas. Live
CTest validation launches an isolated pinned-LinuxCNC simulation and exercises
real status, accepted/completed commands, sparse replay, MDI-backed packed
position deltas, workspace upload and rs274 parsing, exact 64-bit HAL values,
retained remote HAL proxies, and exclusive scope ownership. The harness refuses
to start when another LinuxCNC/HAL runtime exists and reclaims only the runtime
and NML resources it created.

`IniService.Read` returns the complete parsed active INI as section/key/value
entries, preserving repeated-key order and resolving includes through LinuxCNC's
parser. The daemon loads this immutable snapshot before binding its listeners.
Clients read once per session and query locally. There are no per-key RPCs,
typed conversion RPCs, or filename parameters. Disk edits require a new session.

## Post-GUI HAL

LinuxCNC leaves `[HAL] POSTGUI_HALFILE` and `POSTGUI_HALCMD` to the display
program, which runs them once its own HAL pins exist. When the daemon is the
display (`[DISPLAY] DISPLAY` starts it) and clients own the user-facing pins
through `RunComponent`, it runs them itself:

- Name the components the files connect with `--postgui-component=NAME`
  (repeatable) or `[HAL] POSTGUI_COMPONENT = NAME` (repeatable). Without a
  named component, nothing runs, and the daemon logs that the entries are
  ignored.
- Once every named component exists and is ready, the daemon runs each
  `POSTGUI_HALFILE` with `halcmd -i INI -f FILE` (`haltcl` for `.tcl`), then
  each `POSTGUI_HALCMD` with `halcmd`, split at whitespace as LinuxCNC's
  displays do. Relative file paths resolve
  against the INI's directory. It waits for the components without a time
  limit; a remote component may first appear long after startup.
- When a named component is created again, for example after a client
  destroys and recreates its remote component, the new component has no
  links, so the daemon runs the files again. A remote component that a client
  reattaches keeps its links and is not reloaded. Post-GUI files should
  therefore contain only commands that can run twice, such as `net` and
  `setp`.
- If `halcmd` fails, the daemon shuts down and exits with status 1, as a
  display whose post-GUI HAL fails ends its LinuxCNC session. `halcmd` output
  goes to the daemon's standard error.

## Live HAL commands

`HalService.RunCommands` changes HAL in the running LinuxCNC session with
halcmd, as typing the same lines into `halcmd` would. The changes last until
HAL is next started; the daemon writes no configuration file.

- Only `net`, `linkpp`, `linkps`, `linksp`, `unlinkp`, `newsig`, `delsig`,
  `setp`, `sets`, `loadrt`, `unloadrt`, `addf` and `delf` are accepted. The
  command must be a plain word, and `loadrt` and `unloadrt` take a plain
  module name, never a path. Programs (`loadusr`), files (`source`, `save`)
  and every other command are refused. Each line is one command, with no line
  continuation.
- If any line is refused, no line runs. Otherwise each line runs in its own
  `halcmd -i INI -f` process reading the line from standard input, so
  halcmd's quoting, comments and `$ENV` and `[SECTION]KEY` substitution from
  the active INI apply to the arguments. The batch stops at the first line
  that fails; each line's result carries halcmd's output and error text.
  Under uspace, `loadrt` asks the running `rtapi_app` to load the module, and
  `rtapi_app` writes the reason a load fails, such as `and2: already exists`,
  to its own output, the LinuxCNC log; halcmd reports only that the load
  failed.
- A line that takes longer than 30 seconds is terminated and fails. Batches
  run one at a time on their own thread, so a slow `loadrt` does not delay
  other HAL calls.
- The daemon logs every line it runs, with the client's address and the
  result, and every refused line, to standard error.
- The machine's state is not checked: commands run even while a program does.
  Changing the wiring of a moving machine is the client's responsibility.

## Tool table

Status reports the tool table as `linuxcnc.stat.tool_table` exports it, wear
offsets included; find a tool by its number, not its position. LinuxCNC keeps
the tools in its tool database (`[EMCIO]TOOL_DATABASE`); `loadToolTable` reads
it again.

`ApplyToolChanges` is the one way a client changes tools: a list of puts (add a
tool or replace all of its data) and deletes, applied in order, all or none.
`expected_generation` is the `tool_table_generation` the client's edits were
made against. The generation names one state of the table, changes with every
change from any source and does not repeat across LinuxCNC restarts; compare it
only for equality. The call answers:

- OK: applied. The response's `generation` is the table's as the list left it;
  a next list can be made against it without reading status.
- `ABORTED`: the table is no longer at `expected_generation`, whether the server
  or LinuxCNC found it; nothing changed. Read status again and redo the edits.
- `FAILED_PRECONDITION`: LinuxCNC refused the list (the message names the
  change and why), dropped it on an abort, or has no tool database; nothing
  changed.
- `UNKNOWN`: the list was sent, but no report of how it ended came in time or
  the status channel was lost. Read status again to see whether it was applied.
  A client's own cancel or a server shutdown after sending leaves the outcome
  unknown too.

The server stages each list as a file in `--tool-changes-directory` (default
`/var/lib/linuxcnc-grpc/tool-changes`), in which LinuxCNC must be able to read
and remove files. LinuxCNC removes the file once it has handled it; the server
removes it when the outcome is known and otherwise leaves it to LinuxCNC, or to
its next start. G-code (`G10`, `M6`, `M61`) keeps changing tools as before.

## Protobuf WebSocket data plane

Position-history configuration and clearing remain on `MachineService` through
`ConfigurePositionHistory` and `ClearPositionHistory`. Telemetry is published
on the shared `127.0.0.1:50052` listener by default; set
`--telemetry-endpoint=HOST:PORT` to change it. `--tls` protects both gRPC and
telemetry using TLS 1.3 and the same server identity; telemetry clients must use
`wss://`. `--mtls --tls-client-ca=PATH` additionally requires a verified client
certificate on every connection to either listener, before telemetry HTTP upgrade
or route/token handling. The [listener credential contract](#listener-credentials)
defines key selection and development plaintext opt-in.

The application protocol is server-to-client only. Client data messages close
the connection with WebSocket policy error 1008. Every binary WebSocket
message contains exactly one protobuf message from
`proto/linuxcnc/v1/websocket.proto`; the route determines its concrete type:

- `/v1/position-history` uses `PositionHistoryFrame`.
- `/v1/hal-values/{token}` uses `HalValueFrame`.
- `/v1/scope/{token}` uses `ScopeTelemetryFrame`.
- `/v1/program-preview?workspace_id=…&relative_path=…` uses
  `ProgramPreviewEvent`.

There is no custom header or top-level envelope. Position connections begin
with a replacement followed by deltas that only append. Points carry
contiguous sequences: the point at index `i` of a frame has sequence
`first_sequence + i`, and a delivered point never changes. Every frame carries
`oldest_sequence`, the oldest point the server still retains; capacity eviction
only advances it, and consumers drop their points before it. A clear,
reconfiguration, or a consumer whose cursor fell behind `oldest_sequence`
produces another replacement. Values retain the stable ten-double X, Y, Z, A,
B, C, U, V, W, motion-type layout.

HAL value telemetry uses the same attachment lifecycle as scope telemetry.
Create or update a subscription with `HalService.CreateValueSubscription` and
`UpdateValueSubscription`; both return its stable WebSocket path. At most one
WebSocket may be attached at a time. Configuration changes preserve the socket
and advance its revision; the first frame for each revision is a complete
replacement. A disconnect releases the attachment for 30 seconds, during which
the same path can reconnect. `DeleteValueSubscription` explicitly releases the
subscription.

HAL frames contain slot/value entries. An absent `HalScalar` marks a slot as
temporarily unavailable; `s64`, `u64`, revisions, and sequences remain exact
64-bit integers.

Scope status, configuration, run, stop, and trigger are unary `ScopeService`
RPCs on the shared gRPC control plane. Their response supplies a WebSocket
attachment path; capture and roll frames flow only over the shared telemetry
listener, which owns frame acknowledgement and backpressure.
Position history keeps its acquisition cadence while coalescing mutations into
50 ms delivery windows for viewers. A collinear sample extends the newest point
only until a read delivers that point; afterwards it starts a new point, so a
straight move adds about one point per delivery window. Client WebSocket
messages are forbidden on both telemetry routes.

The HAL service uses the pinned LinuxCNC HAL runtime for topology, exact
scalar reads/writes, signals, and server-owned remote components. Each
`RunComponent` stream creates or authenticates one retained proxy, activates it
with a complete client-owned state, and then exchanges sequenced updates and
sampled deltas. Transport loss, heartbeat timeout, and `DETACH` drive the
managed `<prefix>.online` pin low and apply optional typed disconnect
values without removing pins, parameters, or links. Only authenticated
`DESTROY` or daemon shutdown removes the native component. The scope service
loads `scope_rt` on first use when needed, attaches its sampling function to
the configured thread, and keeps shared-memory polling off the realtime path.
Each upload is one Zstandard-compressed tar archive and creates one immutable
workspace. Compressed chunks are spooled to bounded staging storage, safely
extracted synchronously by libarchive after upload EOF, and atomically published
only after validation succeeds. Errors and cancellation discard the entire
staged revision. One upload is admitted at a time, matching the single-machine
GUI workload without involving the serialized machine-command worker.

LinuxCNC's fixed program prefix is a server-owned symlink. Program Open
atomically exchanges it with a link to the selected immutable workspace; the
previous link and both workspace leases are retained until LinuxCNC accepts
the open, and the exchange is rolled back on failure. Active and interrupted
exchange links are recovered and pinned after daemon restart. Safety commands
therefore never wait for recursive workspace copying.

Workspace count, archive entries, upload metadata, and upload duration are
bounded by `--max-workspaces`, `--max-workspace-entries`,
`--max-upload-metadata`, and `--upload-timeout-seconds`, respectively. Byte
storage remains bounded by `--workspace-quota` and `--total-quota`. The GUI
sets a deadline within the upload timeout. Workspace expiry is fixed at publish
time, persists across restart, defaults to 24 hours, and is capped at 30 days.
The workspace root must be private to the daemon user and must not overlap the
active program path.

With wire generation disabled, CMake builds the transport-neutral domain
library without creating a server executable.

Wire generation is the default and requires the complete pinned LinuxCNC NML,
rs274, HAL, and scope integrations. Pass `-DLINUXCNC_GRPC_BUILD_WIRE=OFF` for
an explicit domain-only build.

## Listener credentials

Provide `--tls --tls-certificate=PATH` with exactly one key source:

- `--tls-private-key=PATH` deliberately selects a PEM private-key file.
- `--tls-external-key-reference=PATH --tls-provider-module=ABSOLUTE_PATH`
  selects a public external-key reference and the installed OpenSSL provider
  module. The reference format and typed signer protocol belong to
  [`native/transport`](../transport/README.md). An external reference is never
  interpreted as a file private key, and failed provider loading or signing
  never falls back to file keys or plaintext.

Built against gRPC older than 1.80, a gRPC listener with a file key also
accepts TLS 1.2 (see [`native/transport`](../transport/README.md)).
The certificate chain and client trust roots (`--tls-client-ca=PATH`) are PEM
files. `--mtls` requires both `--tls` and client roots, and client roots require
`--mtls`. Non-loopback listeners require `--mtls`; server-authenticated TLS
without client certificates on a network address is a deliberate opt-in with
`--allow-anonymous`. TLS secures both listeners with one identity; there is no
independently plaintext telemetry option. The TLS policy and signer deadline
are defined by [`native/transport`](../transport/README.md).
Certificate, key, and provider configuration errors occur before either listener
binds.

Credentials load once at startup, before any SSL context, gRPC initialization,
or worker thread, because the transport installs process-wide gRPC TLS defaults.
Outbound TLS clients therefore belong in another process. Shutdown closes all
pending and upgraded telemetry sessions and drains their handlers before
releasing SSL contexts, then releases gRPC and credentials.

Telemetry admits at most 16 connections, including pending handshakes. Both
listeners abandon handshakes after `kServerHandshakeTimeout` (five seconds);
for telemetry this covers TLS and the WebSocket upgrade. Sessions run on an
isolated pool with one thread per admitted connection, so blocking signer calls
never run on the accept thread and handshakes waiting for a signer cannot stall
sessions that are streaming. The transport's signer deadline limits how long a
slow signer can hold a pool thread. Established writes retain their five-second
deadline and route-specific bounded queues. TLS authentication supplements the existing
HAL/scope attachment tokens; it does not replace their checks.

Plaintext is an explicit development choice: `--allow-plaintext` permits loopback
WS/gRPC, and `--allow-plaintext-non-loopback` permits unsafe development binds.
Without `--tls` or one of these development options, startup fails. Default
addresses remain loopback. For example, a file-key mutual-TLS daemon uses:

```sh
linuxcnc-grpc-server --ini=/etc/linuxcnc/machine.ini --nml=/etc/linuxcnc/machine.nml \
  --tls --mtls --tls-certificate=/etc/linuxcnc/server-chain.pem \
  --tls-private-key=/etc/linuxcnc/server-key.pem --tls-client-ca=/etc/linuxcnc/client-roots.pem
```

For local process readiness and machine state, `--health-endpoint=unix:/absolute/path`
enables a separate plaintext Unix-domain HTTP/1.1 listener, disabled by default. TCP, abstract
Unix sockets, relative paths, URI queries/escapes, and non-normalized paths are
rejected. Create its parent directory first, owned by the daemon user with no
group/other permissions (for example, mode 0700), and run one daemon per
endpoint. Startup removes an existing socket only when a nonblocking connection
probe returns `ECONNREFUSED`, recovering a socket left by a crash or forced
termination. Live listeners, symlinks, non-sockets, and unsafe parents cause
startup to fail without removing the occupied path.

The listener answers only `GET /health` (a query string is ignored); other
paths return 404 and other methods 405. It serves no gRPC and no application
services. The reply is one JSON object, sent with `200` while the server is
serving. Once shutdown starts the listener stops accepting; a request that
races shutdown gets `503`:

```json
{"version":1,"serving":true,"machine":{"available":true,"age_ms":7,
 "task_state":4,"interp_state":1,"in_position":true,"ini":"/etc/linuxcnc/machine.ini"}}
```

`machine` comes from the status poller's cache, so a request never touches
NML. `available` is false, with no other machine fields, until the first status
arrives, whenever the NML status channel is stale or disconnected, and once the
last new `EMC_STAT` is older than 500 ms (or five status periods, if longer).
Task publishes every cycle, so a stopped task reads as unavailable within that
limit. `age_ms` is the time since the poller last saw a new `EMC_STAT`, and
stays below the status period while task runs. `task_state` and `interp_state` are the
LinuxCNC `EMC_TASK_STATE` (1 ESTOP to 4 ON) and `EMC_TASK_INTERP` (1 IDLE to 4
WAITING) values.

Requests are served one at a time. Each request head is limited to 1 KiB, and
the whole exchange to 250 ms however slowly the client sends, so one stalled
client delays the next request, and shutdown, by at most that long.
`ServerRuntime` starts local health only after the public
listeners are ready and marks it non-serving and stops admission at the start
of shutdown. Normal finalization removes only the originally bound socket
inode, preserving any replacement path and permitting restart. Public gRPC
health retains its existing TLS/mTLS admission. For `unix:` endpoints,
`linuxcnc-grpc-health-check` sends `GET /health` and succeeds only on a
complete `200` reply reporting `"serving":true`, within two seconds:

```sh
linuxcnc-grpc-health-check unix:/run/linuxcnc-grpc/health.sock
curl --unix-socket /run/linuxcnc-grpc/health.sock http://localhost/health
```

The socket's private directory supplies local access control; local health
does not authorize access to application services.

CMake prefers `find_package(linuxcnc-transport CONFIG)` and the installed
`linuxcnc::transport-grpc` target. Standalone source builds fall back to the
adjacent transport tree, with its tests disabled locally in that fallback.
No root build/test setting is changed. Reflection is available only when the
gRPC reflection library is installed; requesting `--reflection` in a build
without it fails before either listener binds.

The real listener boundary suite can run without LinuxCNC libraries:

```sh
cmake -S native/server -B build/listeners \
  -DLINUXCNC_GRPC_BUILD_WIRE=OFF -DLINUXCNC_GRPC_ENABLE_NML=OFF \
  -DLINUXCNC_GRPC_BUILD_TESTS=ON -DLINUXCNC_GRPC_BUILD_LISTENER_TESTS=ON \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build/listeners --parallel
ctest --test-dir build/listeners --output-on-failure
```

It requires Python `cryptography` and uses ephemeral P-384 keys in memory/memfd.
It executes the production credential loader, TLS provider, telemetry sessions,
and gRPC TLS listener: both key modes must deliver encrypted protobuf frames,
reject plaintext/TLS 1.2/missing or unknown client certificates, retain token
exclusivity, expire incomplete handshakes, and stop with open connections.
Invalid key choices, malformed external inputs, and network health endpoints
must leave both public ports unbound. A separate runtime boundary suite executes
real Unix health RPCs, checks command isolation, and verifies recovery after
`SIGKILL`, rejection of live listeners and unsafe paths, and cleanup that
preserves replacement sockets.
The transport package owns detailed signer/protocol and resumption-failure tests.
Without the optional LinuxCNC integrations, scope attachment and program
interpretation remain unavailable; full runtime tests require a built checkout.

## Native code quality

Formatting and static analysis are pinned to Clang 21. Install
`clang-format-21`, `clang-tidy-21`, and `run-clang-tidy-21`, then run the
formatting workflow from the repository root:

```sh
./scripts/native-format.sh format
./scripts/native-format.sh check
```

Clang-Tidy consumes a CMake compilation database, so configure and build the
same feature set that you want to analyze before invoking it. For example, the
domain-only workflow is:

```sh
cmake -S . -B build/native-grpc \
  -DLINUXCNC_GRPC_BUILD_WIRE=OFF \
  -DLINUXCNC_GRPC_ENABLE_NML=OFF \
  -DLINUXCNC_GRPC_BUILD_TESTS=ON \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build build/native-grpc --parallel
./scripts/native-lint.sh build/native-grpc
ctest --test-dir build/native-grpc --output-on-failure
```

For full runtime coverage, configure a second build with
`LINUXCNC_GRPC_ENABLE_NML=ON` and `LINUXCNC_ROOT` set to the built, pinned
LinuxCNC checkout, again exporting the compilation database. The lint wrapper
only selects repository-owned files below `native/server`; generated
protobuf/gRPC sources, the LinuxCNC checkout, system headers, caches, and build
trees remain outside the analysis pipeline.

Wire builds also install `linuxcnc-grpc-health-check`. It calls the standard
gRPC health service at `127.0.0.1:50051` by default, or at the endpoint passed
as its first argument, and exits nonzero unless the server reports `SERVING`.
For a `unix:` endpoint it checks the local HTTP health endpoint described
above instead, and the TLS options below do not apply.
For TLS, pass `--tls-ca=PATH`; mTLS additionally accepts
`--tls-certificate=PATH` and `--tls-private-key=PATH`. The equivalent
`LINUXCNC_GRPC_TLS_CA`, `LINUXCNC_GRPC_TLS_CERT`, and
`LINUXCNC_GRPC_TLS_KEY` environment variables are read automatically, so the
Docker health check inherits the same client credentials as the container.
Use `--tls-server-name=NAME` or `LINUXCNC_GRPC_TLS_SERVER_NAME` when the
certificate identity differs from the health-check endpoint.

## Program preview WebSocket stream

Program preview is a finite WebSocket stream for any safe uploaded workspace
entry, whether or not LinuxCNC has loaded it. A successful stream contains zero or more
coalesced `progress` events and ordered, nonempty `batch` events, followed by
exactly one terminal `summary`. The summary carries the authoritative extents
and total operation count. An `error` event is terminal for an interpreter
failure.

Each batch contains at most `--gcode-batch-size` operations (128 by default).
The final partial batch is sent before the summary. The server retains at most
two encoded batches ahead of the active write, so a slow client applies
backpressure to the serialized interpreter instead of growing an unbounded
preview in daemon memory. Progress may be coalesced under load; operation
batches are never coalesced or discarded.

The preview does not know where the machine will be when the program starts.
Each configured X, Y and Z axis starts unknown and stays unknown until a
motion gives it a position: a bare `G30`, for example, first moves to an
unknown intermediate point and then to the known stored position, and a first
`G0 X50` leaves Y and Z unknown. Other axes start at 0. A position value the
preview does not know is sent as NaN; no other value is ever NaN, and
infinity is an error. Extents cover known positions only; an axis with no
known position spans 0.

Batches are held back until every configured X, Y and Z axis is known, or
until the program ends. Some programs need a known start: LinuxCNC refuses to
read the current position (`#5420`-`#5428`) while it is not a number, and an
arc, NURBS spline or inverse-time (G93) feed issued before the position is
known would have an unknown centre, control point or feed rate. When the
interpreter fails or such a motion appears before any batch was sent, the
program is interpreted again from 0 on every axis, as LinuxCNC previews have
traditionally assumed.

G41/G42 and G40 are relayed as ordered
`CUTTER_COMPENSATION_CHANGE` operations. Clients can track the `OFF`, `LEFT`,
or `RIGHT` mode and style the following compensated tool-center path
independently.

Clients should append `batch.operations` as events arrive and use the summary
to finalize camera fitting or other whole-program state. Cancelling or closing
the WebSocket stops interpretation at the next interpreter-step boundary, releases
the workspace lease, and does not emit a success summary.
