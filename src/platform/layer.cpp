#include "platform/layer.hpp"

namespace p2p::platform {

std::string_view layer_name() noexcept {
    return "platform";
}

std::string layer_stack() {
    return std::string{layer_name()};
}

}  // namespace p2p::platform
