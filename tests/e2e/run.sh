#!/usr/bin/env bash
# End-to-end checks with real processes over loopback UDP.
#
#   tests/e2e/run.sh <build-dir> direct     Phase 3: direct chat with 20% loss,
#                                           then kill -9 a peer → timeout ≤ 5 s
#   tests/e2e/run.sh <build-dir> lobby      Phase 4: matchmaker create/list/join/chat
#
# Each peer reads commands from a FIFO and writes to a log file, so the
# script can type into it and wait for output.

set -euo pipefail

BUILD=${1:?usage: run.sh <build-dir> direct|lobby}
SCENARIO=${2:?usage: run.sh <build-dir> direct|lobby}
CLIENT="$BUILD/src/client/peer_client"
MATCHMAKER="$BUILD/src/matchmaker/matchmaker"

WORK=$(mktemp -d "${TMPDIR:-/tmp}/p2p-e2e.XXXXXX")
PIDS=()
NEXT_FD=9

cleanup() {
    for pid in "${PIDS[@]}"; do kill -9 "$pid" 2>/dev/null || true; done
    wait 2>/dev/null || true
    rm -rf "$WORK"
}
trap cleanup EXIT

# A random high port base so parallel runs don't collide.
BASE=$((20000 + RANDOM % 20000))

fail() {
    echo "FAIL: $*" >&2
    for f in "$WORK"/*.log; do
        echo "--- $(basename "$f")" >&2
        cat "$f" >&2
    done
    exit 1
}

# start <name> <command...>: runs a process with stdin from a FIFO.
start() {
    local name=$1; shift
    mkfifo "$WORK/$name.in"
    "$@" <"$WORK/$name.in" >"$WORK/$name.log" 2>&1 &
    PIDS+=($!)
    eval "PID_$name=$!"
    # Hold the FIFO open for writing so the reader never sees EOF early.
    # (Explicit fd numbers: macOS ships bash 3.2, without {var}> allocation.)
    NEXT_FD=$((NEXT_FD + 1))
    eval "exec $NEXT_FD>\"\$WORK/$name.in\""
    eval "FD_$name=$NEXT_FD"
}

say() {
    local fd_var="FD_$1"
    eval "printf '%s\\n' \"\$2\" >&${!fd_var}"
}

# wait_for <name> <fixed-string> [timeout-seconds]
wait_for() {
    local name=$1 text=$2 timeout=${3:-5}
    local deadline=$((SECONDS + timeout))
    until grep -qF -- "$text" "$WORK/$name.log" 2>/dev/null; do
        if ((SECONDS >= deadline)); then
            fail "$name never printed '$text' within ${timeout}s"
        fi
        sleep 0.05
    done
}

case "$SCENARIO" in
direct)
    HOST_PORT=$BASE
    start alice "$CLIENT" --headless --host --name alice --port "$HOST_PORT" --simulate-loss 20
    wait_for alice "hosting;"
    start bob "$CLIENT" --headless --connect "127.0.0.1:$HOST_PORT" --name bob --simulate-loss 20
    wait_for bob "joined the lobby"
    wait_for alice "bob joined"

    for i in 1 2 3 4 5; do say bob "message $i"; done
    say alice "hello bob"
    for i in 1 2 3 4 5; do wait_for alice "<bob> message $i"; done
    wait_for bob "<alice> hello bob"
    # In order, despite the loss.
    order=$(grep -o "<bob> message [0-9]" "$WORK/alice.log" | tr -d '\n')
    [[ $order == "<bob> message 1<bob> message 2<bob> message 3<bob> message 4<bob> message 5" ]] ||
        fail "messages out of order: $order"

    kill -9 "$PID_bob"
    killed=$SECONDS
    wait "$PID_bob" 2>/dev/null || true  # reap quietly (no "Killed: 9" notice)
    wait_for alice "bob left (timed out)" 7
    elapsed=$((SECONDS - killed))
    ((elapsed <= 6)) || fail "timeout took ${elapsed}s"

    say alice "/quit"
    wait "$PID_alice" || fail "alice exited non-zero"
    echo "PASS direct: chat in order over 20% loss; killed peer timed out in ~${elapsed}s"
    ;;

lobby)
    MM_PORT=$BASE
    start mm "$MATCHMAKER" --port "$MM_PORT"
    wait_for mm "listening on"

    start alice "$CLIENT" --headless --matchmaker "127.0.0.1:$MM_PORT" --name alice --port $((BASE + 1))
    start bob "$CLIENT" --headless --matchmaker "127.0.0.1:$MM_PORT" --name bob
    wait_for alice "lobby browser"

    say alice "/create friday"
    wait_for alice "is listed"
    wait_for mm "'friday' created"

    say bob "/list"
    wait_for bob "friday  1/4"
    say bob "/join friday"
    wait_for bob "joined the lobby"
    wait_for alice "bob joined"

    say bob "hi via the matchmaker"
    wait_for alice "<bob> hi via the matchmaker"
    say alice "welcome"
    wait_for bob "<alice> welcome"

    say alice "/leave"
    wait_for bob "host left: host closed the lobby"
    wait_for mm "closed by host"
    say bob "/list"
    wait_for bob "no open lobbies"

    say bob "/quit"
    say alice "/quit"
    wait "$PID_bob" || fail "bob exited non-zero"
    wait "$PID_alice" || fail "alice exited non-zero"
    kill -INT "$PID_mm"
    wait "$PID_mm" || fail "matchmaker didn't shut down cleanly on SIGINT"
    wait_for mm "shutting down"
    echo "PASS lobby: create → list → join → chat → host leaves → lobby unlisted"
    ;;

*)
    echo "unknown scenario '$SCENARIO'" >&2
    exit 2
    ;;
esac
