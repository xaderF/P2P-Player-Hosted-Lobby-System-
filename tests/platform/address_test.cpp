#include "platform/address.hpp"

#include <gtest/gtest.h>

#include <unordered_set>

namespace p2p::platform {
namespace {

TEST(Address, FromOctetsPacksHostOrder) {
    const auto a = Address::from_octets(192, 168, 1, 20, 7777);
    EXPECT_EQ(a.ip(), 0xC0A80114U);
    EXPECT_EQ(a.port(), 7777);
}

TEST(Address, LoopbackAndAny) {
    EXPECT_EQ(Address::loopback(80).ip(), 0x7F000001U);
    EXPECT_EQ(Address::any(80).ip(), 0U);
}

TEST(Address, ToString) {
    EXPECT_EQ(Address::from_octets(10, 0, 0, 255, 65535).to_string(), "10.0.0.255:65535");
    EXPECT_EQ(Address{}.to_string(), "0.0.0.0:0");
}

TEST(Address, ParseRoundTrips) {
    for (const auto* text : {"127.0.0.1:7777", "0.0.0.0:0", "255.255.255.255:65535"}) {
        const auto parsed = Address::parse(text);
        ASSERT_TRUE(parsed.has_value()) << text;
        EXPECT_EQ(parsed->to_string(), text);
    }
}

TEST(Address, ParseRejectsMalformedInput) {
    for (const auto* text : {
             "",
             "127.0.0.1",          // no port
             "127.0.0.1:",         // empty port
             ":7777",              // no host
             "127.0.0:7777",       // three octets
             "127.0.0.1.5:7777",   // five octets
             "256.0.0.1:7777",     // octet out of range
             "127.0.0.1:65536",    // port out of range
             "127.0.0.1:-1",       // negative port
             "127..0.1:7777",      // empty octet
             "a.b.c.d:7777",       // not numbers
             "127.0.0.1:77x",      // trailing junk
             "localhost:7777",     // names are not resolved
         }) {
        EXPECT_FALSE(Address::parse(text).has_value()) << '"' << text << '"';
    }
}

TEST(Address, EqualityAndHashing) {
    const auto a = Address::loopback(1000);
    const auto b = Address::loopback(1001);
    EXPECT_EQ(a, Address::loopback(1000));
    EXPECT_NE(a, b);

    std::unordered_set<Address> set{a, b, Address::loopback(1000)};
    EXPECT_EQ(set.size(), 2U);
}

}  // namespace
}  // namespace p2p::platform
