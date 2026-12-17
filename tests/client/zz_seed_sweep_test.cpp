// Temporary: sweep NetSim seeds for the lossy chat scenario.
#include <gtest/gtest.h>
#include <iostream>
#include "support/world.hpp"
namespace p2p::client { namespace {
using namespace std::chrono_literals;
using platform::Address;
TEST(SeedSweep, LossyChat) {
    int fails = 0, joinfails = 0;
    for (std::uint32_t seed = 1; seed <= 100; ++seed) {
        test::World world;
        const Address kA = Address::from_octets(10,0,0,1,7777), kB = Address::from_octets(10,0,0,2,50001);
        transport::NetSimConfig sa{.loss = 0.20, .latency = 30ms, .jitter = 20ms, .seed = seed};
        transport::NetSimConfig sb = sa; sb.seed = seed * 7919U;
        auto& alice = world.add_client(kA, "alice", std::nullopt, sa);
        alice.app().host(0, world.now());
        auto& bob = world.add_client(kB, "bob", std::nullopt, sb);
        bob.app().connect(kA, 0, world.now());
        if (!world.run_until([&] { return bob.saw("joined the lobby"); }, 5s)) { ++joinfails; continue; }
        for (int i = 0; i < 20; ++i) { bob.app().handle_line("msg " + std::to_string(i), world.now()); world.run(250ms); }
        if (!world.run_until([&] { return alice.count("<bob> msg") == 20; }, 20s)) ++fails;
    }
    std::cout << "SWEEP fails " << fails << " joinfails " << joinfails << "\n";
}
}}
