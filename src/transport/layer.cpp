#include "transport/layer.hpp"

#include "wire/layer.hpp"

namespace p2p::transport {

std::string_view layer_name() noexcept {
    return "transport";
}

std::string layer_stack() {
    return std::string{layer_name()} + ">" + wire::layer_stack();
}

}  // namespace p2p::transport
