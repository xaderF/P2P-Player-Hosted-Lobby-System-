#pragma once

// Human-readable strings shared by the sessions.

#include <string>
#include <string_view>

#include "protocol/messages.hpp"
#include "transport/connection.hpp"

namespace p2p::client {

[[nodiscard]] inline std::string format_chat(std::string_view name, std::string_view text) {
    return "<" + std::string{name} + "> " + std::string{text};
}

[[nodiscard]] inline std::string describe(protocol::LeaveReason reason) {
    switch (reason) {
        case protocol::LeaveReason::Quit:
            return "quit";
        case protocol::LeaveReason::HostClosed:
            return "host closed the lobby";
        case protocol::LeaveReason::TimedOut:
            return "timed out";
        case protocol::LeaveReason::Kicked:
            return "kicked";
    }
    return "unknown";
}

[[nodiscard]] inline std::string describe(protocol::RejectReason reason) {
    switch (reason) {
        case protocol::RejectReason::LobbyFull:
            return "lobby is full";
        case protocol::RejectReason::VersionMismatch:
            return "incompatible version";
        case protocol::RejectReason::WrongPassword:
            return "wrong password";
        case protocol::RejectReason::Banned:
            return "you were kicked from this lobby";
    }
    return "unknown";
}

[[nodiscard]] inline std::string describe(protocol::MmErrorCode code) {
    switch (code) {
        case protocol::MmErrorCode::InvalidRequest:
            return "invalid request";
        case protocol::MmErrorCode::LobbyNotFound:
            return "lobby not found";
        case protocol::MmErrorCode::LobbyFull:
            return "lobby is full";
        case protocol::MmErrorCode::WrongPassword:
            return "wrong password";
        case protocol::MmErrorCode::ServerFull:
            return "matchmaker is full";
    }
    return "unknown";
}

[[nodiscard]] inline std::string describe(transport::CloseReason reason) {
    switch (reason) {
        case transport::CloseReason::None:
            return "closed";
        case transport::CloseReason::ConnectTimeout:
            return "could not connect (timed out)";
        case transport::CloseReason::Timeout:
            return "timed out";
        case transport::CloseReason::RemoteClosed:
            return "closed by peer";
        case transport::CloseReason::LocalClosed:
            return "closed";
        case transport::CloseReason::Replaced:
            return "reconnected";
    }
    return "unknown";
}

}  // namespace p2p::client
