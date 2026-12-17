# P2P Player-Hosted Lobby System

> 🚧 **Under construction.** This README describes the planned scope; ticked boxes are built and tested. Today: reliable UDP, a matchmaker with lobbies, a headless text client that chats over direct or matchmaker-introduced connections, NAT hole punching with a relay fallback, a host-simulated room of moving squares with snapshot interpolation, and the full lobby experience (browser, create form, ready-up, start/reset, kick, private lobbies, chat) in an optional raylib window or the headless text client (see [Building and running](#building-and-running)). Resilience work and the netlab test harness are next. Progress and design notes live in [`PLANNING.md`](PLANNING.md).

A from-scratch peer-to-peer multiplayer lobby system written in **C++23 on raw BSD sockets**. No game engine, no networking library: just UDP, a small binary protocol, and a lightweight matchmaking server that helps two players on different home networks find each other and connect directly.

The "game" is deliberately tiny: up to 4 colored squares moving around a shared 2D room, with chat, ready-up, and host controls. The point is the networking underneath it.

---

## Why this project

Most multiplayer tutorials stop at `localhost`. This one covers the parts that make real networked software difficult:

| Problem | What this project does about it |
|---|---|
| Two players behind home routers can't reach each other | UDP hole punching through a signaling server, with a relay fallback |
| UDP drops, duplicates, and reorders packets | A custom reliability layer with sequence numbers and ack bitfields |
| Who decides what's true? | Host-authoritative simulation: clients send inputs, the host sends snapshots |
| Players vanish without saying goodbye | Heartbeats, timeouts, clean removal, and (stretch) host migration |
| "Works on my machine" | A network simulator flag that injects packet loss and latency |

These are general backend and systems skills (sockets, non-blocking I/O, event loops, serialization, process management, failure handling) as much as game-dev skills.

---

## Planned architecture

```
            ┌──────────────────────────────────┐
            │   Matchmaker (signaling server)  │
            │   • lobby registry (in-memory)   │
            │   • sees each peer's public      │
            │     IP:port (STUN-style)         │
            │   • relay fallback               │
            └──────────────────────────────────┘
               ▲  (1) register lobby   ▲  (2) list / join lobby
               │                       │
   ┌───────────┴──────────┐   (3)  ┌───┴──────────────────┐
   │  Host peer           │◄══════►│  Client peer         │
   │  • authoritative     │  UDP   │  • sends inputs      │
   │    lobby + world     │  hole  │  • interpolates      │
   │  • 20 Hz snapshots   │  punch │    snapshots         │
   │  • heartbeats, kick  │        │  • heartbeats        │
   └──────────────────────┘        └──────────────────────┘
```

Two executables:

- **`matchmaker`**: a small UDP server (deployable to a free-tier VPS) that keeps the list of open lobbies and introduces peers to each other.
- **`peer_client`**: the player app. It can host or join a lobby and renders the room with [raylib](https://www.raylib.com/).

---

## Scope

### MVP
- [x] **Binary protocol**: fixed packet header, explicit serialization (no JSON on the wire)
- [x] **Reliable-over-UDP**: reliable channel for lobby events (join, leave, chat, kick, ready), unreliable sequenced channel for movement
- [x] **Lobby browser**: host a named lobby (public or password-protected), list and search open lobbies
- [ ] **NAT traversal**: UDP hole punching between two different home networks, with relay through the matchmaker when punching fails (symmetric NAT). *Built and tested against simulated routers; the real cross-network test is pending.*
- [x] **Host authority**: fixed 60 Hz simulation with 20 Hz snapshots, input → simulate → snapshot, host validates every message (and host-only actions never go over the wire)
- [x] **Lobby controls**: ready-up, chat (rate-limited, unique names), kick (with a ban), toggle privacy, start/reset session
- [ ] **Resilience**: 1 s heartbeat, 5 s timeout, clean disconnects, clients return to the browser if the host drops
- [ ] **Network simulator**: `--simulate-loss 10 --simulate-lag 120` to show the protocol holds up on bad Wi-Fi

### Stretch
- [ ] **Host migration**: promote a remaining peer to host when the original host drops
- [ ] Client-side prediction and reconciliation
- [ ] Windows support (Winsock2)
- [ ] Bandwidth/RTT overlay in the client

### Out of scope
- Real gameplay, accounts, persistence, anti-cheat, encryption (the threat model is noted in `PLANNING.md`)

---

## Packet layout (draft)

```
 0               1               2               3
 0 1 2 3 4 5 6 7 0 1 2 3 4 5 6 7 0 1 2 3 4 5 6 7 0 1 2 3 4 5 6 7
├───────────────────────────────┼───────────────┼───────────────┤
│        magic (0x50 0x32)      │  packet type  │   flags       │
├───────────────────────────────┼───────────────────────────────┤
│         sequence num          │      ack (latest seq seen)    │
├───────────────────────────────┴───────────────────────────────┤
│              ack bitfield (previous 32 seqs)                  │
├───────────────────────────────────────────────────────────────┤
│        connection salt (random, chosen by the connector)      │
├───────────────────────────────────────────────────────────────┤
│                     payload (variable) ...                    │
└───────────────────────────────────────────────────────────────┘
  16-byte header · all multi-byte fields big-endian (network order)
```

---

## Tech stack

| Layer | Choice |
|---|---|
| Language | C++23 (C++20 plus `std::expected`) |
| Networking | POSIX/BSD sockets (`socket`, `sendto`, `recvfrom`, `poll`), no networking library |
| UI | raylib |
| Build | CMake |
| Tests | GoogleTest, plus a `fork()`-based local harness that spawns the matchmaker and N clients as child processes |
| Platforms | macOS and Linux first, Windows as a stretch goal |

---

## Building and running

Requires CMake 3.25+, Ninja, and a C++23 compiler (Apple Clang 16+, GCC 14+, or Clang 17+).

```bash
cmake --preset debug             # Debug build with AddressSanitizer + UBSan
cmake --build --preset debug
ctest --preset debug             # unit tests + CLI smoke tests
```

Use `release` in place of `debug` for an optimized build. Binaries end up in `build/<preset>/src/...`.

To see the wire format working, run the Phase 1 dev tool in two terminals:

```bash
./build/debug/src/tools/udp_echo/udp_echo serve 9000
./build/debug/src/tools/udp_echo/udp_echo send 127.0.0.1:9000 "hello" 5
```

### The window

Build the `ui` preset (it downloads raylib) and point the client at a matchmaker; everything else happens in the window: pick a name, browse or search lobbies, create one (name, password, 2-4 players), join, ready up, play with the arrow keys or WASD, chat (Enter), and, as host, start/reset, kick, or make the lobby private.

```bash
cmake --preset ui && cmake --build --preset ui
./build/ui/src/matchmaker/matchmaker --port 9000 &
./build/ui/src/client/peer_client --matchmaker 127.0.0.1:9000     # run it twice
```

### Headless mode

`peer_client --headless` is a text client with the same features: lines you type are chat, and commands start with `/` (`/help` lists them: `/list`, `/create`, `/join`, `/ready`, `/start`, `/reset`, `/kick`, `/private`, `/move`, `/where`, `/stats`, ...).

**Direct connection** (no matchmaker), in two terminals:

```bash
./build/debug/src/client/peer_client --headless --host --name alice                 # listens on UDP 7777
./build/debug/src/client/peer_client --headless --connect 127.0.0.1:7777 --name bob
```

**Through the matchmaker**, in three terminals:

```bash
./build/debug/src/matchmaker/matchmaker                                             # UDP 9000
./build/debug/src/client/peer_client --headless --matchmaker 127.0.0.1:9000 --name alice
#   /create friday [password]
./build/debug/src/client/peer_client --headless --matchmaker 127.0.0.1:9000 --name bob
#   /list   then   /join friday [password]
```

Joining punches through NATs automatically and falls back to relaying through the matchmaker if that fails; `/who` shows which path you're on. Add `--no-punch` to force the relay. Other commands: `/who`, `/leave`, `/quit`, `/help`. Add `--simulate-loss 20 --simulate-lag 100 --simulate-jitter 20` to any client to see the reliability layer cope with a bad network. Kill a client with `kill -9` and the others notice within 5 s.

`tests/e2e/run.sh build/debug direct|lobby` scripts both scenarios with real processes (ctest runs them too).

---

## Demo

🚧 Planned: a side-by-side GIF of two clients connecting across separate networks (home Wi-Fi and a phone hotspot).

---

## License

GPL-3.0. See [LICENSE](LICENSE).
