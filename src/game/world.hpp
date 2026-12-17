#pragma once

// The shared room (PLANNING.md §2.2, Game layer): its size, how fast the
// squares move, the tick rates, and how positions are squeezed into the
// i16 fields of SNAPSHOT. Host and clients must agree on all of it.

#include <chrono>
#include <cmath>
#include <cstdint>

namespace p2p::game {

/// Room size in world units (1 unit = 1 pixel at the default window size).
inline constexpr float kRoomWidth = 800.0F;
inline constexpr float kRoomHeight = 600.0F;
/// Side of a player's square. Positions are the square's top-left corner.
inline constexpr float kSquareSize = 32.0F;
/// Units per second while a direction is held (diagonals are normalized).
inline constexpr float kSpeed = 220.0F;

/// The host simulates at 60 Hz and sends a snapshot every 3rd tick (20 Hz).
inline constexpr int kTickRate = 60;
inline constexpr int kTicksPerSnapshot = 3;
inline constexpr std::chrono::microseconds kTickDuration{1'000'000 / kTickRate};
inline constexpr float kTickSeconds = 1.0F / static_cast<float>(kTickRate);
/// Clients send their held buttons this often, and at once when they change.
inline constexpr std::chrono::milliseconds kInputInterval{50};
/// A change is sent again this many times, kInputRepeatGap apart. Each
/// INPUT carries the whole held state, so a repeat is all the redundancy
/// a lost press or release needs: it then costs ~15 ms, not a full
/// kInputInterval. Two tiny extra packets per key change.
inline constexpr int kInputChangeRepeats = 2;
inline constexpr std::chrono::milliseconds kInputRepeatGap{15};
/// Clients draw the room this far behind the newest snapshot to start
/// with: three snapshot intervals, enough to ride out two consecutive lost
/// snapshots. At 100 ms (two intervals), a double loss, about every 5 s at
/// 10% loss, froze squares for 3 frames and then made them jump (found by
/// StateSyncTest.MovementIsSmoothOnABadNetwork). The Interpolator then
/// adapts it to the gaps and lateness it actually sees, within these bounds.
inline constexpr std::chrono::milliseconds kInterpolationDelay{150};
inline constexpr std::chrono::milliseconds kMinInterpolationDelay{67};  // ~1 interval + 1 tick
inline constexpr std::chrono::milliseconds kMaxInterpolationDelay{250};

/// Snapshot positions are fixed-point: 1/16 unit. The room spans 0..800
/// units, i.e. 0..12'800, well inside i16. Error after a round trip is at
/// most 1/32 unit, far below a pixel.
inline constexpr float kQuantScale = 16.0F;

[[nodiscard]] inline std::int16_t quantize(float v) noexcept {
    return static_cast<std::int16_t>(std::lround(v * kQuantScale));
}
[[nodiscard]] inline float dequantize(std::int16_t q) noexcept {
    return static_cast<float>(q) / kQuantScale;
}

}  // namespace p2p::game
