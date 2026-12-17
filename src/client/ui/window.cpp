#include "client/ui/window.hpp"

#include <raylib.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string_view>

#include "client/app.hpp"
#include "game/world.hpp"
#include "protocol/messages.hpp"

namespace p2p::client::ui {

namespace {

// ---------------------------------------------------------------------------
// Layout and palette
// ---------------------------------------------------------------------------

constexpr float kRoomW = game::kRoomWidth;   // 800
constexpr float kRoomH = game::kRoomHeight;  // 600
constexpr float kSideW = 320.0F;
constexpr float kChatH = 160.0F;
constexpr float kW = kRoomW + kSideW;  // 1120
constexpr float kH = kRoomH + kChatH;  // 760

constexpr Color kBg{24, 26, 32, 255};
constexpr Color kGrid{36, 39, 48, 255};
constexpr Color kPanel{16, 17, 22, 255};
constexpr Color kPanelLine{44, 47, 58, 255};
constexpr Color kText{220, 222, 230, 255};
constexpr Color kDim{150, 155, 170, 255};
constexpr Color kFaint{110, 115, 130, 255};
constexpr Color kAccent{70, 150, 240, 255};
constexpr Color kGood{90, 200, 110, 255};
constexpr Color kBad{230, 80, 70, 255};
constexpr Color kField{30, 32, 40, 255};

/// One colour per player id (1-4), readable on the dark room floor.
Color player_color(std::uint8_t id) {
    constexpr std::array<Color, 4> kColors{{
        {230, 80, 70, 255},   // red
        {70, 150, 240, 255},  // blue
        {90, 200, 110, 255},  // green
        {240, 190, 60, 255},  // yellow
    }};
    return kColors.at(static_cast<std::size_t>((id + 3) % 4));
}

int px(float v) {
    return static_cast<int>(v);
}

void text(std::string_view s, float x, float y, int size, Color c) {
    const std::string copy{s};
    DrawText(copy.c_str(), px(x), px(y), size, c);
}

int width_of(std::string_view s, int size) {
    const std::string copy{s};
    return MeasureText(copy.c_str(), size);
}

/// `s` cut (with "...") to fit `max_width` pixels.
std::string fit(std::string s, int size, float max_width) {
    if (static_cast<float>(width_of(s, size)) <= max_width) {
        return s;
    }
    while (!s.empty() && static_cast<float>(width_of(s + "...", size)) > max_width) {
        s.pop_back();
    }
    return s + "...";
}

bool inside(Rectangle r) {
    return CheckCollisionPointRec(GetMousePosition(), r);
}

// ---------------------------------------------------------------------------
// Immediate-mode widgets
// ---------------------------------------------------------------------------

enum Field : int {
    kNone = 0,
    kNameField,
    kSearchField,
    kPasswordField,
    kJoinIdField,
    kCreateNameField,
    kCreatePasswordField,
    kChatField,
};

class Widgets {
  public:
    void begin() {
        clicked_ = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        claimed_ = false;
        enter_ = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER);
        SetMouseCursor(MOUSE_CURSOR_DEFAULT);
    }
    void end() {
        if (clicked_ && !claimed_) {
            focus_ = kNone;  // clicked on nothing: stop typing
        }
        if (IsKeyPressed(KEY_ESCAPE)) {
            focus_ = kNone;
        }
    }

    bool button(Rectangle r, std::string_view label, bool enabled = true, Color tint = kAccent) {
        const bool hover = enabled && inside(r);
        const Color fill = !enabled ? kField : hover ? Fade(tint, 0.85F) : Fade(tint, 0.6F);
        DrawRectangleRounded(r, 0.2F, 6, fill);
        const int w = width_of(label, 16);
        text(label, r.x + (r.width - static_cast<float>(w)) / 2, r.y + (r.height - 16) / 2, 16,
             enabled ? RAYWHITE : kFaint);
        if (hover) {
            SetMouseCursor(MOUSE_CURSOR_POINTING_HAND);
        }
        if (hover && clicked_) {
            claimed_ = true;
            return true;
        }
        return false;
    }

    /// A one-line text box. Returns true when Enter is pressed in it.
    bool field(Field id, Rectangle r, std::string& value, std::size_t max_bytes,
               std::string_view placeholder, bool secret = false) {
        if (clicked_ && inside(r)) {
            focus_ = id;
            claimed_ = true;
        }
        const bool focused = focus_ == id;
        if (inside(r)) {
            SetMouseCursor(MOUSE_CURSOR_IBEAM);
        }
        bool submitted = false;
        if (focused) {
            for (int c = GetCharPressed(); c != 0; c = GetCharPressed()) {
                int size = 0;
                const char* utf8 = CodepointToUTF8(c, &size);
                if (c >= 0x20 && value.size() + static_cast<std::size_t>(size) <= max_bytes) {
                    value.append(utf8, static_cast<std::size_t>(size));
                }
            }
            if ((IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) &&
                !value.empty()) {
                // Drop one UTF-8 character (and its continuation bytes).
                do {
                    value.pop_back();
                } while (!value.empty() &&
                         (static_cast<unsigned char>(value.back()) & 0xC0U) == 0x80U);
            }
            if (enter_) {
                submitted = true;
                enter_ = false;  // consumed
            }
        }
        DrawRectangleRounded(r, 0.15F, 6, kField);
        DrawRectangleRoundedLinesEx(r, 0.15F, 6, focused ? 2.0F : 1.0F,
                                    focused ? kAccent : kPanelLine);
        const std::string shown = secret ? std::string(value.size(), '*') : value;
        const float ty = r.y + (r.height - 18) / 2;
        if (shown.empty() && !focused) {
            text(placeholder, r.x + 10, ty, 18, kFaint);
        } else {
            // Show the end of long text, so the caret stays visible.
            std::string visible = shown;
            while (!visible.empty() && static_cast<float>(width_of(visible, 18)) > r.width - 24) {
                visible.erase(0, 1);
            }
            text(visible, r.x + 10, ty, 18, kText);
            if (focused && std::fmod(GetTime(), 1.0) < 0.6) {
                const float cx = r.x + 12 + static_cast<float>(width_of(visible, 18));
                DrawRectangle(px(cx), px(ty), 2, 18, kText);
            }
        }
        return submitted;
    }

    void focus(Field f) { focus_ = f; }
    [[nodiscard]] Field focused() const { return focus_; }
    /// Enter pressed and no field took it.
    [[nodiscard]] bool enter() const { return enter_; }

  private:
    Field focus_ = kNone;
    bool clicked_ = false;
    bool claimed_ = false;
    bool enter_ = false;
};

std::optional<std::uint32_t> parse_id(std::string_view s) {
    std::uint32_t id = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), id);
    if (ec != std::errc{} || ptr != s.data() + s.size() || id == 0) {
        return std::nullopt;
    }
    return id;
}

}  // namespace

// ---------------------------------------------------------------------------
// Per-window state
// ---------------------------------------------------------------------------

struct Window::State {
    Widgets ui;
    bool in_room_screen = false;
    bool creating = false;

    // Browser.
    std::string name;
    std::string search;
    std::string searched;  ///< What the last refresh asked for.
    std::string password;
    std::string join_id;
    std::optional<std::uint32_t> selected;
    std::optional<platform::TimePoint> last_refresh;
    bool was_idle = false;

    // Create.
    std::string create_name;
    std::string create_password;
    std::uint8_t create_max = protocol::kMaxPlayers;

    // Room.
    std::string chat;
    bool net_overlay = false;  ///< F3.

    // Dev aid: P2P_UI_SCREENSHOT=prefix saves prefix-1.png, prefix-2.png...
    // every 2 s (up to 20), so screens can be checked without a screen grab.
    const char* shot_prefix = std::getenv("P2P_UI_SCREENSHOT");
    int frame = 0;
    int shots = 0;

    void browser(App& app, std::vector<UiAction>& out, platform::TimePoint now);
    void create_form(App& app, std::vector<UiAction>& out);
    void connecting(App& app, std::vector<UiAction>& out);
    void room(App& app, const transport::Endpoint& endpoint, const LogHistory& log,
              std::vector<UiAction>& out, platform::TimePoint now);
    void rename_if_changed(App& app, std::vector<UiAction>& out) const {
        if (!name.empty() && name != app.name()) {
            out.emplace_back(action::Rename{name});
        }
    }
};

Window::Window(const std::string& title) : s_{std::make_unique<State>()} {
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_VSYNC_HINT | FLAG_MSAA_4X_HINT);
    InitWindow(px(kW), px(kH), title.c_str());
    SetExitKey(KEY_NULL);  // Esc stops typing; it doesn't quit
    SetTargetFPS(60);
}

Window::~Window() {
    CloseWindow();
}

bool Window::close_requested() const {
    return WindowShouldClose();
}

std::uint8_t Window::held_buttons() const {
    if (!s_->in_room_screen || s_->ui.focused() != kNone) {
        return 0;
    }
    namespace button = protocol::button;
    std::uint8_t b = 0;
    if (IsKeyDown(KEY_UP) || IsKeyDown(KEY_W)) b |= button::kUp;
    if (IsKeyDown(KEY_DOWN) || IsKeyDown(KEY_S)) b |= button::kDown;
    if (IsKeyDown(KEY_LEFT) || IsKeyDown(KEY_A)) b |= button::kLeft;
    if (IsKeyDown(KEY_RIGHT) || IsKeyDown(KEY_D)) b |= button::kRight;
    return b;
}

std::vector<UiAction> Window::frame(App& app, const transport::Endpoint& endpoint,
                                    const LogHistory& log, platform::TimePoint now) {
    auto& s = *s_;
    std::vector<UiAction> out;
    if (s.name.empty()) {
        s.name = app.name();
    }

    BeginDrawing();
    ClearBackground(kBg);
    s.ui.begin();

    const auto state = app.state();
    const bool connecting = state == App::State::Joining || state == App::State::Punching ||
                            (state == App::State::InRoom && !app.in_room());
    s.in_room_screen = app.in_room();
    if (s.in_room_screen) {
        s.creating = false;
        s.room(app, endpoint, log, out, now);
    } else if (connecting) {
        s.connecting(app, out);
    } else if (s.creating) {
        s.create_form(app, out);
    } else {
        s.browser(app, out, now);
    }

    s.ui.end();
    EndDrawing();

    ++s.frame;
    if (s.shot_prefix != nullptr && s.frame % 120 == 0 && s.shots < 20) {
        const auto file = std::string{s.shot_prefix} + "-" + std::to_string(++s.shots) + ".png";
        TakeScreenshot(file.c_str());
    }
    return out;
}

// ---------------------------------------------------------------------------
// Lobby browser
// ---------------------------------------------------------------------------

void Window::State::browser(App& app, std::vector<UiAction>& out, platform::TimePoint now) {
    // Refresh on arrival, every 3 s, and shortly after the search changes.
    const bool arrived = !was_idle;
    was_idle = true;
    if (app.has_matchmaker() &&
        (arrived || !last_refresh || now - *last_refresh >= std::chrono::seconds{3} ||
         (search != searched && now - *last_refresh >= std::chrono::milliseconds{300}))) {
        out.emplace_back(action::Refresh{search});
        searched = search;
        last_refresh = now;
    }

    text("Lobby browser", 24, 22, 30, kText);
    text("Your name", kW - 380, 30, 16, kDim);
    if (ui.field(kNameField, {kW - 290, 20, 266, 36}, name, protocol::kMaxPlayerName,
                 "your name")) {
        rename_if_changed(app, out);
    }

    float y = 76;
    if (const auto& notice = app.notice()) {
        const Color c = notice->kind == LogLine::Kind::Error ? kBad : kAccent;
        DrawRectangleRounded({24, y, kW - 48, 40}, 0.2F, 6, Fade(c, 0.25F));
        text(fit(notice->text, 18, kW - 140), 40, y + 11, 18, kText);
        if (ui.button({kW - 104, y + 6, 72, 28}, "OK", true, c)) {
            out.emplace_back(action::DismissNotice{});
        }
        y += 52;
    }

    if (!app.has_matchmaker()) {
        text("No matchmaker configured: start with --matchmaker <ip:port>", 24, y + 20, 20, kBad);
        return;
    }

    ui.field(kSearchField, {24, y, 420, 38}, search, protocol::kMaxSearch, "Search lobbies");
    if (ui.button({456, y, 120, 38}, "Refresh")) {
        out.emplace_back(action::Refresh{search});
        searched = search;
        last_refresh = now;
    }
    y += 54;

    // The list.
    const Rectangle list{24, y, kW - 48, 420};
    DrawRectangleRounded(list, 0.03F, 6, kPanel);
    text("NAME", 44, y + 12, 14, kFaint);
    text("PLAYERS", kW - 300, y + 12, 14, kFaint);
    text("ACCESS", kW - 170, y + 12, 14, kFaint);
    float row_y = y + 36;
    const auto& lobbies = app.lobbies();
    if (!lobbies || lobbies->lobbies.empty()) {
        const std::string empty = lobbies ? "No open lobbies yet. Create one!" : "Loading...";
        text(empty, list.x + (list.width - static_cast<float>(width_of(empty, 20))) / 2, y + 190,
             20, kDim);
        selected.reset();
    } else {
        bool still_there = false;
        for (const auto& l : lobbies->lobbies) {
            if (row_y + 38 > list.y + list.height) {
                break;
            }
            const Rectangle row{list.x + 8, row_y, list.width - 16, 36};
            const bool is_selected = selected == l.lobby_id;
            still_there = still_there || is_selected;
            if (is_selected || inside(row)) {
                DrawRectangleRounded(row, 0.2F, 6, is_selected ? Fade(kAccent, 0.35F) : kField);
            }
            text(fit(l.name, 20, kW - 380), 44, row_y + 8, 20, kText);
            const bool full = l.players >= l.max_players;
            text(std::to_string(l.players) + " / " + std::to_string(l.max_players), kW - 300,
                 row_y + 8, 20, full ? kBad : kText);
            text(l.locked ? "password" : "open", kW - 170, row_y + 10, 16, l.locked ? kDim : kGood);
            if (inside(row) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
                selected = l.lobby_id;
                still_there = true;
            }
            row_y += 40;
        }
        if (!still_there) {
            selected.reset();
        }
    }
    y = list.y + list.height + 16;

    // Join or create.
    ui.field(kPasswordField, {24, y, 300, 38}, password, 64, "Password (if locked)", true);
    const bool join_pressed = ui.button({336, y, 170, 38}, "Join selected", selected.has_value());
    text("or by id", 524, y + 11, 16, kDim);
    const bool id_entered = ui.field(kJoinIdField, {600, y, 150, 38}, join_id, 10, "lobby id");
    const auto id = parse_id(join_id);
    const bool join_id_pressed = ui.button({760, y, 100, 38}, "Join id", id.has_value());
    if (ui.button({kW - 204, y, 180, 38}, "Create lobby", true, kGood)) {
        rename_if_changed(app, out);
        creating = true;
        was_idle = false;
    }
    if (join_pressed || ((join_id_pressed || id_entered) && id)) {
        rename_if_changed(app, out);
        out.emplace_back(
            action::Join{.lobby_id = join_pressed ? *selected : *id, .password = password});
        was_idle = false;
    }
    text("Click a lobby, then Join. Private lobbies are joined by id.", 24, kH - 30, 16, kFaint);
}

// ---------------------------------------------------------------------------
// Create lobby
// ---------------------------------------------------------------------------

void Window::State::create_form(App& app, std::vector<UiAction>& out) {
    const float x = (kW - 520) / 2;
    float y = 120;
    text("Create a lobby", x, y, 30, kText);
    y += 60;
    text("Lobby name", x, y, 16, kDim);
    if (create_name.empty() && ui.focused() == kNone) {
        ui.focus(kCreateNameField);
    }
    const bool submit = ui.field(kCreateNameField, {x, y + 22, 520, 40}, create_name,
                                 protocol::kMaxLobbyName, "e.g. friday night");
    y += 84;
    text("Password (optional)", x, y, 16, kDim);
    const bool submit2 = ui.field(kCreatePasswordField, {x, y + 22, 520, 40}, create_password, 64,
                                  "leave empty for an open lobby", true);
    y += 84;
    text("Max players", x, y, 16, kDim);
    for (std::uint8_t n = protocol::kMinPlayers; n <= protocol::kMaxPlayers; ++n) {
        const float bx = x + static_cast<float>(n - protocol::kMinPlayers) * 90;
        if (ui.button({bx, y + 22, 80, 40}, std::to_string(n), true,
                      n == create_max ? kAccent : kFaint)) {
            create_max = n;
        }
    }
    y += 100;
    const bool valid = !create_name.empty();
    if ((ui.button({x, y, 250, 44}, "Create and host", valid, kGood) || submit || submit2) &&
        valid) {
        rename_if_changed(app, out);
        out.emplace_back(action::Create{
            .name = create_name, .password = create_password, .max_players = create_max});
        creating = false;
    }
    if (ui.button({x + 270, y, 250, 44}, "Back", true, kFaint)) {
        creating = false;
    }
}

// ---------------------------------------------------------------------------
// Connecting
// ---------------------------------------------------------------------------

void Window::State::connecting(App& app, std::vector<UiAction>& out) {
    was_idle = false;
    std::string what;
    switch (app.state()) {
        case App::State::Joining:
            what = "Asking the matchmaker to let us in...";
            break;
        case App::State::Punching:
            what = "Punching through to the host's network...";
            break;
        default:
            what = "Connecting to the host...";
            break;
    }
    const std::string title =
        app.lobby_name().empty() ? "Joining a lobby" : "Joining '" + app.lobby_name() + "'";
    text(title, (kW - static_cast<float>(width_of(title, 30))) / 2, 260, 30, kText);
    text(what, (kW - static_cast<float>(width_of(what, 20))) / 2, 310, 20, kDim);
    // A little spinner.
    const float t = static_cast<float>(GetTime());
    for (int i = 0; i < 3; ++i) {
        const float phase = std::fmod(t * 2.0F + static_cast<float>(i) * 0.3F, 1.0F);
        DrawCircle(px(kW / 2 - 30 + static_cast<float>(i) * 30), 370, 6,
                   Fade(kAccent, 0.3F + 0.7F * (1.0F - phase)));
    }
    if (ui.button({(kW - 160) / 2, 420, 160, 40}, "Cancel", true, kFaint)) {
        out.emplace_back(action::Leave{});
    }
}

// ---------------------------------------------------------------------------
// Room
// ---------------------------------------------------------------------------

void Window::State::room(App& app, const transport::Endpoint& endpoint, const LogHistory& log,
                         std::vector<UiAction>& out, platform::TimePoint now) {
    was_idle = false;
    const LobbyModel* lobby = app.lobby();
    const bool host = app.is_host();
    const bool playing = lobby != nullptr && lobby->playing();

    // --- The room.
    for (float x = 0; x < kRoomW; x += 40) {
        DrawLine(px(x), 0, px(x), px(kRoomH), kGrid);
    }
    for (float y = 0; y < kRoomH; y += 40) {
        DrawLine(0, px(y), px(kRoomW), px(y), kGrid);
    }
    const float size = game::kSquareSize;
    for (const auto& p : app.room_view(now)) {
        DrawRectangleRec({p.x, p.y, size, size}, player_color(p.id));
        if (p.is_me) {
            DrawRectangleLinesEx({p.x - 3, p.y - 3, size + 6, size + 6}, 2.0F, RAYWHITE);
        }
        const std::string label = p.name + (p.is_host ? " (host)" : "");
        const auto w = static_cast<float>(width_of(label, 14));
        const float lx = std::clamp(p.x + (size - w) / 2, 4.0F, kRoomW - w - 4);
        const float ly = p.y >= 20 ? p.y - 20 : p.y + size + 4;
        text(label, lx, ly, 14, kText);
    }
    if (IsKeyPressed(KEY_F3)) {
        net_overlay = !net_overlay;
    }
    if (net_overlay) {
        const auto lines = app.net_overlay();
        float h = 8.0F + (18.0F * static_cast<float>(lines.size()));
        DrawRectangleRec({6, 6, 520, h}, Fade(BLACK, 0.6F));
        float ly = 10;
        for (const auto& line : lines) {
            text(line, 12, ly, 14, kText);
            ly += 18;
        }
    }
    if (!playing) {
        std::string hint;
        if (host) {
            hint = lobby != nullptr && lobby->can_start() ? "Everyone is ready: press Start game"
                                                          : "Waiting for everyone to press Ready";
        } else {
            const auto* me = app.client_session();
            hint = me != nullptr && me->ready() ? "You're ready. Waiting for the host to start"
                                                : "Press Ready when you're set";
        }
        const auto w = static_cast<float>(width_of(hint, 20));
        DrawRectangleRounded({(kRoomW - w) / 2 - 16, 16, w + 32, 36}, 0.3F, 6, Fade(kPanel, 0.85F));
        text(hint, (kRoomW - w) / 2, 24, 20, kText);
    }

    // --- Side panel: lobby, roster, controls.
    DrawRectangleRec({kRoomW, 0, kSideW, kRoomH}, kPanel);
    DrawLine(px(kRoomW), 0, px(kRoomW), px(kH), kPanelLine);
    const float sx = kRoomW + 16;
    const float sw = kSideW - 32;
    const std::string title = app.lobby_name().empty() ? "Lobby" : app.lobby_name();
    text(fit(title, 24, sw), sx, 16, 24, kText);
    std::string sub = playing ? "PLAYING" : "WAITING";
    if (lobby != nullptr && lobby->is_private()) {
        sub += "  ·  PRIVATE";
    }
    if (const auto id = app.lobby_id()) {
        sub += "  ·  id " + std::to_string(*id);
    }
    text(sub, sx, 48, 14, playing ? kGood : kDim);

    float y = 80;
    if (lobby != nullptr) {
        text("Players " + std::to_string(lobby->size()) + " / " +
                 std::to_string(lobby->max_players()),
             sx, y, 16, kDim);
        y += 26;
        const auto* me = app.client_session();
        const auto my_id = host ? std::optional<std::uint8_t>{lobby->host_id()}
                                : (me != nullptr ? me->player_id() : std::nullopt);
        for (const auto& m : lobby->members()) {
            const Rectangle row{sx - 6, y, sw + 12, 44};
            DrawRectangleRounded(row, 0.2F, 6, kField);
            DrawRectangle(px(sx + 4), px(y + 14), 16, 16, player_color(m.player_id));
            std::string tags;
            if (m.player_id == lobby->host_id()) {
                tags += "host";
            }
            if (m.player_id == my_id) {
                tags += tags.empty() ? "you" : ", you";
            }
            if (host && m.player_id != lobby->host_id()) {
                if (const auto addr = app.host_session()->address_of(m.player_id)) {
                    tags += tags.empty() ? app.path_to(*addr) : ", " + app.path_to(*addr);
                }
            }
            text(fit(m.name, 18, sw - 130), sx + 30, y + 6, 18, kText);
            text(tags, sx + 30, y + 26, 12, kFaint);
            if (m.player_id != lobby->host_id() && !playing) {
                text(m.ready ? "READY" : "not ready", sx + sw - 140, y + 15, 14,
                     m.ready ? kGood : kFaint);
            }
            if (host && m.player_id != lobby->host_id() &&
                ui.button({sx + sw - 54, y + 8, 54, 28}, "Kick", true, kBad)) {
                out.emplace_back(action::Kick{m.name});
            }
            y += 50;
        }
    }

    // Link quality for clients.
    if (const auto* me = app.client_session()) {
        if (const auto* conn = endpoint.connection(me->host())) {
            const auto rtt =
                std::chrono::duration_cast<std::chrono::milliseconds>(conn->rtt()).count();
            text("host link: " + app.path_to(me->host()) + ", rtt " + std::to_string(rtt) +
                     " ms (F3: details)",
                 sx, y + 4, 14, kDim);
        }
    }

    // Controls, bottom up.
    float by = kRoomH - 56;
    if (ui.button({sx, by, sw, 40}, host ? "Close lobby" : "Leave lobby", true, kBad)) {
        out.emplace_back(action::Leave{});
    }
    by -= 50;
    if (host && lobby != nullptr) {
        if (ui.button({sx, by, sw, 40}, lobby->is_private() ? "Make public" : "Make private", true,
                      kFaint)) {
            out.emplace_back(action::SetPrivate{!lobby->is_private()});
        }
        by -= 50;
        if (playing) {
            if (ui.button({sx, by, sw, 40}, "Back to lobby", true, kAccent)) {
                out.emplace_back(action::Reset{});
            }
        } else if (ui.button({sx, by, sw, 40}, "Start game", lobby->can_start(), kGood)) {
            out.emplace_back(action::Start{});
        }
    } else if (const auto* me = app.client_session(); me != nullptr && !playing) {
        if (ui.button({sx, by, sw, 40}, me->ready() ? "Not ready" : "Ready", true,
                      me->ready() ? kFaint : kGood)) {
            out.emplace_back(action::ToggleReady{});
        }
    }

    // --- Chat panel.
    DrawRectangleRec({0, kRoomH, kW, kChatH}, kPanel);
    DrawLine(0, px(kRoomH), px(kW), px(kRoomH), kPanelLine);
    constexpr int kLines = 5;
    float ly = kRoomH + 10;
    const auto first = log.size() > kLines ? log.size() - kLines : 0;
    for (auto i = first; i < log.size(); ++i) {
        const auto& line = log[i];
        const Color c = line.kind == LogLine::Kind::Chat    ? kText
                        : line.kind == LogLine::Kind::Error ? kBad
                                                            : kDim;
        text(fit(line.text, 16, kW - 32), 16, ly, 16, c);
        ly += 21;
    }
    const Rectangle input{16, kH - 46, kW - 140, 34};
    bool send = ui.field(kChatField, input, chat, protocol::kMaxChatText,
                         "Press Enter to chat (commands like /who work too)");
    send = ui.button({kW - 112, kH - 46, 96, 34}, "Send", !chat.empty()) || send;
    if (send) {
        if (!chat.empty()) {
            out.emplace_back(action::Say{chat});
            chat.clear();
        }
        ui.focus(kNone);  // back to moving
    } else if (ui.enter() && ui.focused() == kNone) {
        ui.focus(kChatField);
    }
}

}  // namespace p2p::client::ui
