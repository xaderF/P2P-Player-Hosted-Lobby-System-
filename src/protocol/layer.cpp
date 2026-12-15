#include "protocol/layer.hpp"

#include "transport/layer.hpp"

namespace p2p::protocol {

std::string_view layer_name() noexcept {
    return "protocol";
}

std::string layer_stack() {
    return std::string{layer_name()} + ">" + transport::layer_stack();
}

}  // namespace p2p::protocol
