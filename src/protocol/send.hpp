#pragma once

// Typed send helpers: encode a protocol message and hand it to the
// transport on the right channel (peer messages) or connectionless
// (matchmaker messages).

#include <utility>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/codec.hpp"
#include "protocol/messages.hpp"
#include "transport/endpoint.hpp"

namespace p2p::protocol {

template <typename T>
concept PeerMessage = requires { T::kChannel; };

/// Sends a peer message on its connection. False if invalid or not connected.
template <PeerMessage T>
bool send(transport::Endpoint& endpoint, const platform::Address& to, const T& message,
          platform::TimePoint now) {
    const auto bytes = encode(Message{message});
    return bytes && endpoint.send(to, T::kChannel, std::to_underlying(T::kType), *bytes, now);
}

/// Sends any message connectionless (matchmaker traffic).
inline bool send_raw(transport::Endpoint& endpoint, const platform::Address& to,
                     const Message& message) {
    const auto bytes = encode(message);
    return bytes && endpoint.send_raw(to, type_of(message), *bytes);
}

}  // namespace p2p::protocol
