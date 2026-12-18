// libFuzzer entry point for p2p::fuzz::connection (see targets.hpp).

#include <cstddef>
#include <cstdint>
#include <span>

#include "targets.hpp"

extern "C" int LLVMFuzzerTestOneInput(  // NOLINT(readability-identifier-naming): libFuzzer ABI
    const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): libFuzzer's ABI
    p2p::fuzz::connection(std::span{reinterpret_cast<const std::byte*>(data), size});
    return 0;
}
