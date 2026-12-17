// The pure step function: movement, normalization, walls, determinism.

#include "game/simulation.hpp"

#include <gtest/gtest.h>

#include <set>
#include <utility>

#include "game/world.hpp"

namespace p2p::game {
namespace {

namespace button = protocol::button;

WorldState one_player(std::uint8_t buttons, float x = 300.0F, float y = 300.0F) {
    WorldState w;
    w.players.push_back({.id = 1, .x = x, .y = y, .buttons = buttons});
    return w;
}

WorldState run(WorldState w, int ticks) {
    for (int i = 0; i < ticks; ++i) {
        w = step(w, kTickSeconds);
    }
    return w;
}

TEST(Simulation, StandingStillGoesNowhereButTimeAdvances) {
    const auto w = run(one_player(0), 10);
    EXPECT_EQ(w.tick, 10U);
    EXPECT_FLOAT_EQ(w.players[0].x, 300.0F);
    EXPECT_FLOAT_EQ(w.players[0].y, 300.0F);
}

TEST(Simulation, OneSecondOfRightMovesKSpeedUnits) {
    const auto w = run(one_player(button::kRight), kTickRate);
    EXPECT_NEAR(w.players[0].x, 300.0F + kSpeed, 0.01F);
    EXPECT_FLOAT_EQ(w.players[0].y, 300.0F);
}

TEST(Simulation, EachDirectionMovesTheRightWay) {
    const auto up = step(one_player(button::kUp), kTickSeconds).players[0];
    const auto down = step(one_player(button::kDown), kTickSeconds).players[0];
    const auto left = step(one_player(button::kLeft), kTickSeconds).players[0];
    EXPECT_LT(up.y, 300.0F);
    EXPECT_GT(down.y, 300.0F);
    EXPECT_LT(left.x, 300.0F);
}

TEST(Simulation, DiagonalsAreNotFaster) {
    const auto p = step(one_player(button::kRight | button::kDown), kTickSeconds).players[0];
    const float dx = p.x - 300.0F;
    const float dy = p.y - 300.0F;
    EXPECT_NEAR(std::sqrt((dx * dx) + (dy * dy)), kSpeed * kTickSeconds, 1e-4F);
    EXPECT_NEAR(dx, dy, 1e-5F);
}

TEST(Simulation, OppositeButtonsCancel) {
    const auto p = run(one_player(button::kLeft | button::kRight), 30).players[0];
    EXPECT_FLOAT_EQ(p.x, 300.0F);
}

TEST(Simulation, SquaresStayInsideTheRoom) {
    const auto top_left = run(one_player(button::kUp | button::kLeft, 5, 5), 60).players[0];
    EXPECT_FLOAT_EQ(top_left.x, 0.0F);
    EXPECT_FLOAT_EQ(top_left.y, 0.0F);
    const auto bottom_right = run(one_player(button::kDown | button::kRight), 600).players[0];
    EXPECT_FLOAT_EQ(bottom_right.x, kRoomWidth - kSquareSize);
    EXPECT_FLOAT_EQ(bottom_right.y, kRoomHeight - kSquareSize);
}

TEST(Simulation, IsDeterministic) {
    WorldState w;
    add_player(w, 1);
    add_player(w, 2);
    w.players[0].buttons = button::kRight | button::kUp;
    w.players[1].buttons = button::kLeft;
    EXPECT_EQ(run(w, 500), run(w, 500));
}

TEST(Simulation, PlayersSpawnInDifferentCornersInsideTheRoom) {
    std::set<std::pair<float, float>> spots;
    for (std::uint8_t id = 1; id <= protocol::kMaxPlayers; ++id) {
        const auto p = spawn(id);
        EXPECT_GE(p.x, 0.0F);
        EXPECT_GE(p.y, 0.0F);
        EXPECT_LE(p.x, kRoomWidth - kSquareSize);
        EXPECT_LE(p.y, kRoomHeight - kSquareSize);
        spots.emplace(p.x, p.y);
    }
    EXPECT_EQ(spots.size(), protocol::kMaxPlayers);
}

TEST(Simulation, AddAndRemoveKeepPlayersSortedAndUnique) {
    WorldState w;
    add_player(w, 3);
    add_player(w, 1);
    add_player(w, 3);
    ASSERT_EQ(w.players.size(), 2U);
    EXPECT_EQ(w.players[0].id, 1);
    remove_player(w, 1);
    ASSERT_EQ(w.players.size(), 1U);
    EXPECT_EQ(w.players[0].id, 3);
    EXPECT_EQ(w.find(1), nullptr);
}

TEST(Simulation, SnapshotsQuantizeWithinASixteenthOfAUnit) {
    WorldState w;
    w.tick = 99;
    w.players.push_back({.id = 2, .x = 123.456F, .y = kRoomHeight - kSquareSize});
    const auto snap = to_snapshot(w);
    EXPECT_EQ(snap.tick, 99U);
    ASSERT_EQ(snap.players.size(), 1U);
    EXPECT_NEAR(dequantize(snap.players[0].x), 123.456F, 1.0F / 32.0F);
    EXPECT_NEAR(dequantize(snap.players[0].y), kRoomHeight - kSquareSize, 1.0F / 32.0F);
}

TEST(Simulation, TheWholeRoomFitsInAnI16) {
    EXPECT_LT(kRoomWidth * kQuantScale, 32767.0F);
    EXPECT_LT(kRoomHeight * kQuantScale, 32767.0F);
}

}  // namespace
}  // namespace p2p::game
