#pragma once

// A player's side of a lobby: connect to the host, introduce yourself, then
// send chat and mirror what the host broadcasts.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "client/log.hpp"
#include "client/room_view.hpp"
#include "game/interpolator.hpp"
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

    bool send_chat(std::string_view text, platform::TimePoint now);

    /// Buttons held now. Sent at once when they change, then every
    /// kInputInterval while joined (inputs are unreliable: the state is
    /// resent, so a lost packet only delays it).
    void set_buttons(std::uint8_t buttons, platform::TimePoint now);
    [[nodiscard]] std::uint8_t buttons() const noexcept { return buttons_; }

    /// Input resends.
    void tick(platform::TimePoint now);

    /// Interpolated positions to draw at `now`.
    [[nodiscard]] RoomView room_view(platform::TimePoint now);
    [[nodiscard]] const game::Interpolator& interpolator() const noexcept { return interp_; }

    /// Says goodbye, flushes, and disconnects.
    void leave(platform::TimePoint now);

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool ended() const noexcept { return state_ == State::Ended; }
    [[nodiscard]] const platform::Address& host() const noexcept { return host_; }
    [[nodiscard]] std::optional<std::uint8_t> player_id() const noexcept { return my_id_; }
    [[nodiscard]] std::vector<std::string> player_names() const;

  private:
    void on_message(const protocol::Message& message, platform::TimePoint now);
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
    std::map<std::uint8_t, std::string> roster_;  ///< id → name
    bool host_said_goodbye_ = false;

    void send_input(platform::TimePoint now);
    std::uint8_t buttons_ = 0;
    std::optional<platform::TimePoint> last_input_;
    game::Interpolator interp_;
};

}  // namespace p2p::client
