#include "wire/layer.hpp"

#include "platform/layer.hpp"

namespace p2p::wire {

std::string_view layer_name() noexcept {
    return "wire";
}

std::string layer_stack() {
    return std::string{layer_name()} + ">" + platform::layer_stack();
}

}  // namespace p2p::wire
