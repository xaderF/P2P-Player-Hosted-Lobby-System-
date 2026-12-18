# Polishing for the showcase

The engineering is done. What's left is mostly how the project presents itself. A visitor decides in about 30 seconds from the top of the README, so these items are ordered by impact per hour. Tick them off as you go. Design notes and the decision log stay in [`PLANNING.md`](PLANNING.md).

**Done when:** a stranger lands on the repo, sees it working in the first screen, understands what's hard about it in the second, and can clone, build and run a demo using only the README.

---

## 1. Prove it works across real networks (highest impact)

The headline claim is "two players on different home networks connect directly". Nothing in the repo shows that yet.

- [ ] Deploy the matchmaker somewhere public (a free-tier VPS such as Fly.io, Oracle Cloud Free or a $4 droplet). Open its UDP port only.
- [ ] Run the cross-network test: one laptop on home Wi-Fi, one on a phone hotspot, both pointed at the deployed matchmaker. Use `/who` or F3 to record whether each join went **direct** or **relayed**.
- [ ] Repeat with three or four network pairs (home, hotspot, university or office Wi-Fi, a friend's house) and note the direct-vs-relayed result for each. Carrier hotspots are often symmetric NATs, so "relayed" there is expected and is a good story: the fallback works.
- [ ] Record the demo GIF: two windows side by side on different networks, squares moving and chat flowing. Keep it under ~10 s and ~5 MB. Show the F3 overlay in one window so the RTT and the direct/relayed path are visible.
- [ ] Optional: a 60–90 s video walkthrough (join, move, kill the host, everyone returns to the browser).

## 2. Rewrite the top of the README

- [ ] Remove the 🚧 **Under construction** banner. It's stale anyway: it says resilience and netlab are "next", and both are done.
- [ ] Open with a one-paragraph pitch, then the GIF straight away.
- [ ] Add a "Highlights" list of 5–6 bullets a reviewer can skim:
  - UDP hole punching with relay fallback, and relay→direct upgrade
  - A reliability layer (acks, RFC 6298 resend timing, message bundling) on raw sockets
  - Host-authoritative 60 Hz simulation, adaptive interpolation, client-side prediction
  - Tested on bad networks: simulated loss/lag/jitter, NAT models, multi-process netlab scenarios
  - Fuzzed (libFuzzer), sanitized (ASan + UBSan), statically analyzed (clang-tidy) in CI
  - "Bugs the tooling caught" (see section 4)
- [ ] Put 3–4 measured numbers near the top (see section 3).
- [ ] Rename "Planned architecture" to "Architecture" and "Packet layout (draft)" to "Packet layout" (the diagram already matches the 18-byte header).
- [ ] Tick the MVP and stretch checklists to match reality (prediction, the overlay, message packing, netlab and fuzzing are all done). Or replace the checklists with a short "What's built" section: checklists read as unfinished.
- [ ] Add CI status badges (build/test, fuzz, clang-tidy) and a license badge.

## 3. Measured numbers

Numbers make claims believable. Most of these can be scripted with netlab or the `--simulate-*` flags.

- [ ] Reliable delivery and median/95th-percentile chat latency at 0%, 10% and 30% simulated loss. Put them in a small table.
- [ ] Bandwidth per player at 20 Hz snapshots, 4 players (the `BandwidthStaysWithinBudget` test already measures it).
- [ ] The direct-vs-relayed share from the cross-network runs in section 1.
- [ ] Time to join: direct punch vs relay fallback.
- [ ] Matchmaker throughput from `MatchmakerLoad` (about 60k requests/s with sanitizers; measure a release build too).
- [ ] Optional: a chart of the adaptive interpolation delay over a run with a loss burst. It shows a design decision working.

## 4. Explain the interesting parts

Reviewers remember stories, not features.

- [ ] A "How NAT traversal works here" section with one diagram: register, introduce, simultaneous punch, success or relay fallback, later upgrade to direct.
- [ ] Sequence diagrams in `docs/`: the connect handshake with salt, a reliable resend with backoff, hole punching, and the relay fallback. Mermaid renders natively on GitHub.
- [ ] A "Bugs the tooling caught" section, with real examples from the decision log:
  - The connection fuzzer found that one network stall stretched resend waits to ~16 s (fixed with a 1 s cap).
  - netlab found that re-listed lobbies showed a stale player count after a matchmaker restart.
  - A test caught that a naive rate-limiter cap would let a spoofed flood lock out every player (now fails open).
  - Seed sweeps tuned the resend ceiling (300 ms: 0 failures in 100 seeds vs 7 in 40 at 1 s).
- [ ] A short "Threat model" section (PLANNING §6 has the draft): what a spoofer, a malicious client and a malicious host can and can't do.
- [ ] A "Lessons learned" section: 4–6 honest bullets (for example: "never acked" isn't "lost"; the RTO needs an upper bound; test the fallback path as hard as the happy path).
- [ ] Link the decision log from the README as "Why it's built this way". It's one of the strongest parts of the repo.

## 5. Make it easy to run

- [ ] A Quickstart that works copy-paste on a fresh macOS and Ubuntu machine: dependencies, then build, then run a matchmaker and two clients on localhost in three terminals.
- [ ] A Dockerfile for the matchmaker, plus the chosen provider's config, so redeploying is one command.
- [ ] Prebuilt binaries in a GitHub Release (macOS arm64 and Linux x86_64) built by a release workflow, so people can try it without compiling.
- [ ] Point the default `--matchmaker` (or a documented address) at your deployed server, so two strangers can actually find each other.
- [ ] A `scripts/demo.sh` that starts a local matchmaker and two headless clients with simulated loss, for a 10-second "see it work" with no setup.

## 6. Repository hygiene

- [ ] Squash or tidy the auto-commit history ("save", "backup", "mini save") before sharing, or at least make sure the newest commits have descriptive messages. Recruiters do read commit logs.
- [ ] Make sure CI is green on GitHub. The new `fuzz` and `clang-tidy` jobs haven't run there yet: clang-tidy 18 in CI may flag something that 21 didn't locally.
- [ ] Add a short `CONTRIBUTING`-style "Project layout" section to the README: `src/` layers, `tests/`, `fuzz/`, the netlab scenarios.
- [ ] Add a repo description, topics (`udp`, `nat-traversal`, `hole-punching`, `networking`, `cpp23`, `multiplayer`) and a social preview image (a frame from the GIF).

## 7. Before announcing a public matchmaker

Security work from the earlier review. It isn't needed for a demo among friends, but do it before you post a public address. Already done: per-lobby join limits, a per-IP lobby cap, introduced-only connections to listed hosts, a bounded rate-limiter table, and the 1 s resend cap (see the decision log).

- [x] A per-lobby secret token returned by CREATE and required on MM_HEARTBEAT and CLOSE_LOBBY (done 2026-12-17, with: forged HELLOs can't replace a live player, and kicks ban the IP for 10 minutes).
- [ ] Password challenge-response: the host sends a random nonce, and the joiner answers with a keyed hash (e.g. HMAC-SHA-256 or BLAKE2) of the nonce, keyed by the password. The password never crosses the wire and a sniffed answer can't be replayed. Today the 32-bit FNV hash is sent in clear and works as the password for anyone who sees it. Pairs well with client identity keys (libsodium) for bans that survive an IP change.
- [ ] Pad LIST_LOBBIES requests to the size of a typical reply, so the matchmaker can't be used as a ~30× reflection amplifier.
- [ ] Restrict lobby and player names to printable ASCII (or a vetted Unicode subset), so no one can spoof names with lookalike characters or bidirectional-text tricks.
- [ ] Cap packets read per loop pass, so a flood can't starve timers and heartbeats.
- [ ] Watch the matchmaker's one-minute stats line after launch (rate-limited, invalid, relay denied); spikes mean abuse.

## 8. Optional extras that demo well

Only after sections 1–5. Each is a nice talking point, not a requirement.

- [ ] A Wireshark Lua dissector for the protocol. A screenshot of decoded packets is a striking README image.
- [ ] NAT type detection (a second matchmaker port), so a symmetric NAT skips the 3 s punch and relays at once.
- [ ] Delta-compressed snapshots.
- [ ] IPv6 / dual-stack.
- [ ] Host migration: the hardest and most impressive stretch item, but it's multi-day work (election, state handoff, re-introducing players who have no path to each other).
