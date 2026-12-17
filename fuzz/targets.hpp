#pragma once

// Fuzz targets (PLANNING.md Phase 8). Each takes arbitrary bytes and
// checks invariants, aborting with a message if one breaks. They are
// built two ways:
//
//   * as libFuzzer binaries (preset `fuzz`, needs a clang with libFuzzer):
//       build/fuzz/fuzz/fuzz_decode -max_total_time=600
//   * into p2p_tests (fuzz_replay_test.cpp), which runs each over a fixed
//     corpus and tens of thousands of seeded random inputs on every build,
//     so a regression shows up in CI without a fuzzing toolchain.

#include <cstddef>
#include <span>

namespace p2p::fuzz {

/// protocol::decode on any type byte and payload. Whatever decodes must
/// re-encode, keep its type, and decode back to the same message.
void decode(std::span<const std::byte> data);

/// wire::read_header on any bytes. Whatever parses must write back to
/// exactly the bytes it was read from.
void header(std::span<const std::byte> data);

/// Two Connections driven by the bytes as a script: queue messages, run
/// updates, deliver, drop, duplicate and reorder packets, move the clock,
/// and (in hostile mode) inject packets with arbitrary seq/ack/ack_bits/
/// flags/bodies under the right salt. Checks: nothing is delivered twice
/// or out of order on an honest network, everything queued is delivered
/// once the network heals, and in every mode the pending queue stays
/// bounded and nothing crashes or trips a sanitizer.
void connection(std::span<const std::byte> data);

}  // namespace p2p::fuzz
