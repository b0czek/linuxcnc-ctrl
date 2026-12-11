# Native gRPC architecture

`linuxcnc-grpc-server` is the transport boundary between one patched LinuxCNC
instance and remote applications. It owns the NML command, status, and error
channels, rs274 interpretation, HAL access, position history, scope shared
memory, and uploaded-program workspaces.

## Contract ownership

The protobuf files under `proto/` are the canonical wire contract.
`proto/linuxcnc/v1/linuxcnc.proto` is the aggregate entrypoint. Messages use
typed fields and oneofs.

Client implementations live outside this repository and consume the versioned
protobuf boundary. A wire change is complete when the canonical schema and
server implementation agree.

## Services and data planes

`MachineService` provides status snapshots and sparse deltas, command
execution, error events, and position-history configuration. A serialized NML
queue orders commands. Cancelling an RPC cancels only its wait, not a command
already accepted by LinuxCNC. The
[status delta boundaries](./status-delta-boundaries.md) define the minimum
atomic values carried by the status stream.

`IniService` returns the parsed active configuration. `ProgramService` accepts
bounded tar.zst uploads and publishes immutable workspaces after validation.
`HalService` provides topology, exact-width scalar access, subscriptions,
signals, metadata, live halcmd wiring commands, and server-owned remote
component proxies. A
`RunComponent` stream attaches to exactly one proxy, but one transport
connection may carry multiple independent streams. Proxies, values, pins,
parameters, and HAL links survive arbitrary disconnects; attachment generation
checks prevent queued work from a prior stream from mutating a reattached
proxy. `ScopeService` exposes unary
scope controls on the shared gRPC control plane and keeps shared-memory polling
outside realtime code. Scope capture and roll data use only WebSocket telemetry.

High-rate, read-only telemetry uses binary WebSocket routes on the shared
telemetry listener:

- `/v1/position-history`
- `/v1/hal-values/{token}`
- `/v1/scope/{token}`
- `/v1/program-preview?workspace_id=...&relative_path=...`

Each frame is a route-specific protobuf from
`proto/linuxcnc/v1/websocket.proto`. The stable position layout is ten
`float64` values in X, Y, Z, A, B, C, U, V, W, motion-type order. HAL `s64`
and `u64` values remain exact integers across the boundary.

## Endpoints and security

Reusable server TLS construction lives in
[`native/transport`](../native/transport/README.md). It owns external-key
references, the typed signer protocol and OpenSSL provider, credential lifetime,
and shared TLS policy. It is independent of daemon configuration and service
composition. The [daemon credential and lifecycle contract](../native/server/README.md#listener-credentials)
defines how both listeners consume it.

The default gRPC endpoint is `127.0.0.1:50051`; telemetry defaults to
`127.0.0.1:50052`. `--tls` protects both listeners with TLS 1.3 and one shared
identity; telemetry then uses `wss://`. `--mtls` requires verified client
certificates before every connection reaches route or attachment-token checks,
and is required for non-loopback listeners unless explicitly waived.
Plaintext requires the explicit development options described in the credential
contract. Optional `--health-endpoint=unix:/absolute/path` serves an HTTP
`GET /health` in a private directory, after public startup, reporting readiness
and the status poller's cached task state. It is owned by the same runtime
shutdown boundary. It exposes no application services and does not
change public TLS admission. The daemon has no machine lease or application
authorization layer; application policy belongs outside this repository.

Subscriber queues and workspace resources are bounded. Status watchers receive
sparse deltas after synchronization, preview batches are bounded, and scope
frames are coalesced for slow clients.
