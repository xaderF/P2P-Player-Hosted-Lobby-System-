#pragma once

// A player's side of a lobby: connect to the host, introduce yourself, then
// send chat, input and "ready", and mirror what the host broadcasts: the
// LobbyModel from LOBBY_STATE, positions from snapshots.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/chat_budget.hpp"
#include "client/lobby_model.hpp"
#include "client/log.hpp"
#include "client/room_view.hpp"
#include "game/interpolator.hpp"
#include "game/predictor.hpp"
#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {

class ClientSession {
  public:
    enum class State : std::uint8_t {
        Connecting,  ///< Transport handshake in progress.
        Joining,     ///< ConnectRequest sent; waiting for accept or reject.
        Joined,
        Ended,
    };

    ClientSession(transport::Endpoint& endpoint, platform::Address host, std::string name,
                  std::uint32_t password_hash, LogSink log);

    /// Starts the transport handshake. Returns false if the endpoint refused.
    bool start(platform::TimePoint now);

    void on_event(const transport::Event& event, platform::TimePoint now);

    enum class ChatResult : std::uint8_t { Sent, NotJoined, Invalid, TooFast };
    /// Sends a chat line, pacing ourselves to kClientChatLimit.
    ChatResult send_chat(std::string_view text, platform::TimePoint now);

    /// Asks the host to mark us (un)ready. The host decides; our copy
    /// changes when its LOBBY_STATE arrives. False if not joined.
    bool set_ready(bool ready, platform::TimePoint now);
    /// Our ready flag as the host last told us.
    [[nodiscard]] bool ready() const;

    /// Buttons held now. Sent at once when they change, then every
    /// kInputInterval while joined (inputs are unreliable: the state is
    /// resent, so a lost packet only delays it).
    void set_buttons(std::uint8_t buttons, platform::TimePoint now);
    [[nodiscard]] std::uint8_t buttons() const noexcept { return buttons_; }

    /// Input resends.
    void tick(platform::TimePoint now);
    /// When tick() next has an input to send (max() if none).
    [[nodiscard]] platform::TimePoint next_deadline() const noexcept;

    /// Interpolated positions to draw at `now`.
    [[nodiscard]] RoomView room_view(platform::TimePoint now);
    [[nodiscard]] const game::Interpolator& interpolator() const noexcept { return interp_; }
    /// Our own square, predicted (game/predictor.hpp).
    [[nodiscard]] const game::Predictor& predictor() const noexcept { return predictor_; }

    /// Says goodbye, flushes, and disconnects.
    void leave(platform::TimePoint now);

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool ended() const noexcept { return state_ == State::Ended; }
    [[nodiscard]] const platform::Address& host() const noexcept { return host_; }
    [[nodiscard]] std::optional<std::uint8_t> player_id() const noexcept { return my_id_; }
    [[nodiscard]] std::vector<std::string> player_names() const;
    /// The host's lobby, as of its last LOBBY_STATE (empty until then).
    [[nodiscard]] const LobbyModel& lobby() const noexcept { return lobby_; }
    /// Our name as the host assigned it (it may add "#2").
    [[nodiscard]] std::string my_name() const;
    /// Why the session ended, for the lobby browser's banner.
    [[nodiscard]] const std::string& end_reason() const noexcept { return end_reason_; }
    [[nodiscard]] LogLine::Kind end_kind() const noexcept { return end_kind_; }
    [[nodiscard]] bool kicked() const noexcept { return kicked_; }

  private:
    void on_message(const protocol::Message& message, platform::TimePoint now);
    void on_lobby_state(const protocol::LobbyState& state);
    void end(std::string why, LogLine::Kind kind, platform::TimePoint now);
    void log(LogLine::Kind kind, std::string text) const;

    transport::Endpoint& endpoint_;
    platform::Address host_;
    std::string name_;
    std::uint32_t password_hash_;
    LogSink log_;

    State state_ = State::Connecting;
    std::optional<std::uint8_t> my_id_;
    std::uint8_t host_id_ = 0;
    LobbyModel lobby_;
    bool have_lobby_ = false;
    bool host_said_goodbye_ = false;
    bool kicked_ = false;
    std::optional<ChatBudget> chat_budget_;  ///< Starts full on the first line.
    std::string end_reason_;
    LogLine::Kind end_kind_ = LogLine::Kind::Info;

    void send_input(platform::TimePoint now);
    std::uint8_t buttons_ = 0;
    std::optional<platform::TimePoint> last_input_;
    int input_repeats_left_ = 0;  ///< Repeats of the latest change still to send.
    platform::TimePoint next_input_repeat_{};
    game::Interpolator interp_;

    void on_snapshot_for_prediction(const protocol::Snapshot& snapshot, platform::TimePoint now);
    [[nodiscard]] platform::Duration prediction_settle_time() const;
    game::Predictor predictor_;
    std::optional<std::uint32_t> last_snapshot_tick_;
};

}  // namespace p2p::client
