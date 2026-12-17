// Puncher on its own: probes, answers, and the 3 s fallback deadline.

#include "client/puncher.hpp"

#include <gtest/gtest.h>

#include <vector>

#include "protocol/codec.hpp"
#include "support/memory_network.hpp"

namespace p2p::client {
namespace {

using namespace std::chrono_literals;
using platform::Address;
using platform::TimePoint;

constexpr std::uint32_t kLobby = 42;
constexpr Address kSelf = Address::from_octets(198, 51, 100, 1, 7777);
constexpr Address kPeerPublic = Address::from_octets(203, 0, 113, 9, 40000);
constexpr Address kPeerLan = Address::from_octets(192, 168, 1, 20, 50000);
constexpr Address kStranger = Address::from_octets(192, 0, 2, 66, 1234);

class PuncherTest : public ::testing::Test {
  protected:
    /// Punch probes that reached `at`, decoded.
    std::vector<std::pair<Address, protocol::Punch>> probes_at(const Address& at) {
        std::vector<std::pair<Address, protocol::Punch>> out;
        while (auto d = net.take(at)) {
            wire::BufferReader r{d->data};
            const auto header = wire::read_header(r);
            EXPECT_TRUE(header.has_value());
            const auto m = protocol::decode(header->type, r.read_remaining());
            EXPECT_TRUE(m.has_value());
            out.emplace_back(d->from, std::get<protocol::Punch>(*m));
        }
        return out;
    }

    test::MemoryNetwork net;
    test::MemoryIo io{net, kSelf};
    transport::Endpoint endpoint{io};
    TimePoint now{};
};

TEST_F(PuncherTest, ProbesEveryCandidateOnEachInterval) {
    Puncher p{endpoint, kLobby, {kPeerPublic, kPeerLan}, now};
    p.tick(now);
    EXPECT_EQ(probes_at(kPeerPublic).size(), 1U);
    EXPECT_EQ(probes_at(kPeerLan).size(), 1U);

    p.tick(now + 20ms);  // not due yet
    EXPECT_TRUE(probes_at(kPeerPublic).empty());
    p.tick(now + 50ms);
    const auto probes = probes_at(kPeerPublic);
    ASSERT_EQ(probes.size(), 1U);
    EXPECT_EQ(probes[0].second.lobby_id, kLobby);
    EXPECT_FALSE(probes[0].second.reply);
    EXPECT_EQ(p.probes_sent(), 4);
}

TEST_F(PuncherTest, SkipsUnusableAndDuplicateCandidates) {
    Puncher p{endpoint,
              kLobby,
              {kPeerPublic, Address::any(5000), Address::from_octets(1, 2, 3, 4, 0), kPeerPublic},
              now};
    EXPECT_EQ(p.candidates(), std::vector<Address>{kPeerPublic});
}

TEST_F(PuncherTest, NoUsableCandidatesMeansStraightToRelay) {
    Puncher p{endpoint, kLobby, {Address::any(5000)}, now};
    EXPECT_EQ(p.status(), Puncher::Status::TimedOut);
}

TEST_F(PuncherTest, AProbeFromTheirSideIsAnsweredButIsNotYetDirect) {
    Puncher p{endpoint, kLobby, {kPeerPublic, kPeerLan}, now};
    p.tick(now);
    probes_at(kPeerLan);

    EXPECT_TRUE(p.on_punch(kPeerLan, protocol::Punch{.lobby_id = kLobby, .reply = false}));
    // They learn that they can reach us...
    const auto replies = probes_at(kPeerLan);
    ASSERT_EQ(replies.size(), 1U);
    EXPECT_TRUE(replies[0].second.reply);
    // ...but nothing proves our packets reach them yet: keep punching.
    EXPECT_EQ(p.status(), Puncher::Status::Punching);
    EXPECT_FALSE(p.direct());

    // Their reply to one of our probes does.
    EXPECT_TRUE(p.on_punch(kPeerLan, protocol::Punch{.lobby_id = kLobby, .reply = true}));
    EXPECT_EQ(p.status(), Puncher::Status::Direct);
    EXPECT_EQ(p.direct(), kPeerLan);
}

TEST_F(PuncherTest, ProbesAloneTimeOut) {
    // One-way path: their probes arrive, but our replies never come back.
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    for (auto t = now; t < now + 3s; t += 50ms) {
        p.tick(t);
        p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby, .reply = false});
    }
    p.tick(now + 3s);
    EXPECT_EQ(p.status(), Puncher::Status::TimedOut);
}

TEST_F(PuncherTest, AReplyMeansDirectAndIsNotAnsweredAgain) {
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    EXPECT_TRUE(p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby, .reply = true}));
    EXPECT_EQ(p.status(), Puncher::Status::Direct);
    EXPECT_TRUE(probes_at(kPeerPublic).empty());  // no reply ping-pong
}

TEST_F(PuncherTest, KeepsAnsweringProbesAfterSucceeding) {
    // Our reply may be lost; the peer keeps probing until one gets through.
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby, .reply = true});
    p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby, .reply = false});
    EXPECT_EQ(probes_at(kPeerPublic).size(), 1U);
}

TEST_F(PuncherTest, IgnoresStrangersAndOtherLobbies) {
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    EXPECT_FALSE(p.on_punch(kStranger, protocol::Punch{.lobby_id = kLobby}));
    EXPECT_FALSE(p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby + 1}));
    EXPECT_EQ(p.status(), Puncher::Status::Punching);
    // Never answers a stranger: that would make us a reflector.
    EXPECT_TRUE(probes_at(kStranger).empty());
}

TEST_F(PuncherTest, DeadlineIsTheNextProbeUntilDone) {
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    EXPECT_EQ(p.next_deadline(), now);  // first probe due at once
    p.tick(now);
    EXPECT_EQ(p.next_deadline(), now + PuncherConfig{}.interval);
    p.on_punch(kPeerPublic, protocol::Punch{.lobby_id = kLobby, .reply = true});
    EXPECT_EQ(p.next_deadline(), platform::TimePoint::max());
}

TEST_F(PuncherTest, TimesOutAfterThreeSeconds) {
    Puncher p{endpoint, kLobby, {kPeerPublic}, now};
    p.tick(now + 2999ms);
    EXPECT_EQ(p.status(), Puncher::Status::Punching);
    p.tick(now + 3s);
    EXPECT_EQ(p.status(), Puncher::Status::TimedOut);
    probes_at(kPeerPublic);
    p.tick(now + 4s);
    EXPECT_TRUE(probes_at(kPeerPublic).empty());  // stops probing
}

}  // namespace
}  // namespace p2p::client
