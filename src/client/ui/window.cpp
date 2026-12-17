#include "client/ui/window.hpp"

#include <raylib.h>

#include <algorithm>
#include <array>
#include <cstdlib>

#include "game/world.hpp"
#include "protocol/messages.hpp"

namespace p2p::client::ui {

namespace {

constexpr int kRoomW = static_cast<int>(game::kRoomWidth);
constexpr int kRoomH = static_cast<int>(game::kRoomHeight);
constexpr int kBarH = 56;

/// One colour per player id (1-4), readable on the dark room floor.
Color player_color(std::uint8_t id) {
    constexpr std::array<Color, 4> kColors{{
        {230, 80, 70, 255},   // red
        {70, 150, 240, 255},  // blue
        {90, 200, 110, 255},  // green
        {240, 190, 60, 255},  // yellow
    }};
    return kColors.at(static_cast<std::size_t>((id - 1) % 4));
}

}  // namespace

void open_window(const std::string& title) {
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT);
    InitWindow(kRoomW, kRoomH + kBarH, title.c_str());
    SetTargetFPS(60);
}

void close_window() {
    CloseWindow();
}

bool close_requested() {
    return WindowShouldClose();
}

std::uint8_t held_buttons() {
    namespace button = protocol::button;
    std::uint8_t b = 0;
    if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W)) b |= button::kUp;
    if (IsKeyDown(KEY_DOWN) || IsKeyDown(KEY_S)) b |= button::kDown;
    if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A)) b |= button::kLeft;
    if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D)) b |= button::kRight;
    return b;
}

void draw_frame(const RoomView& room, const Status& status) {
    BeginDrawing();
    ClearBackground(Color{24, 26, 32, 255});

    // Floor grid, so movement reads even with one player.
    for (int x = 0; x < kRoomW; x += 40) {
        DrawLine(x, 0, x, kRoomH, Color{36, 39, 48, 255});
    }
    for (int y = 0; y < kRoomH; y += 40) {
        DrawLine(0, y, kRoomW, y, Color{36, 39, 48, 255});
    }

    if (!status.in_room) {
        const char* hint = "Not in a room. Use the terminal: /create <name> or /join <name>";
        DrawText(hint, (kRoomW - MeasureText(hint, 20)) / 2, kRoomH / 2 - 10, 20,
                 Color{150, 155, 170, 255});
    }

    const auto size = static_cast<int>(game::kSquareSize);
    for (const auto& p : room) {
        const int x = static_cast<int>(p.x);
        const int y = static_cast<int>(p.y);
        DrawRectangle(x, y, size, size, player_color(p.id));
        if (p.is_me) {
            DrawRectangleLinesEx(
                Rectangle{static_cast<float>(x) - 3, static_cast<float>(y) - 3,
                          static_cast<float>(size) + 6, static_cast<float>(size) + 6},
                2.0F, RAYWHITE);
        }
        const std::string label = p.name + (p.is_host ? " (host)" : "");
        const int w = MeasureText(label.c_str(), 14);
        // Centered above the square, but kept inside the window (and below
        // the square when it's against the top wall).
        const int lx = std::clamp(x + ((size - w) / 2), 4, kRoomW - w - 4);
        const int ly = y >= 20 ? y - 20 : y + size + 4;
        DrawText(label.c_str(), lx, ly, 14, Color{220, 222, 230, 255});
    }

    DrawRectangle(0, kRoomH, kRoomW, kBarH, Color{16, 17, 22, 255});
    DrawText(status.title.c_str(), 12, kRoomH + 9, 18, RAYWHITE);
    DrawText(status.detail.c_str(), 12, kRoomH + 32, 14, Color{150, 155, 170, 255});
    const char* keys = "arrows / WASD to move · chat in the terminal";
    DrawText(keys, kRoomW - MeasureText(keys, 14) - 12, kRoomH + 32, 14, Color{110, 115, 130, 255});
    EndDrawing();

    // Dev aid: P2P_UI_SCREENSHOT=name.png saves frame 180 (3 s in) to the
    // working directory, so the UI can be checked without a screen grab.
    static int frame = 0;
    if (++frame == 180) {
        if (const char* shot = std::getenv("P2P_UI_SCREENSHOT")) {
            TakeScreenshot(shot);
        }
    }
}

}  // namespace p2p::client::ui
