# Planning

Working document for design decisions, the protocol spec, milestones, and open questions. The README is the public face of the project; this file is the scratchpad.

---

## 1. Language decision: C++ (C++23 mode)

**Options considered:** C, C++20, Rust, Go.

**Chosen: C++ compiled as C++23, using raw POSIX sockets.** The code is written in a C++20 style; C++23 mode is there for `std::expected` (see the decision log). The table compares C++20 because that was the baseline when the choice was made.

| | C | C++20 | Rust | Go |
|---|---|---|---|---|
| Industry fit (game networking) | Good | **Best** | Growing | Weak |
| Fit for general SWE/systems roles | Good | Good | Good | Good (backend) |
| Exposure to raw OS APIs (sockets, `fork`, `pipe`, `poll`) | Direct | **Direct**: same syscalls, called from C++ | Via `libc`/`nix` crates | Mostly hidden by the runtime |
| Time spent on non-networking plumbing | High: hand-rolled containers, strings, error handling | Low: STL, RAII | Low | Low |
| Interop with raylib | Native | Native (C library) | Bindings | Bindings |

Reasoning:
- **C++ still calls the C APIs.** `socket()`, `recvfrom()`, `poll()`, `fork()`, `pipe()`, and `waitpid()` are the same calls from C++. Nothing about the systems knowledge gets hidden. C++ adds RAII so file descriptors close themselves, `std::span`/`std::byte` for safe buffer handling, and real containers.
- **Pure C costs time without adding signal.** Hand-writing a hash map for the lobby registry or a ring buffer for packet history doesn't say anything new about networking. The interesting code is the protocol, and C++ lets more of the time go there.
- **Go hides too much.** Goroutines and the runtime's netpoller abstract away the event loop, and the event loop is one of the things this project is meant to show.
- **Rust** would be a fine choice. It's ruled out only because C++ is the de facto language for game networking and reads well for both audiences.

**Ground rules to keep it "low-level":**
- No ENet, asio, or Boost.Asio. Plain sockets plus `poll()`.
- No exceptions on the hot path. Use `std::expected` or error codes for I/O results.
- Wrap file descriptors in a small RAII `Socket`/`Fd` class. Don't hide the syscalls behind deep abstractions.
- Explicit byte-level serialization with a `BufferWriter`/`BufferReader`. No `memcpy` of structs onto the wire, because of padding and endianness.

### Where `fork`, `pipe`, and signals come in

These fit the project naturally; they aren't shoehorned in:
1. **`netlab` test harness**: a small C++ program that `fork()`s and `exec()`s one matchmaker and N headless clients, captures each child's stdout/stderr through `pipe()`s, multiplexes them with `poll()` into one prefixed log, and uses `kill()`/`waitpid()` to script failures. For example, `SIGKILL` the host at t=10s to test host-drop handling and migration.
2. **Self-pipe trick** in the matchmaker: a `SIGINT`/`SIGTERM` handler writes one byte to a pipe that `poll()` is watching, so shutdown is clean and nothing unsafe runs inside the handler.
3. **Non-blocking I/O and `poll()`**: a single-threaded event loop drives both executables, with no thread per connection.

---

## 2. Architecture

### 2.1 Layers

The code is split into layers. Each layer depends only on the layers below it.

```
┌──────────────────────────────────────────────────────────────┐
│ Apps       matchmaker        peer_client          netlab     │
├──────────────────────────────────────────────────────────────┤
│ Game       LobbyModel · Simulation · Interpolator            │  ← peer_client only
├──────────────────────────────────────────────────────────────┤
│ Protocol   message structs + encode/decode                   │
├──────────────────────────────────────────────────────────────┤
│ Transport  Endpoint · Connection · reliability · NetSim      │
├──────────────────────────────────────────────────────────────┤
│ Wire       BufferWriter/Reader · PacketHeader · seq math     │
├──────────────────────────────────────────────────────────────┤
│ Platform   Fd · UdpSocket · Address · Poller · SignalPipe ·  │
│            Clock                                             │
└──────────────────────────────────────────────────────────────┘
```

**Rules**
- **Only Platform makes system calls.** Everything above it can be tested without real sockets.
- **Transport doesn't know what messages mean.** It moves byte payloads on a channel (`Reliable` or `Unreliable`) and handles acks, resends, RTT, heartbeats, and timeouts.
- **Simulation is pure.** It has the form `WorldState step(const WorldState&, const Inputs&, float dt)`, with no I/O and no clock, so it's deterministic and easy to unit-test.
- **The UI never touches the network.** It reads models and emits `UiAction`s. In `--headless` mode, scripted or stdin-driven actions replace the UI, which is how tests and `netlab` drive the client.
- **Time is injected.** Use `Clock` everywhere (with `FakeClock` in tests). Timeouts, resends, and NetSim delays can then be tested without sleeping.

### 2.2 Parts

#### Platform (`src/platform/`)
| Type | Responsibility |
|---|---|
| `Fd` | Move-only RAII owner of a file descriptor. Calls `close()` in its destructor. |
| `UdpSocket` | `bind`, non-blocking mode, `send_to`/`recv_from`. Returns `std::expected<size_t, Errno>`. |
| `Address` | IPv4 `sockaddr_in` wrapper: parse, `to_string`, equality, and hash (used as a map key). |
| `Poller` | Thin wrapper over `poll()`: register fds, wait with a timeout, report which fds are ready. |
| `SignalPipe` | Self-pipe trick: a `SIGINT`/`SIGTERM` handler writes one byte, and the read end sits in the `Poller`. |
| `Clock` / `FakeClock` | Monotonic time in microseconds. Tests can step it forward by hand. |

#### Wire (`src/wire/`)
| Type | Responsibility |
|---|---|
| `BufferWriter` / `BufferReader` | Bounds-checked big-endian `u8`/`u16`/`u32`/`i16`, length-prefixed strings, and quantized floats. A read past the end returns an error and never reads out of bounds. |
| `PacketHeader` | Encodes and decodes the 12-byte header from §3. |
| `seq.hpp` | `seq_greater_than()` and `seq_diff()` with wraparound (RFC 1982). |

#### Transport (`src/transport/`)
| Type | Responsibility |
|---|---|
| `Connection` | All per-peer state: outgoing seq, incoming `ack`/`ack_bits` window, a ring buffer of sent packets (for RTT and for tracking which reliable messages each packet carried), the reliable send queue, receive-side dedupe and ordering, the RTT estimator, `last_heard`, and a state (`Connecting → Connected → Closed/TimedOut`). |
| `Endpoint` | Owns one `UdpSocket` and a `map<Address, Connection>`. API: `send(addr, channel, bytes)`, `send_raw(addr, bytes)` for connectionless traffic (matchmaker and `PUNCH`), `receive_all()`, `update(now)`. It produces `Event`s: `Connected`, `Message{from, channel, bytes}`, and `Disconnected{reason}`. |
| `NetSim` | Sits between `Endpoint` and `UdpSocket`. Drops, delays, jitters, duplicates, and reorders packets according to a config. Everything above it is unaware of it. |

Channels:
- **Reliable:** ordered, delivered exactly once. Each payload starts with a 2-byte message ID used for dedupe and ordering. A resent message goes out in a new packet with a new seq.
- **Unreliable:** sequenced. Anything older than the newest payload already seen is dropped.

For the MVP, each packet carries one message. Packing several messages into one packet is a later optimization.

#### Protocol (`src/protocol/`)
| Type | Responsibility |
|---|---|
| `MessageType` | `u8` enum covering every message in §3 |
| Message structs | One plain struct per message: `ChatMsg`, `Snapshot`, `JoinLobby`, and so on |
| `codec` | `encode(const T&, BufferWriter&)` and `decode(BufferReader&) → std::expected<AnyMessage, DecodeError>`, where `AnyMessage` is a `std::variant` |

The matchmaker and the client share this layer, which makes it the fuzzing target.

#### Matchmaker app (`src/matchmaker/`)
| Type | Responsibility |
|---|---|
| `LobbyRegistry` | Maps `lobby_id` to `Lobby{name, host_public, host_private, max, count, locked, password_hash, last_heartbeat}`. Supports search, pagination, and an expiry sweep. |
| `MatchmakerServer` | Handles every request. Introduction (`JOIN_LOBBY`: check password and capacity, then `INTRODUCE` both peers) and relay forwarding both live here rather than in separate `Introducer`/`Relay` types. The relay only forwards between pairs it introduced, refreshes a pair on traffic, forgets it after 30 s idle, and keeps at most 4096 pairs. |
| `RateLimiter` | A token bucket for each source IP. Requests and relay traffic use separate buckets (10/s burst 20, and 300/s burst 600). |
| `main` | A single-threaded `poll` loop over the socket and the `SignalPipe` |

Matchmaker traffic is connectionless request/response. The client retries on timeout, so the matchmaker never keeps per-client `Connection` state.

#### Peer client app (`src/client/`)
| Type | Responsibility |
|---|---|
| `App` | The top-level state machine (§2.3) and the main loop (§2.4) |
| `MatchmakerClient` | `CREATE`/`LIST`/`JOIN`/`MM_HEARTBEAT` with retries and timeouts |
| `Puncher` | Takes candidate addresses (public and private), sends `PUNCH` every 50 ms until one gets through or 3 s pass, and ends as `Direct(addr)` or `TimedOut` (fall back to the relay) |
| `RelayIo` | A `PacketIo` decorator. For peers marked as relayed, it wraps outgoing packets in a `RELAY` envelope to the matchmaker and unwraps incoming ones, so `Endpoint` and `Connection` don't know a relay is involved |
| `HostSession` | The authority. It owns the true `LobbyModel` and `WorldState`, gives joiners unique names, validates every incoming message (chat budget, ready only while waiting, input only while playing), steps the simulation at 60 Hz (at most 5 catch-up steps a pass), broadcasts `SNAPSHOT` every 3rd tick (20 Hz) and `LOBBY_STATE` on every change. Host-only actions (kick, privacy, start/reset) are methods called by the host's own `App`, never messages. |
| `ClientSession` | Sends `INPUT` and commands, and applies `LOBBY_STATE` and snapshots to its local mirror |
| `LobbyModel` | Roster (id, name, ready; colour comes from the id), `host_id`, max players, privacy, and phase (`Waiting` or `Playing`), plus the rules: unique names, who may ready up, when the game can start. Converts to and from `LOBBY_STATE`. The chat log lives in the UI's log history instead. Built in Phase 7 |
| `Simulation` (`src/game/`) | The pure step function: moves squares (diagonals normalized) and clamps them to the room. Built in Phase 6 |
| `Interpolator` (`src/game/`) | Buffers up to 10 snapshots and draws the room on the host's tick timeline, some delay behind the newest estimate. The delay starts at 150 ms and adapts to the last ~2 s of arrivals (worst gap + worst lateness + 1 tick, 67–250 ms), slewing up at 25% and down at 5% of real time so it never jumps. Render time never goes backwards; at the ends of the buffer it holds still. Built in Phase 6, adaptive since 2026-12-17 |
| `UiAction` + `apply()` | raylib-free (`client/ui_action.hpp`): what the screens can ask for (refresh, join, create, leave, say, rename, ready, kick, private, start, reset, dismiss notice), turned into `App` calls. Tested without a window |
| `ui/` | raylib, only in builds with `P2P_BUILD_UI=ON` (`ui/window.cpp`). Four screens picked from `App` state each frame: lobby browser (search, list, password, join by id, name, notice banner), create lobby (name, password, max players), connecting (matchmaker / punching / connecting, cancel), room (the squares, roster with ready flags and direct/relayed per player, host controls, chat panel). Each draws from `App` and returns `UiAction`s |

#### netlab (`src/netlab/`)
| Type | Responsibility |
|---|---|
| `Process` | `fork`/`exec` plus `pipe` for stdout and stderr, `kill`, and `waitpid` |
| `Scenario` | A scripted timeline (spawn, wait, kill, check that a log line matches) |
| `main` | Runs a named scenario, multiplexes child output with `poll`, prints logs prefixed with each process's name, and exits nonzero on failure |

### 2.3 Client state machine

```
Browser
  ├─ host ─► Creating ──LOBBY_CREATED──► Room (as host)
  │
  └─ join ─► Joining ──INTRODUCE──► Punching ──direct ok / relay──► Connecting ──CONNECT_ACK──► Room (as client)

Any state ──error / timeout / kicked / host lost / leave──► Browser (with a message)
```

On the host side, each new `INTRODUCE` starts a `Puncher` for that joiner while the room keeps running. A successful `CONNECT_REQ` adds the joiner to the roster and broadcasts the whole roster as `LOBBY_STATE`.

Inside a room the lobby has its own phase: **Waiting** (squares frozen, players toggle ready) → host presses Start once every other player is ready → **Playing** (everyone moves) → host presses Reset → Waiting again, everyone unready and back at their spawn corner. Players may join mid-game.

**Built (Phase 5, unchanged in 7):** `App` has the states `Idle`, `Hosting`, `Joining`, `Punching` and `InRoom`. There is no separate `Connecting` state: `InRoom` covers it until `CONNECT_ACCEPT` arrives. `Creating` isn't a separate state either: the host starts accepting connections at once, and the lobby is listed when `LOBBY_CREATED` arrives.

### 2.4 Main loop (same shape in both apps)

```
loop:
  timeout = min(next_net_tick, next_frame) - now      # 0 when raylib owns frame pacing
  poller.wait(timeout)                                # socket + signal pipe
  if signal_pipe ready: begin graceful shutdown
  endpoint.receive_all()  → session.on_event(e)       # messages, connects, disconnects
  endpoint.update(now)                                # resends, heartbeats, timeouts
  while accumulator >= 1/60 s: session.fixed_update() # host: Simulation::step
  if net tick due (20 Hz):
      host   → broadcast SNAPSHOT
      client → send INPUT
  actions = ui.draw(models)  → session.handle(actions)
```

The order matters: handle incoming events *before* `endpoint.update()`, so replies queued while handling them go out in the same pass and carry the acks, then handle the events `update()` itself produced (timeouts) in the same pass. `peer_client` sleeps in `poll()` until `Endpoint::next_deadline()` (the earliest Hello, resend, ack, heartbeat, timeout or simulated-delay release), capped at 100 ms for the app's coarse timers. Before Phase 5 it called `update()` first and woke every 10 ms.

### 2.5 Data flow: from a key press to every screen

```
[client] key ─► UiAction ─► ClientSession: INPUT (unreliable) ─► Endpoint ─► NetSim ─► socket
                                                                                         │ NAT
[host]   socket ─► Endpoint ─► HostSession: store latest input for that player ◄──────────┘
         tick ─► Simulation::step ─► SNAPSHOT broadcast to every peer
[client] SNAPSHOT ─► Interpolator buffer ─► RoomScreen draws positions 150 ms behind
```

### 2.6 Repo layout

```
.
├── CMakeLists.txt
├── src/
│   ├── platform/    fd, udp_socket, address, poller, signal_pipe, clock
│   ├── wire/        buffer, header, seq
│   ├── transport/   connection, endpoint, net_sim, rtt, ack_tracker,
│   │                reliable_receiver, packet_io
│   ├── protocol/    messages, codec, password, send
│   ├── matchmaker/  main, matchmaker_server, lobby_registry, rate_limiter
│   ├── game/        world (constants), simulation, interpolator
│   ├── client/      main, app, options, matchmaker_client, puncher, relay_io,
│   │                host_session, client_session, room_view, text,
│   │                lobby_model, ui_action, ui/window (raylib, P2P_BUILD_UI only)
│   ├── netlab/      main (stub; planned: process, scenario)
│   └── tools/       udp_echo (Phase 1 dev tool)
├── tests/           one test file per module, support/ (in-memory network,
│                    multi-peer World), e2e/run.sh; planned: fuzz/
├── docs/            planned: diagrams, GIFs, cross-network results
├── README.md
└── PLANNING.md
```

CMake builds static libraries `p2p_platform`, `p2p_wire`, `p2p_transport`, `p2p_protocol`, and `p2p_game`, plus the app-logic libraries `p2p_matchmaker_core` and `p2p_client_core` (so tests can run whole apps in-process). The executables `matchmaker`, `peer_client`, and `netlab` link against them. Library code never includes raylib: only `peer_client` links it, and only when configured with `-DP2P_BUILD_UI=ON` (the `ui` preset), which downloads raylib 5.5 (hash-pinned). CI and the default presets never fetch it.

---

## 3. Protocol spec (draft)

### Header (18 bytes, network byte order)
| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 2 | magic | `0x50 0x33`. Drop anything that doesn't match. It doubles as the wire-format version: it was `0x50 0x32` for the 16-byte header, so old and new peers reject each other instead of misreading every field. |
| 2 | 1 | type | See message table |
| 3 | 1 | flags | bit0 = reliable, bit1 = relayed, bit2 = connectionless, bit3 = has_ack (`ack`/`ack_bits` are valid), bits 4–7 reserved |
| 4 | 2 | seq | Per-connection, wraps around. Compare with `seq_greater_than()` (RFC 1982 serial-number arithmetic). |
| 6 | 2 | ack | Most recent seq received from the remote side |
| 8 | 4 | ack_bits | Bit *n* set means `ack - 1 - n` was also received |
| 12 | 4 | salt | Connection salt (below). 0 on connectionless packets |
| 16 | 2 | ack_delay | How long the sender held `ack` before this packet carried it, in 100 µs units; `0xFFFF` = 6.5 s or more (the receiver takes no RTT sample). Same idea as QUIC's ACK Delay |
| 18 | … | payload | Max total packet size of ~1200 B to stay under typical MTU |

> Note: the original outline had only `seq` and `ack_bitfield`. A bitfield needs an `ack` base sequence to be relative to, so that field was added.

**Connection salt (built in Phase 5).** This was originally a "later" item for anti-spoofing, but it's also needed for correctness. Today a connection is identified only by the peer's IP:port. If a peer crashes and comes back on the same address within 5 s (easy behind a NAT that reuses the mapping), the old connection's ack window falsely acks the new peer's packets, its reliable messages are dropped as duplicates, and neither side ever times out because both keep hearing each other. (Reproduced on 2026-12-16: 0 messages delivered over 30 s, and the sender saw none pending.)

Sketch:
- The connecting side picks a random non-zero `salt` and sends it in every Hello.
- The accepting side adopts it. Every packet in both directions carries it in the header's `salt` field (the header grew from 12 to 16 bytes).
- A packet whose salt doesn't match the connection's is dropped and counted.
- A Hello from a known address with a *new* salt replaces the old connection, but only once the old one has been silent for 2 s (`EndpointConfig::replace_after_quiet`): emit `Disconnected{Replaced}` for the old one, then `Connected` for the new one. A live peer is heard at least once a second, so a forged Hello can't knock it off.
- The connecting side stays `Connecting` until it receives a packet echoing its own salt, so stale packets from an old connection can't complete the handshake.

Built as sketched: `Connection` drops wrong-salt packets (`stats().wrong_salt`), `Endpoint` replaces a connection on a new-salt Hello (`stats().replaced`). Tests: `EndpointTest.PeerRestartingOnSameAddressGetsAFreshConnection`, `DirectChatTest.PlayerRestartingOnTheSamePortCanRejoin`. Known gap: a Hello from an *old* salt delayed by seconds could still replace a newer connection; real networks don't hold packets that long.

As a bonus, an off-path attacker who spoofs a player's source address can no longer inject `LEAVE` or `CHAT` without also guessing the salt.

### Reliability
- Every packet carries acks for free (piggybacking).
- Reliable payloads start with a 2-byte message ID (see the Transport layer in §2.2).
- Reliable messages sit in a send queue until acked. Resend after `RTT * 1.5` (minimum 100 ms). There is no retry limit: a dead peer is caught by the 5 s timeout instead.
- At most 32 reliable messages are in flight at once, which is about what one header's `ack` + `ack_bits` can acknowledge (33 packets).
- The receiver dedupes reliable messages by message ID and delivers them in order for the lobby channel.
- Movement inputs and snapshots are unreliable but sequenced: drop anything older than the newest seen *of the same message type* (Phase 6; before that it was one value per connection, so an `INPUT` could make an older `SNAPSHOT` stale).
- RTT is an exponentially smoothed average of ack round-trips, sampled only from the newest acked packet (older ones in the bitfield may have been acked late, which would inflate the estimate). Show it in the UI.

### Transport control packets (built in Phase 2)
Packet types `0x01`–`0x0F` belong to the transport. Application messages use `0x10` and up.

| Type | Name | Purpose |
|---|---|---|
| `0x01` | Hello | Connection request, repeated every 100 ms until anything comes back. Connecting times out after 5 s. |
| `0x02` | KeepAlive | Heartbeat after 1 s of silence. Asks the peer for an ack. |
| `0x03` | Disconnect | Polite goodbye, sent 3 times without acks |
| `0x04` | Ack | Pure acknowledgement. It is never acked itself, so idle peers can't ack each other's acks forever. |

Reliable data, Hello, and KeepAlive ask for a prompt ack. Unreliable data doesn't: its acks ride along on whatever the peer sends next.

### Matchmaker messages (client ↔ matchmaker)
Sent connectionless (no handshake, no transport reliability). Each request carries a `request_id` that the reply echoes; the client retries every 500 ms, up to 6 attempts. Built in Phase 4 (`src/protocol/messages.hpp`).

| Type | Code | Direction | Payload |
|---|---|---|---|
| `CREATE_LOBBY` | 0x10 | host → mm | request_id, name (≤ 32 B), max_players (2–4), password_hash, private ip:port |
| `LOBBY_CREATED` | 0x11 | mm → host | request_id, lobby_id, token (64-bit secret, sent only to the host; protocol version 3) |
| `LIST_LOBBIES` | 0x12 | client → mm | request_id, search (≤ 32 B, case-insensitive substring), page |
| `LOBBY_LIST` | 0x13 | mm → client | request_id, page, page_count, ≤ 16 × [lobby_id, name, players, max, locked] |
| `JOIN_LOBBY` | 0x14 | client → mm | request_id, lobby_id, password_hash, private ip:port |
| `INTRODUCE` | 0x15 | mm → host and client | request_id, lobby_id, peer_is_host, peer public ip:port (as the matchmaker saw it), peer private ip:port |
| `MM_HEARTBEAT` | 0x16 | host → mm | lobby_id, token, player_count, unlisted (every 1 s; keeps the lobby listed and the NAT mapping alive. `unlisted` = private: left out of `LOBBY_LIST`, still joinable by id) |
| `CLOSE_LOBBY` | 0x17 | host → mm | lobby_id, token (sent twice; the 15 s expiry covers the rest) |
| `MM_ERROR` | 0x18 | mm → any | request_id (0 = about a heartbeat), code (invalid request, not found, full, wrong password, server full) |
| `RELAY` | 0x19 | either ↔ mm | peer ip:port, wrapped peer packet. Sent with header flags `connectionless` + `relayed`. On the way in, `peer` is the destination; the matchmaker rewrites it to the sender before forwarding. Only forwarded between pairs the matchmaker introduced (Phase 5) |

### Peer messages (client ↔ host)
Sent over a transport connection, except `PUNCH`, which is connectionless. Rows with a code have an encoder and decoder; rows marked *(codec only)* aren't used by the app yet; rows without a code are planned.

| Type | Code | Channel | Payload |
|---|---|---|---|
| `CONNECT_REQUEST` | 0x30 | reliable | protocol version, name (≤ 16 B), password_hash |
| `CONNECT_ACCEPT` | 0x31 | reliable | your player_id, host's player_id |
| `CONNECT_REJECT` | 0x32 | reliable | reason (lobby full, version mismatch, wrong password, banned: kicked earlier) |
| `CHAT` | 0x33 | reliable | sender_id, sender_name, text (≤ 200 B). The host fills in the sender; clients can't speak as anyone else |
| `PLAYER_JOINED` | 0x34 | reliable | player_id, name. *Retired in Phase 7:* joins show up in `LOBBY_STATE`; the codec keeps it |
| `PLAYER_LEFT` | 0x35 | reliable | player_id, reason. A notice for the chat log, sent just before the `LOBBY_STATE` without the player (so clients still know the name) |
| `LEAVE` | 0x36 | reliable | reason (quit, host closed, timed out, kicked) |
| `PUNCH` | 0x37 | connectionless | lobby_id, reply flag. Each side probes every candidate every 50 ms; a probe is answered with `reply = 1`, so one round trip proves the path both ways. Probes from anyone not introduced are ignored, never answered |
| `INPUT` | 0x38 | unreliable, sequenced | buttons (u8: up/down/left/right). The held state is resent, not edges, so a lost packet only delays it. Ignored while the lobby is waiting. The planned `client_tick` was dropped: add it back if prediction (Phase 10) needs it |
| `SNAPSHOT` | 0x39 | unreliable, sequenced | host tick (u32, 60 Hz), ≤ 4 × [player_id, x, y] (quantized to i16) |
| `LOBBY_STATE` | 0x3A | reliable | host_id, max_players, private, phase (waiting/playing), ≤ 4 × [player_id, name, ready], sorted by id, host included. Sent whole on every change |
| `SET_READY` | 0x3B | reliable | bool (client → host; only while waiting) |
| `HOST_MIGRATE` | — | reliable | new_host_id, new host's address (stretch) |

There is no `KICK` (or privacy, start or reset) message: the host performs those locally, so there is nothing a client could forge. A client sending a host → client message type (`LOBBY_STATE`, `CONNECT_ACCEPT`, ...) is ignored and counted.

All text fields must be printable: bytes below 0x20 and 0x7F are rejected, so a peer can't send terminal escape sequences. A decoder accepts a payload only if every byte is consumed and every field is in range.

### NAT traversal flow
1. The host sends `CREATE_LOBBY` from its game socket. The matchmaker records the source address as seen by `recvfrom`, which is the host's public IP:port.
2. The client sends `JOIN_LOBBY` from its game socket, and the matchmaker records its public address the same way.
3. The matchmaker sends `INTRODUCE` to both sides at the same time.
4. Both peers send `PUNCH` to each other's public (and private) addresses every 50 ms for up to 3 s.
5. The first `PUNCH` received means the path works. Continue with `CONNECT_REQ`.
6. On timeout, both sides switch to `RELAY` through the matchmaker. The UI shows a "relayed" badge.

**The private candidate must be a real LAN address.** The socket is bound to `0.0.0.0`, so `getsockname()` reports `0.0.0.0:port`, and that's what clients currently send as their private address (`src/client/main.cpp`). `Puncher` skips `0.0.0.0`, so the same-LAN path would never be tried, and many home routers don't support hairpinning (sending to their own public address from inside). Fix: take the IP from `local_address_toward(matchmaker)` (already in `platform/udp_socket`, not yet called) and the port from the bound socket.

**Known risk:** many mobile hotspots and carrier-grade NATs are *symmetric*, so the port the matchmaker sees won't be the port the peer has to target, and hole punching will fail. That's why the relay fallback is in the MVP and not a stretch goal. For the demo, check that at least one cross-network pair punches directly (home Wi-Fi ↔ a friend's home Wi-Fi is the most reliable), and record the hotspot case as a relay demo.

---

## 4. Implementation phases

The phases go bottom-up through the layers in §2.1. Each phase ends with something runnable and a concrete "done when" check. Phase 3 is the first end-to-end slice; after that, each phase widens it.

| Phase | Focus | Rough time |
|---|---|---|
| 0 | Project skeleton | 1–2 days |
| 1 | Platform + wire format | 3–4 days |
| 2 | Transport and reliability | 1 week |
| 3 | First slice: headless chat by IP | 2–3 days |
| 4 | Matchmaker and lobbies | 3–4 days |
| 5 | NAT traversal and relay | 4–5 days |
| 6 | Simulation and state sync | 1 week |
| 7 | Lobby features and full UI | 4–5 days |
| 8 | Resilience and netlab | 4–5 days |
| 9 | Ship it: demo and docs | 2–3 days |
| 10 | Stretch goals | open-ended |

### Phase 0: Skeleton
- [x] CMake project with the four libraries and three executables (all stubs)
- [x] GoogleTest through `FetchContent`; smoke tests for each library plus CLI tests for each executable (21 tests)
- [x] GitHub Actions: build and test on Ubuntu (GCC 14) and macOS (Apple Clang), in Debug and Release, plus a clang-format check
- [x] Warnings as errors; ASan/UBSan in debug builds; `.clang-format`; `.clang-tidy` (config only, not enforced in CI yet)
- [x] `CMakePresets.json` (`debug`, `release`)

**Done when:** CI passes on an empty project. *(Passes locally on macOS in Debug and Release. `main` is now pushed to GitHub: check the Actions tab to confirm CI is green, then tick this phase.)*

### Phase 1: Platform + wire format ✅
- [x] `Fd`, `UdpSocket`, `Address`, `Poller`, `Clock`/`FakeClock`
- [x] `BufferWriter`/`BufferReader`, `PacketHeader`, `seq.hpp`
- [x] Unit tests: serializer round-trips, reads past the end of a buffer, seq wraparound at 65535→0
- [x] A throwaway `udp_echo` dev tool (`src/tools/udp_echo`)

**Done when:** two terminals exchange header-framed packets over 127.0.0.1, and every wire test passes. *(Done: `udp_echo serve` and `udp_echo send` exchanged 3 of 3 packets with ~0.1 ms RTT.)*

### Phase 2: Transport and reliability ✅
- [x] `Connection`: seq/ack/ack_bits bookkeeping and the sent-packet ring buffer
- [x] Reliable send queue with RTT-based resend; receive-side dedupe and ordering
- [x] RTT estimator, heartbeat (transport `KeepAlive`/`Ack` every 1 s when idle), and a 5 s timeout
- [x] `Endpoint` event API
- [x] `NetSim` (loss, delay, jitter, duplication, reordering), applied to outgoing and/or incoming packets
- [x] `PacketIo` seam: `SocketIo` (real UDP), `NetSim` (decorator), and an in-memory network for tests

**Done when:** a test sends 1,000 reliable messages through `NetSim` at 30% loss with reordering, and every one arrives exactly once and in order. A timeout test with `FakeClock` passes. *(Done: `EndpointTest.ThousandReliableMessagesSurviveLossyReorderingNetwork` and `EndpointTest.SilentPeerTimesOutWithinFiveSeconds`. 121 tests pass on Apple Clang and GCC 15, in Debug and Release.)*

### Phase 3: First slice, headless chat by direct IP ✅
- [x] Protocol codec for every matchmaker and peer message in §3 (`protocol/codec`), with strict validation (heartbeats already live in the transport)
- [x] `peer_client --headless --host --port N` and `peer_client --headless --connect IP:PORT`
- [x] `HostSession` (accept/reject, roster, host-attributed chat, join/leave notices) and `ClientSession`
- [x] Lines typed on stdin become chat messages; incoming chat goes to stdout (`LineReader`)
- [x] `--simulate-loss` / `--simulate-lag` / `--simulate-jitter` flags connected to `NetSim` (both directions)

**Done when:** two terminals chat with `--simulate-loss 20`, and killing one makes the other report a timeout within 5 s. *(Done: `tests/e2e/run.sh direct` runs two real processes at 20% loss, checks that 5 messages arrive in order, then `kill -9`s one; the other reports "bob left (timed out)" after ~5 s. Also covered in-process by `DirectChatTest`.)*

### Phase 4: Matchmaker and lobbies ✅
- [x] `LobbyRegistry` with search, pagination, and expiry
- [x] `CREATE`/`LIST`/`JOIN`/`MM_HEARTBEAT`/`CLOSE` handling, with password check and capacity limit
- [x] `RateLimiter`, and `SignalPipe` for a clean shutdown
- [x] Client-side `MatchmakerClient` with retries; headless commands `/list`, `/create`, `/join`, `/who`, `/leave`, `/quit`

**Done when:** on localhost, a headless host creates a lobby, a second client lists it and joins, and both receive `INTRODUCE` and then chat. *(Done: `tests/e2e/run.sh lobby` does this with three real processes, then checks that the host leaving unlists the lobby and that the matchmaker exits cleanly on SIGINT. `LobbyFlowTest` covers the same flow in-process, plus passwords, expiry and retries at 25% loss. 188 tests pass on Apple Clang and GCC 15, in Debug and Release.)*

### Phase 5: NAT traversal and relay (code complete; deployment and the real cross-network test remain)

**Pre-work: fixes from the 2026-12-16 review.** Do these first: the first two block NAT traversal directly. Each gets a regression test.
- [x] Connection salt (§3): fixes silent message loss when a peer reconnects from the same address. Header is now 16 bytes
- [x] Send the real LAN IP as the private candidate, not `0.0.0.0` (`platform::private_candidate`)
- [x] `/leave` while joining cancels the pending matchmaker `JOIN` (and the name lookup); a join failure is only handled while in `Joining`
- [x] Join deadline on the host: a connection that hasn't sent `CONNECT_REQUEST` within 5 s is dropped (`HostSession::kJoinDeadline`)
- [x] Main loop: handle events before `endpoint.update()`, and sleep until `Endpoint::next_deadline()` instead of waking every 10 ms (§2.4)
- [x] Re-register the lobby automatically when the matchmaker says it no longer knows it; a failed re-register keeps the room running
- [x] Also: `NetSim` keeps oversize packets detectable; the whole tree passes the CI `clang-format` check again (5 files from the Phase 5 groundwork commit didn't)

*(Pre-work done 2026-12-16: 213 tests pass in Debug and Release on Apple Clang, up from 188.)*

**Traversal.**
- [x] `PUNCH` and `RELAY` messages in the codec
- [x] `Puncher`: probes public and private candidates every 50 ms for 3 s, answers probes, skips unusable candidates (`PuncherTest`, 8 tests)
- [x] `RelayIo`: `PacketIo` decorator that wraps and unwraps relayed packets (`RelayIoTest`, 7 tests)
- [x] Matchmaker relay forwarding: only between introduced pairs, separate rate limit, idle expiry, pair cap (`RelayTest`, 6 tests)
- [x] A NAT model in the in-memory test network: port-restricted cone and symmetric routers, filtering, no hairpinning (§5)
- [x] Connected in `App`: a `Punching` state; the joiner connects to whichever candidate answers, or through `RelayIo` after 3 s; the host probes each introduced joiner to open its own NAT. The client stack is now socket → (NetSim) → `RelayIo` → `Endpoint`
- [x] "direct" or "relayed" in `/who` (both sides) and in the join messages
- [x] A `--no-punch` flag to force the relay for testing
- [x] Heartbeats have their own rate-limit budget on the matchmaker (50/s, burst 100 per IP)
- [ ] Deploy the matchmaker to a VPS with UDP support (decide the provider first: §7). **Blocked on you:** needs an account and the provider choice
- [ ] Run the real cross-network test (home ↔ friend, home ↔ hotspot) and write it up in `docs/`. **Blocked on** the deployment

*(Code done 2026-12-16: 245 tests pass in Debug and Release. `NatTraversalTest` (10 tests) covers cone↔cone direct, public host, same-LAN via the private address, symmetric → relay, both symmetric, `--no-punch`, a relayed session idle for 40 s, a killed relayed player, and cancelling mid-punch. Checked by breaking `Puncher` on purpose: exactly the 3 direct-path tests failed. Also checked by hand with real processes on loopback: `--no-punch` chat goes through the matchmaker relay, and `/who` shows "relayed" on both sides.)*

**Done when:** two machines on different networks chat with no port forwarding, the hotspot case either punches through or falls back to the relay, and the result is logged in `docs/`.

### Phase 6: Simulation and state sync
- [x] `Simulation::step` (with unit tests), the `HostSession` tick loop (60 Hz fixed step, snapshots at 20 Hz), and `ClientSession` input sending (on change, and every 50 ms)
- [x] `SNAPSHOT` encoding (quantized `i16` positions, 1/16 unit) and the `Interpolator`
- [x] raylib window: draws the squares, labels and a status bar, and sends arrow-key/WASD input. Optional target (`P2P_BUILD_UI`, `cmake --preset ui`); `--headless` works in every build
- [x] Unreliable sequencing per message type, not per connection (§3, Reliability), with a test that interleaves `INPUT` and `SNAPSHOT`
- [x] Create `game/world.hpp` (room size, speed, tick rate, quantization scale, interpolation delay)
- [x] Interpolate on the host's tick from `SNAPSHOT`, not on arrival time, so jitter doesn't show as stutter
- [x] Host validation of `INPUT`: drop packets with unknown button bits, and ignore input from peers that aren't in the room (both tested)
- [x] Headless `/stats` command: RTT, packets, bytes, resends, duplicates, stale drops and wrong-salt drops for each connection. Also `/move <u|d|l|r…|stop>` and `/where`, so headless clients can drive and check the simulation
- [x] Bandwidth budget, measured by `StateSyncTest.BandwidthStaysWithinBudget` (4 players, all moving, IPv4+UDP headers included):

  | Direction (per client) | Packets/s | Bytes/s |
  |---|---|---|
  | host → client (`SNAPSHOT`, 4 players: 16 + 5 + 4×5 = 41 B + 28 B IP/UDP) | 20 | ~1,380 |
  | client → host (`INPUT` every 50 ms, plus acks) | 20 | ~900 |

  A 4-player host uploads about 4.1 KB/s in all. Through the relay that's 60 packets/s from the host's IP, a fifth of the matchmaker's 300 packets/s per-IP relay budget.
- [x] ~~**Moved to Phase 7:**~~ `LobbyModel` (done there). It only makes sense together with `LOBBY_STATE`, the roster UI and ready-up; Phase 6 keeps the roster in `HostSession`/`ClientSession`.

**Done when:** four local clients move smoothly with `--simulate-lag 120 --simulate-loss 10`. ✅ Simulated by `StateSyncTest.MovementIsSmoothOnABadNetwork`, run on 40 NetSim seeds while tuning; checked by hand with one window and headless clients.

**Finding:** the planned 100 ms interpolation delay (two snapshot intervals) wasn't enough. With every node at 10% loss, a snapshot crosses two lossy hops (about 19% loss), and two lost in a row froze squares for three frames and then made them jump. Raised to 150 ms (three intervals): the smoothness test went from 5/40 seeds passing to 39/40. The remaining hitch, three lost in a row, is about one per 8 s of movement and is allowed once per 2 s window.

### Phase 7: Lobby features and full UI
- [x] `LobbyModel` (moved from Phase 6): roster (id, name, ready), host id, max players, privacy, phase; plus unique names, ready and start rules. 6 unit tests
- [x] Lobby browser with search (refreshes on arrival, every 3 s and as you type), password and join-by-id; create-lobby form with name, max players and password
- [x] Room UI: chat panel (with `/commands` in the chat box), ready toggle, and host-only controls (kick, privacy toggle, start/reset). Plus a connecting screen with cancel
- [x] Host-side validation: host-only actions have no message at all; `SET_READY` while playing, `INPUT` while waiting and host → client message types from a client are ignored (and counted)
- [x] Error and kick messages shown as a banner when a player returns to the browser (`App::notice()`): kicked, rejected (with the reason), host closed, join failed
- [x] Settled `LOBBY_STATE` vs `PLAYER_JOINED`/`PLAYER_LEFT` (§7): `LOBBY_STATE` is the roster; `PLAYER_LEFT` stays as a notice
- [x] Unique names in a room: the host adds a suffix (`bob#2`) when a name is taken, ignoring case and never splitting a UTF-8 character
- [x] Per-player chat rate limit on the host (5 lines/s, burst 10, one notice per second)
- [x] A kicked player's address can't rejoin the same lobby for the rest of the session
- [x] Private lobbies: hidden from `LOBBY_LIST` via a flag on `MM_HEARTBEAT`, joinable by id (the room panel shows the id to share)
- [x] Game phases: squares stay put while waiting; start needs every other player ready; reset sends everyone back to their corner, unready
- [x] Headless parity: `/ready`, `/start`, `/reset`, `/kick <name>`, `/private [on|off]`, `/name <name>`

**Done when:** the whole flow (browse → join → ready → play → kick) works through the UI alone, with no command-line flags beyond the matchmaker address. ✅ `LobbyFeaturesTest.WholeFlowThroughUiActions` drives it with only the actions the screens emit; checked by hand with real processes (matchmaker, a GUI client, headless peers over UDP) and screenshots of every screen except the create form. Mouse clicks themselves weren't automated: try it once with `cmake --preset ui`.

### Phase 8: Resilience and netlab
- [x] When the host is lost, clients return to the browser and the host's lobby leaves the matchmaker list (`resilience_test.cpp`: four players behind three kinds of NAT, one relayed, 10% loss, host killed mid-game; everyone is back in the browser with the reason as an error notice, the lobby expires, and the survivors host and join again. Plus `netlab kill-host` with real processes)
- [x] `netlab` with the `Process` and `Scenario` types; scenarios `4-players`, `lossy-join`, `kill-host`, `kick`
- [x] `netlab` scenarios run in CI (one CTest test each, label `netlab`)
- [x] libFuzzer target on the protocol decoder (plus the header parser; preset `fuzz`, 3 min per target in CI)
- [x] A second fuzz target on `Connection`/`Endpoint`: feed sequences of random packets (valid headers, random seq/ack/ack_bits/flags) and check that nothing crashes and that the invariants hold (pending queue bounded, nothing delivered twice). The decoder is the easy part; the ack and reorder logic is where subtle bugs live
- [x] Wraparound soak test on `FakeClock`: run a connection past 65,536 packets and 65,536 reliable messages at 10% loss, and check that delivery, acks and RTT still behave. At 20 Hz plus acks, a real session wraps `seq` in about 30–60 minutes
- [x] A `matchmaker-restart` netlab scenario: hosts re-register, and lobbies come back without user action
- [x] The matchmaker logs a one-line stats summary every 60 s (lobbies, requests, rate-limited, relayed packets, relay pairs)
- [x] Enforce `clang-tidy` in CI (Phase 0 left it as config only)

**Done when:** every scenario passes in CI, and the fuzzer runs for 10 minutes without a crash.

### Phase 9: Ship it
The full, prioritized polishing checklist (cross-network proof, README rewrite, measured numbers, diagrams, deployment, pre-launch security) is in [`POLISHING.md`](POLISHING.md). The items below are the original phase goals.

- [ ] Record a side-by-side GIF across two networks
- [ ] README: final diagrams, a "How NAT traversal works here" section, the threat model, and lessons learned
- [ ] Remove the under-construction banner and tick the scope checklists
- [ ] Sequence diagrams in `docs/`: the connect handshake (with salt), a reliable resend, hole punching, and relay fallback
- [ ] Deployment files in the repo (Dockerfile, plus the chosen provider's config), so the matchmaker can be redeployed with one command
- [ ] Measured numbers in the README: RTT and delivery at 0/10/30% simulated loss, and the direct-vs-relayed share from the cross-network tests
- [x] Update the README packet-layout diagram if the salt changes the header size

**Done when:** a stranger can clone the repo, build it, and run a demo using only the README.

### Phase 10: Stretch
- [ ] Host migration: the lowest remaining `player_id` becomes host, re-registers with the matchmaker, and the other peers punch through to it
- [x] Client-side prediction and reconciliation (own square only, reconciled at rest; see the decision log)
- [ ] Winsock2 port
- [x] Debug overlay: RTT, loss %, and bytes/sec in each direction (F3, `/net`)
- [ ] NAT type detection: the matchmaker listens on a second port, and the client compares the public port each one sees. If they differ, the NAT is symmetric, so skip the 3 s punch attempt and go straight to the relay
- [x] Pack several messages into one packet (§2.2 leaves this as a later optimization). Fewer packets also means less relay rate-limit pressure
- [ ] Delta-compressed snapshots against the last snapshot the client acked
- [ ] A Wireshark Lua dissector for the protocol: a strong demo artifact, and handy for debugging the cross-network tests
- [ ] IPv6 / dual-stack sockets (`Address` is IPv4-only today)
- [ ] Web status page for the matchmaker (see §7)

---

## 5. Testing strategy
- **Unit tests:** serializer round-trips, seq wraparound, ack bitfield math, reliable queue behavior under reordered and dropped acks, lobby registry expiry.
- **Fuzzing (cheap win):** a libFuzzer target on the packet decoder. Malformed packets must never crash the process. Then a second target on `Connection`/`Endpoint` for the ack and reorder logic (Phase 8).
- **In-process integration (built):** `DirectChatTest` and `LobbyFlowTest` run whole hosts, clients and the matchmaker on one `FakeClock` over the in-memory network, so a 15 s scenario takes milliseconds.
- **NAT model (Phase 5):** teach the in-memory network to act like a NAT. Each simulated machine sits behind a NAT that rewrites its source address to a public one, and inbound packets are dropped unless that machine has sent to the sender first (port-restricted cone). A "symmetric" mode allocates a new public port for each destination. Then these all run in CI with no real network: punching succeeds between two cone NATs, punching fails and the relay takes over with a symmetric NAT, and the same-LAN case works through the private candidate.
- **Regression tests:** every bug found in review gets a test that fails before the fix, starting with the peer-restart scenario (§3).
- **End-to-end (built):** `tests/e2e/run.sh direct|lobby` runs real processes; ctest runs it. Phase 8 replaces it with `netlab` scenarios.
- **Integration:** `netlab` scenarios run in CI on loopback with the simulator enabled.
- **Manual:** cross-network checks (home ↔ friend, home ↔ hotspot), with results written up in `docs/`.

---

## 6. Security and threat model (brief, for the README)
- No encryption. Chat travels in plaintext. Acceptable for a demo, and documented.
- Passwords are hashed client-side before they're sent. This isn't real security without TLS/DTLS, and the README should say so.
- Connection salt to prevent trivial spoofing (§3, scheduled for Phase 5). It stops off-path attackers only: anyone who can see the traffic can read the salt.
- The matchmaker rate-limits requests per source IP (10/s, burst 20), with separate budgets for heartbeats (50/s, burst 100) and relay traffic (300/s, burst 600). Rate-limited requests get no reply.
- Reflection: UDP source addresses can be forged, so an attacker could make the matchmaker send replies to a victim. A `LOBBY_LIST` reply can be roughly 20× the size of the request, so the per-IP rate limit is what caps the damage. A forged `JOIN_LOBBY` also makes a host probe a third party's address; the probes are small and stop after 3 s.
- The relay forwards only between pairs the matchmaker introduced, so it can't be used as an open proxy to hide an attacker's address.
- The host attributes chat, so clients can't speak as each other. Names are unique in a room (ignoring case: a second "Alice" becomes "Alice#2"), so nobody can pose as the host or another player. Each player gets 5 chat lines/s with a burst of 10; extra lines are dropped and the sender gets one "slow down" notice per second.
- Host-only actions never travel over the wire, so they can't be forged. A kicked player's IP is refused (`CONNECT_REJECT: banned`) for 10 minutes, on any port. Not forever, because others can share the IP (a home NAT, carrier-grade NAT). Someone who changes IP can still come back; only an identity the client must prove (a keypair) would stop that.
- `MM_HEARTBEAT` and `CLOSE_LOBBY` must carry the lobby's token from `LOBBY_CREATED`, so spoofing the host's address isn't enough to close, renew or relabel its lobby. The token is in clear, so this stops off-path attackers only, like the salt.
- A connection that never sends `CONNECT_REQUEST` is dropped after 5 s, so it can't hold a slot (join deadline, Phase 5).
- The decoder validates every length field. Fuzz testing backs this up.

---

## 7. Open questions
- [ ] **VPS for the matchmaker** (now blocks the end of Phase 5): which free or cheap provider supports inbound UDP? Fly.io does. Render's free tier is HTTP-only, so it's probably out. Also worth checking: Oracle Cloud's always-free VM, or a small Hetzner/DigitalOcean box (a plain VM gives full control of UDP ports). Decide before the Phase 5 traversal work, so cross-network testing isn't stuck at the end.
- [ ] Should the matchmaker also speak a tiny HTTP endpoint (`/lobbies`) for a web status page? It would be good for the demo, but it's extra scope. (Listed under Phase 10.)
- [x] ~~Is `std::expected` available on the target compilers?~~ Yes, in C++23 mode on Apple Clang 16 and GCC 14. It isn't available in C++20 mode, so the build uses C++23.
- [x] ~~**Password handling:** salt the hash with the lobby?~~ No: (a), accepted as is (2026-12-17). Salting wouldn't help: FNV-1a can be undone one byte at a time, so a known salt can be stripped from a sniffed hash, and the hash is replayable anyway. Nor is it one line: the host hashes before it has a lobby id, and `/join <id>` and `--connect` don't know the lobby's name. The real fix is challenge-response with a keyed hash (POLISHING.md §7).
- [x] ~~**Roster updates: `LOBBY_STATE` or incremental messages?**~~ `LOBBY_STATE`, sent whole on every change (Phase 7). `PLAYER_LEFT` stays as a chat-log notice because it carries the reason; `PLAYER_JOINED` is retired.
- [x] ~~**Header size for the salt:**~~ Grew the header to 16 bytes (see the decision log).

---

## 8. Decision log
| Date | Decision | Why |
|---|---|---|
| 2026-12-14 | C++20 + raw POSIX sockets, no networking library | See §1 |
| 2026-12-14 | Relay fallback is part of the MVP | Symmetric NAT on hotspots would otherwise break the demo |
| 2026-12-14 | Added an `ack` field to the header | A bitfield needs a base sequence number |
| 2026-12-14 | Layered architecture; pure `Simulation`; injected `Clock` | Lets most of the code be tested without sockets or sleeps |
| 2026-12-14 | Matchmaker traffic is connectionless, and clients retry | Keeps the matchmaker stateless per client |
| 2026-12-14 | Compile as C++23 | `std::expected` needs it; no extra dependency |
| 2026-12-14 | raylib fetched in Phase 6, not Phase 0 | Keeps CI fast until the UI exists |
| 2026-12-14 | `wire` depends on nothing, not even `platform` | It is pure byte manipulation, so it stays reusable and trivially testable |
| 2026-12-14 | Transport never reads a clock; every call takes `now` | Deterministic tests: a 30 s scenario runs in milliseconds |
| 2026-12-14 | Heartbeats live in the transport (`KeepAlive`/`Ack`), not in protocol `PING`/`PONG` | Liveness and RTT are transport concerns; the protocol layer stays about game messages |
| 2026-12-14 | Separate `Ack` control type that is never acked | Found by a test: acking acks made idle peers send a packet every tick |
| 2026-12-14 | Sample RTT only from the newest acked packet | Found by a test: samples from the bitfield were inflated by delayed acks |
| 2026-12-14 | No reliable retry limit; rely on the 5 s timeout | One liveness rule instead of two that could disagree |
| 2026-12-14 | Buffer reads and writes use a sticky error flag instead of `std::expected` per field | Codecs check `ok()` once at the end; nothing ever touches memory out of bounds |
| 2026-12-14 | raylib for the UI | A C API with minimal setup; Dear ImGui could be added later for debug panels |
| 2026-12-14 | Matchmaker replies echo a `request_id` | Retries can't be confused with stale replies; one pending request per kind |
| 2026-12-14 | `CREATE_LOBBY` is idempotent per host address | A retried create returns the same lobby instead of listing it twice |
| 2026-12-14 | Rate-limited requests are dropped silently | Replying with an error would turn the matchmaker into a reflection amplifier for spoofed sources |
| 2026-12-14 | `INTRODUCE` carries the address the matchmaker saw, not one the client claimed | A client can't point the host at a third party; the claimed private address is only a hint for the same-LAN case |
| 2026-12-14 | Text must be printable; decoders reject control bytes | Chat is printed to terminals, so escape sequences from a peer would be an injection |
| 2026-12-14 | Password is sent as an FNV-1a hash | Avoids putting plaintext on the wire, but is **not** security: the hash is replayable and brute-forceable. Real auth is out of scope |
| 2026-12-14 | Host attributes chat (fills in sender id and name) and echoes it to everyone, including the sender | Clients can't impersonate each other, and everyone sees one order |
| 2026-12-14 | `Endpoint::set_accept_incoming` toggles at runtime | One socket serves both the lobby browser (refuse connections) and hosting (accept them) |
| 2026-12-14 | Matchmaker defaults to port 9000, hosts to 7777 | Both can run on one machine without flags |
| 2026-12-14 | App logic is a library (`p2p_client_core`, `p2p_matchmaker_core`); `main()` only owns sockets and `poll()` | Whole multi-peer scenarios run in-process on a `FakeClock`; a 15 s expiry test takes milliseconds |
| 2026-12-16 | Connection salt moves from "later" to the start of Phase 5 | A reproduced bug: a peer that reconnects from the same address within 5 s has its messages falsely acked and dropped, and neither side times out. Identifying a connection by address alone isn't enough |
| 2026-12-16 | The private candidate's IP comes from `local_address_toward(matchmaker)`, not the bound socket | A socket bound to `0.0.0.0` reports `0.0.0.0`, which `Puncher` skips, so the same-LAN path was never tried |
| 2026-12-16 | Phase 5 starts with the review fixes, each with a regression test | Two of them block NAT traversal directly, and they're cheaper to fix before `Puncher` and `RelayIo` are connected to `App` |
| 2026-12-16 | NAT behavior gets modeled in the in-memory test network | Punching and relay fallback can then be tested in CI; real cross-network tests stay manual |
| 2026-12-16 | The salt lives in the header (16 bytes), not the payload | One check in one place for every connection packet; connectionless packets carry 0. Costs 4 bytes per packet |
| 2026-12-16 | A Hello with a new salt from a known address replaces the connection (`CloseReason::Replaced`) | A restarted peer gets a clean connection at once instead of waiting 5 s for the ghost to time out |
| 2026-12-16 | The main loop handles events before `update()`, and sleeps until `Endpoint::next_deadline()` (max 100 ms) | Replies go out in the same pass, and the client stops waking 100 times a second when idle |
| 2026-12-16 | The host probes each joiner too, but only the joiner chooses the path | The host's outgoing probes are what open its NAT; letting one side decide avoids the two sides picking different paths |
| 2026-12-16 | `RelayIo` sits above `NetSim` in the client stack | Relayed traffic gets the simulated loss and lag too, so `--simulate-*` tests the relay path |
| 2026-12-16 | NAT behavior is modeled in `MemoryNetwork` (cone and symmetric, no hairpin) | Punching and relay fallback run in CI in milliseconds; real routers stay a manual test |
| 2026-12-17 | Resend timeout = RTT mean + 4 × deviation (RFC 6298), doubling per resend up to 300 ms (never below the base timeout) | 1.5 × mean resent too early on jittery links and stormed during outages. The ceiling is low because the reliable channel is ordered: measured over 200 loss seeds, 500 ms and 1 s ceilings stalled chat long enough to fail 1–2%; 300 ms matched the old reliability |
| 2026-12-17 | Header grows to 18 bytes for `ack_delay`; magic becomes `0x5033`, protocol version 2 | RTT samples counted the peer's silence whenever its prompt ack was lost and a heartbeat carried it later: a 70 ms link measured 563 ± 749 ms, which the deviation term turned into multi-second resends. Subtracting the reported hold time fixes it at the source |
| 2026-12-17 | Reliable messages due together share one packet (a transport `Bundle`, control type 0x05); a lone message keeps the plain format | Fewer packets and acks for joins, leaves and chat bursts, and related messages can't arrive half-delivered. A lone message stays plain so a maximum-size one still fits |
| 2026-12-17 | Change in held buttons is sent 3 times, 15 ms apart (`kInputChangeRepeats`), not packed with older states | Each INPUT already carries the whole held state, so older states add nothing; a quick repeat cuts a lost press's cost from 50 ms to ~15 ms. `App::next_deadline()` wakes the headless loop for it (and for the host's 60 Hz steps and punch probes, which had depended on other traffic waking the loop) |
| 2026-12-17 | A relayed joiner asks the host to punch again (`RETRY_PUNCH`) at 30, 90 and 210 s; on a reply each side stops relaying (`RelayIo::set_direct`) | Both routers need probes at the same moment, so the joiner can't retry alone. Three tries cover passing causes without probing forever behind symmetric NATs. Found while building it: probes to a relayed peer went through the relay and "proved" a fake direct path; the relay now never carries connectionless packets |
| 2026-12-17 | Interpolation delay adapts (67–250 ms) instead of a fixed 150 ms | A clean link draws ~80 ms sooner; a lossy one grows to cover its real loss streaks. Smoothness test passes over 20 seeds |
| 2026-12-17 | Chat is rate-limited on both sides: client 5/s burst 10, host 5/s burst 20 | The host can only judge rate by arrival time, and a stall releases its backlog at once: honest players lost lines. Clients now pace themselves (instant feedback), and the host's larger burst only matters for modified clients |
| 2026-12-17 | The matchmaker forwards relay packets as bytes, rewriting the 6-byte address in place | Decoding into `RelayPacket` and encoding again cost two allocations and three copies per relayed packet, and the relay carries every relayed game packet. Same checks (pair, sizes); a test pins the bytes as identical |
| 2026-12-17 | `Endpoint::set_raw_handler`: the matchmaker reads connectionless packets straight from the receive buffer | Every matchmaker packet used to be copied into a queued event vector first |
| 2026-12-17 | Host broadcasts are encoded once, not once per player | Snapshots go to every player 20 times a second |
| 2026-12-17 | `kSentHistory` 1024 → 256 | Each slot now holds a bundle's message ids; 256 keeps a connection at ~14 KB. An ack for a packet 256 sends old can only follow ~256 losses in a row, and missing it costs one resend |
| 2026-12-17 | A newly created lobby heartbeats at once | After a matchmaker restart the re-listed lobby showed 1 player until the next heartbeat; netlab `matchmaker-restart` caught it |
| 2026-12-17 | netlab: fork/exec with stdin/stdout pipes, `poll()` on all outputs, SIGKILL + reap in destructors | No stray processes after a failure; scenarios read like the e2e shell script but with real timeouts per step and a full log dump on failure |
| 2026-12-17 | Client-side prediction of our own square only, reconciled at rest | Our square moved a round trip plus the interpolation delay after a key press. Movement can't be disputed here (no collisions, the same step()), so the only drift is a press or release landing a tick early or late at the host. That can only be measured when both copies are at rest, so corrections wait until we've been still past RTT + a snapshot interval, then slide in over ~100 ms. Errors larger than any timing drift (respawns) snap. No input sequence numbers, no replay buffer, no protocol change |
| 2026-12-17 | Predicted square drawn partway into the current tick | At 62.5 fps against 60 Hz ticks, one frame in ~25 holds no tick boundary and the square visibly stood still |
| 2026-12-17 | Outgoing loss = packets an ack reported missing as they left its 33-packet window | Unreliable traffic is only acked when the peer next sends something, so "never acked" overcounts (one-sided streams read 74% loss at a true 25%). Packets no ack ever covered count as neither |
| 2026-12-17 | Network overlay (F3, `/net`): per link path, RTT ± deviation, loss, KB/s up/down; interpolation delay and prediction stats | Composed in `App` so tests cover it; the window only draws the lines |
| 2026-12-17 | The RTT-based resend base is capped at 1 s | `fuzz_connection` found it in its first minutes: one multi-second stall inflated mean + 4 × deviation to ~16 s, and every later lost message waited that long. The cap still allows several resends inside the 5 s timeout |
| 2026-12-17 | Fuzz targets are a library linked into both the libFuzzer binaries and `p2p_tests` | The replay test runs saved crash inputs and seeded random input on every build and compiler, so a fixed bug stays fixed without a fuzzing toolchain |
| 2026-12-17 | Rate-limiter table capped at 65,536 IPs; when full, unknown IPs are served untracked (fail open) | Spoofed floods grew the map without limit between sweeps. Refusing when full let a flood lock out every honest player, since a player within their rate looks new after a prune (caught by the cap's own test). Abusers above their rate are never pruned, so they stay limited |
| 2026-12-17 | clang-tidy enforced in CI, with 18 checks disabled, each with its reason in `.clang-tidy` | The remaining ~240 findings were style clashes or false positives (every optional-access hit was guarded by a class invariant); the few real nits were fixed |
| 2026-12-17 | Audit: joins are rate-limited per lobby (1/s, burst 8) | Each JOIN makes the matchmaker send the host 3 introductions and the host probe the joiner. A flood from spoofed addresses (invisible to per-IP limits) turned both into reflectors |
| 2026-12-17 | Audit: a host probes at most 8 joiners at once | Bounds the host's own work and outgoing probes whatever the matchmaker lets through |
| 2026-12-17 | Audit: a listed host accepts HELLO only from addresses the matchmaker introduced in the last 30 s, or that arrive through the relay | Anyone who learned the host's address could fill its 8 slots with spoofed HELLOs and lock the lobby. The relay only carries introduced pairs, so relayed peers are vetted too. Direct `--host` mode still accepts anyone |
| 2026-12-17 | `LOBBY_CREATED` carries a 64-bit token that `MM_HEARTBEAT` and `CLOSE_LOBBY` must echo; protocol version 3 | Anyone spoofing the host's IP:port could close its lobby, keep a dead one listed, or fake its player count. The token comes from the OS random source, not the registry's `mt19937`, whose output is public as lobby ids. A wrong token is dropped silently: an error reply would make the real host re-register |
| 2026-12-17 | A new-salt Hello replaces a connection only after 2 s of silence on it | A Hello forged with a player's address knocked them off at once. Passive, not a probe: a live peer is heard at least once a second anyway. A restarted peer waits up to 2 s (it resends Hello for 5 s) |
| 2026-12-17 | Kicks ban the IP for 10 minutes, not the IP:port forever | Rejoining through the matchmaker from a new port evaded the ban. Forever-by-IP would lock out strangers behind the same carrier NAT |
| 2026-12-17 | Password salting dropped | Salting an invertible 32-bit hash adds nothing, and both sides don't share a salt on every join path. Challenge-response is the real fix (POLISHING §7) |
| 2026-12-17 | CI: clang jobs build against libc++; GCC drops `-Wnull-dereference`; the load test runs with ASan's use-after-return check off | clang 18 can't see `std::expected` in Ubuntu 24.04's libstdc++. GCC's `-Wnull-dereference` at -O3 reported only false positives (gtest.h, std::string). Use-after-return mode, on by default on Linux, made the load test 50× slower (100 s), which measured ASan, not the matchmaker. All three found by running the CI jobs in an Ubuntu 24.04 container |
| 2026-12-17 | CI: clang jobs move to clang 19 on libstdc++ (libc++ dropped) | libc++ broke both clang jobs: Ubuntu's libFuzzer runtime is built against libstdc++ (fuzz link failed), and `LDFLAGS=-stdlib=libc++` reached GCC as the C compiler in googletest's configure (clang-tidy failed). clang 19 reports the `__cpp_concepts` libstdc++'s `<expected>` needs. Checked in an Ubuntu 24.04 container: fuzzers build and run, clang-tidy is clean |
| 2026-12-17 | Audit: at most 16 lobbies per public IP | One machine could list hundreds of lobbies (a port each) and fill the 1,000-lobby registry. 16, not 1: carrier-grade NAT puts many homes behind one IP |
| 2026-12-16 | Interpolation delay 150 ms, not 100 ms | Measured: 100 ms stalled and jumped on two lost snapshots in a row, which at 10% loss per hop happens every few seconds. 150 ms covers two (§4, Phase 6 finding) |
| 2026-12-16 | Simulate at 60 Hz, snapshot at 20 Hz | Movement stays fine-grained on the host while snapshots stay at ~1.4 KB/s per client |
| 2026-12-16 | raylib is an opt-in build (`P2P_BUILD_UI`), confined to `ui/window.cpp` | CI and headless use never download or compile it; every test runs without a display |
| 2026-12-16 | `LobbyModel` moved to Phase 7 | It belongs with `LOBBY_STATE` and the roster UI; building it alone in Phase 6 would have been guesswork |
| 2026-12-16 | Full `LOBBY_STATE` on every change; `PLAYER_JOINED` retired | ≤ 4 players makes it tiny; one message can't drift out of step, and ready/privacy/phase needed no new message types |
| 2026-12-16 | No wire message for kick, privacy, start or reset | The host is local to its own `App`: a client has nothing to forge, so there's nothing to validate |
| 2026-12-16 | Private = unlisted (joinable by id), carried on `MM_HEARTBEAT` | No new matchmaker message; takes effect within one heartbeat (1 s) |
| 2026-12-16 | Squares are frozen while the lobby is waiting | Gives "ready → play" a meaning; Phase 6 tests now ready up and start first |
| 2026-12-16 | Chat limit 5 lines/s, burst 10, on the host | Covers fast typing and a burst of resends after loss (a lossy link delivers reliable messages in clumps); found by the old 100-lines/s chat test, now spaced at 4/s |
| 2026-12-16 | Screens emit `UiAction`s applied by a raylib-free `apply()` | The UI's behaviour is tested in CI without a display; the raylib code only draws |
