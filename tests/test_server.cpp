#include "room_protocol.hpp"
#include "room_server.hpp"
#include "test_client.hpp"
#include "test_util.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using fastrelay::DecodeWifiPacket;
using fastrelay::EncodeJoinRequest;
using fastrelay::EncodeSetGameInfo;
using fastrelay::EncodeVersionMismatch;
using fastrelay::EncodeWifiPacket;
using fastrelay::JoinRequest;
using fastrelay::kBroadcastMac;
using fastrelay::Mac;
using fastrelay::MessageId;
using fastrelay::RoomInfo;
using fastrelay::RoomServer;
using fastrelay::ServerConfig;
using fastrelay::ServerStats;
using fastrelay::u16;
using fastrelay::u32;
using fastrelay::u64;
using fastrelay::u8;
using fastrelay::WifiPacket;

constexpr int kMessageTimeoutMs = 2000;
constexpr int kNoMessageTimeoutMs = 150;

ServerConfig LoopbackConfig() {
    ServerConfig config;
    config.bind_address = "127.0.0.1";
    config.port = testclient::FreeUdpPort();
    return config;
}

bool PollRoomInfo(testclient::TestClient& client, RoomInfo* info,
                  int timeout_ms = kMessageTimeoutMs) {
    std::vector<u8> bytes;
    if (!client.PollExpect(MessageId::IdRoomInformation, &bytes, timeout_ms)) {
        return false;
    }
    return fastrelay::DecodeRoomInformation(bytes.data(), bytes.size(), info);
}

template <typename Pred>
bool WaitForStat(RoomServer& server, Pred pred, int timeout_ms = 1000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (pred(server.stats())) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

class ServerFixture {
public:
    explicit ServerFixture(ServerConfig config) : server_(std::move(config)) {
        started_ = server_.Start(&error_);
    }
    ~ServerFixture() { server_.Stop(); }

    ServerFixture(const ServerFixture&) = delete;
    ServerFixture& operator=(const ServerFixture&) = delete;

    RoomServer& server() { return server_; }
    bool started() const { return started_; }
    const std::string& error() const { return error_; }

private:
    RoomServer server_;
    std::string error_;
    bool started_ = false;
};

void TestJoinSuccessRoomInfoAndMac() {
    ServerConfig config = LoopbackConfig();
    config.room_name = "Test Room";
    config.max_members = 4;
    const u16 port = config.port;
    CHECK(port != 0);

    ServerFixture fixture(config);
    CHECK(fixture.started());
    CHECK(fixture.error().empty());
    CHECK_EQ(fixture.server().port(), port);
    CHECK_EQ(fixture.server().stats().joins, u64(0));

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "console-alice"));
    const Mac alice_mac = alice.assigned_mac();
    CHECK_EQ(alice_mac[0], u8(0x00));
    CHECK_EQ(alice_mac[1], u8(0x1F));
    CHECK_EQ(alice_mac[2], u8(0x32));
    CHECK(alice_mac != fastrelay::kNoPreferredMac);

    const RoomInfo& info = alice.last_room_info();
    CHECK_EQ(info.name, "Test Room");
    CHECK_EQ(info.member_slots, 4u);
    CHECK_EQ(info.port, port);
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (info.members.size() == 1) {
        CHECK_EQ(info.members[0].nickname, "alice");
        CHECK(info.members[0].mac == alice_mac);
        CHECK_EQ(info.members[0].game_name, "");
        CHECK_EQ(info.members[0].game_id, u64(0));
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    CHECK_EQ(fixture.server().stats().leaves, u64(0));

    // A preferred MAC is honored verbatim and announced to the room.
    testclient::TestClient bob;
    CHECK(bob.Connect("127.0.0.1", port));
    const Mac preferred = {0x00, 0x1F, 0x32, 0xAA, 0xBB, 0xCC};
    CHECK(bob.Join("bobby", "console-bob", "", preferred));
    CHECK(bob.assigned_mac() == preferred);
    CHECK(bob.assigned_mac() != alice_mac);
    CHECK_EQ(bob.last_room_info().members.size(), std::size_t(2));

    RoomInfo alice_sees;
    CHECK(PollRoomInfo(alice, &alice_sees));
    CHECK_EQ(alice_sees.members.size(), std::size_t(2));
    if (alice_sees.members.size() == 2) {
        CHECK_EQ(alice_sees.members[0].nickname, "alice");
        CHECK(alice_sees.members[0].mac == alice_mac);
        CHECK_EQ(alice_sees.members[1].nickname, "bobby");
        CHECK(alice_sees.members[1].mac == preferred);
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 2; }));
}

void TestSetGameInfoBroadcast() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));

    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info)); // bob's join announcement
    CHECK_EQ(info.members.size(), std::size_t(2));

    const std::string game = "New Super Mario Bros. 2";
    const u64 game_id = 0x000400000007AF00ull;
    CHECK(alice.Send(EncodeSetGameInfo(game, game_id)));

    RoomInfo alice_view;
    RoomInfo bob_view;
    CHECK(PollRoomInfo(alice, &alice_view));
    CHECK(PollRoomInfo(bob, &bob_view));
    for (const RoomInfo* view : {&alice_view, &bob_view}) {
        CHECK_EQ(view->members.size(), std::size_t(2));
        if (view->members.size() == 2) {
            CHECK_EQ(view->members[0].nickname, "alice");
            CHECK_EQ(view->members[0].game_name, game);
            CHECK_EQ(view->members[0].game_id, game_id);
            CHECK_EQ(view->members[1].game_name, "");
            CHECK_EQ(view->members[1].game_id, u64(0));
        }
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 2; }));
    CHECK_EQ(fixture.server().stats().leaves, u64(0));
}

void TestWrongPassword() {
    ServerConfig config = LoopbackConfig();
    config.password = "secret";
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice", "secret"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));

    testclient::TestClient wrong;
    CHECK(wrong.Connect("127.0.0.1", port));
    CHECK(!wrong.Join("mallory", "cid-mallory", "wrong"));
    CHECK_EQ(wrong.last_error(), static_cast<u8>(MessageId::IdWrongPassword));
    CHECK_EQ(wrong.last_error_payload().size(), std::size_t(1));
    CHECK_EQ(wrong.last_error_payload()[0], static_cast<u8>(MessageId::IdWrongPassword));

    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK_EQ(fixture.server().stats().joins, u64(1));
    CHECK_EQ(fixture.server().stats().leaves, u64(0));
}

void TestVersionMismatch() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient old;
    CHECK(old.Connect("127.0.0.1", port));
    CHECK(!old.Join("oldclient", "cid-old", "", fastrelay::kNoPreferredMac, 3));
    CHECK_EQ(old.last_error(), static_cast<u8>(MessageId::IdVersionMismatch));
    CHECK(old.last_error_payload() == EncodeVersionMismatch(fastrelay::kNetworkVersion));
    CHECK_EQ(fixture.server().stats().joins, u64(0));

    testclient::TestClient ok;
    CHECK(ok.Connect("127.0.0.1", port));
    CHECK(ok.Join("newclient", "cid-new"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
}

void TestNicknameRules() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));

    auto expect_name_collision = [&](const std::string& nick, const std::string& cid) {
        testclient::TestClient client;
        CHECK(client.Connect("127.0.0.1", port));
        CHECK(!client.Join(nick, cid));
        CHECK_EQ(client.last_error(), static_cast<u8>(MessageId::IdNameCollision));
    };
    expect_name_collision("alice", "cid-dup-name");
    expect_name_collision("abc", "cid-short");
    expect_name_collision("abcdefghijklmnopqrstu", "cid-long"); // 21 characters
    expect_name_collision("bad!", "cid-bad-char");
    expect_name_collision("", "cid-empty");
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    CHECK_EQ(fixture.server().stats().joins, u64(1));

    // Allowed punctuation, and the exact 4 and 20 character boundaries.
    testclient::TestClient punct;
    CHECK(punct.Connect("127.0.0.1", port));
    CHECK(punct.Join("A b_1", "cid-punct"));
    testclient::TestClient maxlen;
    CHECK(maxlen.Connect("127.0.0.1", port));
    CHECK(maxlen.Join("abcdefghijklmnopqrst", "cid-maxlen"));
    testclient::TestClient minlen;
    CHECK(minlen.Connect("127.0.0.1", port));
    CHECK(minlen.Join("abcd", "cid-minlen"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 4; }));

    RoomInfo info;
    for (int i = 0; i < 3; ++i) {
        CHECK(PollRoomInfo(alice, &info));
    }
    CHECK_EQ(info.members.size(), std::size_t(4));
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
}

void TestDuplicateAndInvalidMac() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    const Mac preferred = {0x00, 0x1F, 0x32, 0x12, 0x34, 0x56};
    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice", "", preferred));
    CHECK(alice.assigned_mac() == preferred);

    {
        testclient::TestClient dup;
        CHECK(dup.Connect("127.0.0.1", port));
        CHECK(!dup.Join("bobby", "cid-bob", "", preferred));
        CHECK_EQ(dup.last_error(), static_cast<u8>(MessageId::IdMacCollision));
    }
    {
        testclient::TestClient multicast;
        CHECK(multicast.Connect("127.0.0.1", port));
        const Mac invalid = {0x01, 0x00, 0x5E, 0x00, 0x00, 0x01};
        CHECK(!multicast.Join("carol", "cid-carol", "", invalid));
        CHECK_EQ(multicast.last_error(), static_cast<u8>(MessageId::IdMacCollision));
    }
    {
        testclient::TestClient zero;
        CHECK(zero.Connect("127.0.0.1", port));
        const Mac invalid = {0, 0, 0, 0, 0, 0};
        CHECK(!zero.Join("dave", "cid-dave", "", invalid));
        CHECK_EQ(zero.last_error(), static_cast<u8>(MessageId::IdMacCollision));
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    CHECK_EQ(fixture.server().stats().joins, u64(1));

    testclient::TestClient generated;
    CHECK(generated.Connect("127.0.0.1", port));
    CHECK(generated.Join("erin", "cid-erin"));
    const Mac gen_mac = generated.assigned_mac();
    CHECK_EQ(gen_mac[0], u8(0x00));
    CHECK_EQ(gen_mac[1], u8(0x1F));
    CHECK_EQ(gen_mac[2], u8(0x32));
    CHECK(gen_mac != preferred);
    CHECK(gen_mac != fastrelay::kNoPreferredMac);
}

void TestDuplicateAndEmptyConsoleId() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "console-1"));

    {
        testclient::TestClient dup;
        CHECK(dup.Connect("127.0.0.1", port));
        CHECK(!dup.Join("bobby", "console-1"));
        CHECK_EQ(dup.last_error(), static_cast<u8>(MessageId::IdConsoleIdCollision));
    }
    {
        testclient::TestClient empty;
        CHECK(empty.Connect("127.0.0.1", port));
        CHECK(!empty.Join("carol", ""));
        CHECK_EQ(empty.last_error(), static_cast<u8>(MessageId::IdConsoleIdCollision));
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    CHECK_EQ(fixture.server().stats().joins, u64(1));

    testclient::TestClient bob;
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "console-2"));
}

void TestFullRoom() {
    ServerConfig config = LoopbackConfig();
    config.max_members = 2;
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 2; }));
    CHECK_EQ(alice.last_room_info().member_slots, 2u);

    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(2));

    testclient::TestClient carol;
    CHECK(carol.Connect("127.0.0.1", port));
    CHECK(!carol.Join("carol", "cid-carol"));
    CHECK_EQ(carol.last_error(), static_cast<u8>(MessageId::IdRoomIsFull));
    CHECK_EQ(fixture.server().stats().joins, u64(2));
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));

    // A slot frees up after a member leaves.
    bob.Close();
    RoomInfo after_leave;
    CHECK(PollRoomInfo(alice, &after_leave));
    CHECK_EQ(after_leave.members.size(), std::size_t(1));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.leaves == 1; }));

    testclient::TestClient dave;
    CHECK(dave.Connect("127.0.0.1", port));
    CHECK(dave.Join("dave", "cid-dave"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 3; }));
}

void TestDisconnectRemovesMember() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));

    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(2));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 2; }));

    bob.Close();
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (info.members.size() == 1) {
        CHECK_EQ(info.members[0].nickname, "alice");
        CHECK(info.members[0].mac == alice.assigned_mac());
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.leaves == 1; }));
    CHECK_EQ(fixture.server().stats().joins, u64(2));

    // A peer that never joined disconnecting is not a leave and is not announced.
    testclient::TestClient lurker;
    CHECK(lurker.Connect("127.0.0.1", port));
    lurker.Close();
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK_EQ(fixture.server().stats().leaves, u64(1));

    testclient::TestClient carol;
    CHECK(carol.Connect("127.0.0.1", port));
    CHECK(carol.Join("carol", "cid-carol"));
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(2));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 3; }));
}

void TestStartBindFailure() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(fd >= 0);
    u16 port = 0;
    if (fd >= 0) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        CHECK(::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0);
        port = ntohs(bound.sin_port);
    }
    CHECK(port != 0);

    ServerConfig config;
    config.bind_address = "127.0.0.1";
    config.port = port;
    RoomServer server(config);
    std::string error = "stale";
    CHECK(!server.Start(&error));
    CHECK(!error.empty());

    if (fd >= 0) {
        ::close(fd);
    }
    error = "stale";
    CHECK(server.Start(&error));
    CHECK(error.empty());
    CHECK_EQ(server.port(), port);

    testclient::TestClient client;
    CHECK(client.Connect("127.0.0.1", port));
    CHECK(client.Join("alice", "cid-alice"));
    server.Stop();
    server.Stop();
}

void TestStopStartClean() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    RoomServer server(config);
    std::string error;
    CHECK(server.Start(&error));
    CHECK(error.empty());
    {
        std::string again;
        CHECK(!server.Start(&again));
        CHECK(!again.empty());
    }

    testclient::TestClient first;
    CHECK(first.Connect("127.0.0.1", port));
    CHECK(first.Join("alice", "cid-alice"));
    CHECK(WaitForStat(server, [](const ServerStats& s) { return s.joins == 1; }));

    server.Stop();
    server.Stop(); // idempotent
    first.Close(); // tolerates an already-stopped server

    error = "stale";
    CHECK(server.Start(&error));
    CHECK(error.empty());
    CHECK_EQ(server.port(), port);
    CHECK_EQ(server.stats().joins, u64(0));
    CHECK_EQ(server.stats().leaves, u64(0));

    testclient::TestClient second;
    CHECK(second.Connect("127.0.0.1", port));
    CHECK(second.Join("bobby", "cid-bob"));
    CHECK_EQ(second.last_room_info().members.size(), std::size_t(1));
    if (!second.last_room_info().members.empty()) {
        CHECK_EQ(second.last_room_info().members[0].nickname, "bobby");
    }
    CHECK(WaitForStat(server, [](const ServerStats& s) { return s.joins == 1; }));
    server.Stop();
    second.Close();
}

void TestMalformedPackets() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient raw;
    CHECK(raw.Connect("127.0.0.1", port));

    const std::vector<std::vector<u8>> malformed = {
        {},
        {static_cast<u8>(MessageId::IdJoinRequest)},
        {static_cast<u8>(MessageId::IdJoinRequest), 0xFF, 0xFF, 0xFF, 0xFF},
        {static_cast<u8>(MessageId::IdJoinRequest), 0x00, 0x00, 0x00, 0x09, 'a', 'b'},
        {static_cast<u8>(MessageId::IdJoinRequest), 0x00, 0x00, 0x00, 0x01, 'a',
         0x00, 0x00, 0x00, 0x05, 'x', 'y'},
        {static_cast<u8>(MessageId::IdSetGameInfo)},
        {static_cast<u8>(MessageId::IdSetGameInfo), 0xFF, 0xFF, 0xFF, 0xFF, 'x'},
        {static_cast<u8>(MessageId::IdSetGameInfo), 0x00, 0x00, 0x00, 0x04, 'g', 'a', 'm', 'e'},
        {static_cast<u8>(MessageId::IdWifiPacket)},
        {static_cast<u8>(MessageId::IdWifiPacket), 0xFF, 0xFF, 0xFF, 0xFF},
        {0x7F},
        {0xFF, 0x00, 0x01},
    };
    for (const auto& bytes : malformed) {
        CHECK(raw.Send(bytes));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(fixture.server().stats().joins, u64(0));
    CHECK_EQ(fixture.server().stats().leaves, u64(0));

    // Every proper prefix of a valid JoinRequest is ignored too.
    JoinRequest valid;
    valid.nickname = "alice";
    valid.console_id_hash = "cid-alice";
    const std::vector<u8> encoded = EncodeJoinRequest(valid);
    testclient::TestClient prefix;
    CHECK(prefix.Connect("127.0.0.1", port));
    for (std::size_t n = 0; n < encoded.size(); n += 7) {
        CHECK(prefix.Send(std::vector<u8>(encoded.begin(), encoded.begin() + n)));
    }
    CHECK(prefix.Send(std::vector<u8>(encoded.begin(), encoded.end() - 1)));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(fixture.server().stats().joins, u64(0));

    // The server is still healthy and a valid join works.
    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));

    // Malformed SetGameInfo from a joined member is rejected without corrupting state.
    const std::vector<u8> game_msg = EncodeSetGameInfo("Game", 0x1234);
    for (std::size_t n = 0; n < game_msg.size(); ++n) {
        CHECK(alice.Send(std::vector<u8>(game_msg.begin(), game_msg.begin() + n)));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));

    CHECK(alice.Send(EncodeSetGameInfo("NSMB2", 0x000400000007AF00ull)));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (!info.members.empty()) {
        CHECK_EQ(info.members[0].game_name, "NSMB2");
        CHECK_EQ(info.members[0].game_id, u64(0x000400000007AF00ull));
    }
    CHECK_EQ(fixture.server().stats().joins, u64(1));
}

WifiPacket MakeWifiPacket(WifiPacket::Type type, const Mac& transmitter, const Mac& destination,
                          const std::vector<u8>& data) {
    WifiPacket packet;
    packet.type = type;
    packet.channel = 6;
    packet.transmitter_address = transmitter;
    packet.destination_address = destination;
    packet.data = data;
    return packet;
}

std::vector<u8> SecureDataPayload() {
    return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x87, 0x6D, 0xDE, 0xAD, 0xBE, 0xEF};
}

std::vector<u8> EapolPayload() {
    return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x88, 0x8E, 0x01, 0x00, 0x00, 0x05};
}

// Joins alice and bobby and drains the room announcement bobby's join
// delivered to alice.
void JoinPair(RoomServer& server, u16 port, testclient::TestClient& alice,
              testclient::TestClient& bob) {
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(2));
    CHECK(WaitForStat(server, [](const ServerStats& s) { return s.joins == 2; }));
}

void TestBroadcastSecureDataFast() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             kBroadcastMac, SecureDataPayload());
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    std::vector<u8> echo;
    CHECK(!alice.PollPacket(&echo, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 1 && s.wifi_reliable == 0;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(1));
    CHECK_EQ(stats.wifi_reliable, u64(0));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestBeaconBroadcastFast() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Beacon, alice.assigned_mac(),
                                             kBroadcastMac, {0x01, 0x02, 0x03, 0x04});
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    std::vector<u8> echo;
    CHECK(!alice.PollPacket(&echo, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 1 && s.wifi_reliable == 0;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(1));
    CHECK_EQ(stats.wifi_reliable, u64(0));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestEapolBroadcastReliable() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             kBroadcastMac, EapolPayload());
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    std::vector<u8> echo;
    CHECK(!alice.PollPacket(&echo, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 0 && s.wifi_reliable == 1;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(1));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestAuthenticationReliable() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    // Even with a SecureData-looking payload, Authentication stays reliable.
    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Authentication, alice.assigned_mac(),
                                             kBroadcastMac, SecureDataPayload());
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    std::vector<u8> echo;
    CHECK(!alice.PollPacket(&echo, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 0 && s.wifi_reliable == 1;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(1));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestUnicastSecureDataReliableToTarget() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    testclient::TestClient carol;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));
    CHECK(carol.Connect("127.0.0.1", port));
    CHECK(carol.Join("carol", "cid-carol"));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info)); // bobby joined
    CHECK(PollRoomInfo(alice, &info)); // carol joined
    CHECK(PollRoomInfo(bob, &info));   // carol joined
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 3; }));

    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             bob.assigned_mac(), SecureDataPayload());
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    std::vector<u8> extra;
    CHECK(!carol.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 0 && s.wifi_reliable == 1;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(1));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestUnknownWifiDestination() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const Mac unknown = {0x00, 0x1F, 0x32, 0x99, 0x99, 0x99};
    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             unknown, SecureDataPayload());
    CHECK(alice.Send(EncodeWifiPacket(packet)));

    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_unknown_dest == 1;
    }));
    std::vector<u8> extra;
    CHECK(!bob.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_unknown_dest, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(0));
}

void TestReliableDataConfig() {
    ServerConfig config = LoopbackConfig();
    config.reliable_data = true;
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const WifiPacket secure = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             kBroadcastMac, SecureDataPayload());
    const std::vector<u8> encoded_secure = EncodeWifiPacket(secure);
    CHECK(alice.Send(encoded_secure));
    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded_secure);

    const WifiPacket beacon = MakeWifiPacket(WifiPacket::Type::Beacon, alice.assigned_mac(),
                                             kBroadcastMac, {0x05, 0x06});
    const std::vector<u8> encoded_beacon = EncodeWifiPacket(beacon);
    CHECK(alice.Send(encoded_beacon));
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded_beacon);

    std::vector<u8> echo;
    CHECK(!alice.PollPacket(&echo, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 2 && s.wifi_fast == 0 && s.wifi_reliable == 2;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(2));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(2));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestWifiBeforeJoinIgnored() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));

    testclient::TestClient lurker;
    CHECK(lurker.Connect("127.0.0.1", port));
    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             kBroadcastMac, SecureDataPayload());
    CHECK(lurker.Send(EncodeWifiPacket(packet)));

    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(0));
    CHECK_EQ(stats.wifi_fast, u64(0));
    CHECK_EQ(stats.wifi_reliable, u64(0));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

void TestWifiExactBytesPreserved() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const std::vector<u8> payload = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x87, 0x6D,
                                     0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0xFF, 0x7F, 0x80};
    WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                       kBroadcastMac, payload);
    packet.channel = 11;
    const std::vector<u8> encoded = EncodeWifiPacket(packet);
    CHECK(alice.Send(encoded, false));

    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == encoded);
    WifiPacket decoded;
    CHECK(DecodeWifiPacket(received.data(), received.size(), &decoded));
    CHECK(decoded.type == packet.type);
    CHECK_EQ(decoded.channel, packet.channel);
    CHECK(decoded.transmitter_address == packet.transmitter_address);
    CHECK(decoded.destination_address == packet.destination_address);
    CHECK(decoded.data == packet.data);
    CHECK(EncodeWifiPacket(decoded) == encoded);
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 1 && s.wifi_reliable == 0;
    }));
}

void TestHostRejectsOversizedPacket() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    // The client allows packets larger than the server's 64 KiB limit, so
    // ENet fragments and sends this >64 KiB join request; the server must
    // reject it at the transport limit without crashing or joining.
    testclient::TestClient oversized;
    CHECK(oversized.Connect("127.0.0.1", port));
    oversized.SetHostLimits(2 * 1024 * 1024, 2 * 1024 * 1024);

    JoinRequest request;
    request.nickname = "alice";
    request.console_id_hash = "cid-alice";
    request.token.assign(70 * 1024, 'x');
    const std::vector<u8> encoded = EncodeJoinRequest(request);
    CHECK(encoded.size() > 64 * 1024);
    CHECK(oversized.Send(encoded));

    std::vector<u8> response;
    CHECK(!oversized.PollExpect(MessageId::IdJoinSuccess, &response, 300));
    CHECK_EQ(fixture.server().stats().joins, u64(0));

    // The server is still healthy and accepts a normal join.
    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    oversized.Close();
}

void TestRoomFullWithSlots16AndLurkers() {
    ServerConfig config = LoopbackConfig();
    config.max_members = 16;
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    std::vector<std::unique_ptr<testclient::TestClient>> members;
    for (int i = 0; i < 16; ++i) {
        auto client = std::make_unique<testclient::TestClient>();
        CHECK(client->Connect("127.0.0.1", port, 1000));
        const std::string suffix = (i < 10 ? "0" : "") + std::to_string(i);
        CHECK(client->Join("user" + suffix, "cid-" + suffix, "", fastrelay::kNoPreferredMac,
                           fastrelay::kNetworkVersion, 1000));
        members.push_back(std::move(client));
    }
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 16; }));

    // Connected peers that never join must not steal the peer slots needed to
    // tell an overflow client that the room is full.
    std::vector<std::unique_ptr<testclient::TestClient>> lurkers;
    for (int i = 0; i < 4; ++i) {
        auto lurker = std::make_unique<testclient::TestClient>();
        CHECK(lurker->Connect("127.0.0.1", port, 1000));
        lurkers.push_back(std::move(lurker));
    }

    testclient::TestClient overflow;
    CHECK(overflow.Connect("127.0.0.1", port, 1000));
    CHECK(!overflow.Join("overflow", "cid-overflow", "", fastrelay::kNoPreferredMac,
                         fastrelay::kNetworkVersion, 1000));
    CHECK_EQ(overflow.last_error(), static_cast<u8>(MessageId::IdRoomIsFull));
    CHECK_EQ(fixture.server().stats().joins, u64(16));
}

void TestConsoleIdHashCap() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    const std::string max_hash(128, 'a');
    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", max_hash));

    testclient::TestClient oversized;
    CHECK(oversized.Connect("127.0.0.1", port));
    const std::string oversized_hash(129, 'b');
    CHECK(!oversized.Join("bobby", oversized_hash));
    CHECK_EQ(oversized.last_error(), static_cast<u8>(MessageId::IdConsoleIdCollision));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 1; }));
    CHECK_EQ(fixture.server().stats().joins, u64(1));

    testclient::TestClient bob;
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", std::string(128, 'c')));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 2; }));
}

void TestGameNameCap() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));

    CHECK(alice.Send(EncodeSetGameInfo("NSMB2", 1)));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (info.members.size() == 1) {
        CHECK_EQ(info.members[0].game_name, std::string("NSMB2"));
        CHECK_EQ(info.members[0].game_id, u64(1));
    }

    // Over 255 bytes is rejected without changing state or broadcasting.
    const std::string oversized(256, 'x');
    CHECK(alice.Send(EncodeSetGameInfo(oversized, 2)));
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));

    // Exactly 255 bytes is accepted.
    const std::string max_name(255, 'y');
    CHECK(alice.Send(EncodeSetGameInfo(max_name, 3)));
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (info.members.size() == 1) {
        CHECK_EQ(info.members[0].game_name, max_name);
        CHECK_EQ(info.members[0].game_id, u64(3));
    }
}

void TestThreeMemberBroadcastStats() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    testclient::TestClient carol;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));
    CHECK(carol.Connect("127.0.0.1", port));
    CHECK(carol.Join("carol", "cid-carol"));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info)); // bobby joined
    CHECK(PollRoomInfo(alice, &info)); // carol joined
    CHECK(PollRoomInfo(bob, &info));   // carol joined
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) { return s.joins == 3; }));

    // One fast broadcast is counted once, not once per recipient.
    const WifiPacket fast = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                           kBroadcastMac, SecureDataPayload());
    const std::vector<u8> fast_encoded = EncodeWifiPacket(fast);
    CHECK(alice.Send(fast_encoded));
    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == fast_encoded);
    CHECK(carol.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == fast_encoded);
    std::vector<u8> extra;
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 1 && s.wifi_reliable == 0;
    }));
    ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(1));
    CHECK_EQ(stats.wifi_reliable, u64(0));

    // One reliable broadcast is also counted once for two recipients.
    const WifiPacket reliable = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                               kBroadcastMac, EapolPayload());
    const std::vector<u8> reliable_encoded = EncodeWifiPacket(reliable);
    CHECK(alice.Send(reliable_encoded));
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == reliable_encoded);
    CHECK(carol.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == reliable_encoded);
    CHECK(!alice.PollPacket(&extra, kNoMessageTimeoutMs));
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 2 && s.wifi_fast == 1 && s.wifi_reliable == 1;
    }));
    stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(2));
    CHECK_EQ(stats.wifi_fast, u64(1));
    CHECK_EQ(stats.wifi_reliable, u64(1));
}

void TestStopSendsCloseRoom() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    RoomServer server(config);
    std::string error;
    CHECK(server.Start(&error));
    CHECK(error.empty());

    testclient::TestClient alice;
    testclient::TestClient bob;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    CHECK(bob.Connect("127.0.0.1", port));
    CHECK(bob.Join("bobby", "cid-bob"));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info)); // bobby joined
    CHECK(WaitForStat(server, [](const ServerStats& s) { return s.joins == 2; }));

    // Service both clients while Stop() runs, as real clients do, so they
    // receive and acknowledge IdCloseRoom before the server disconnects them.
    std::thread stopper([&server] { server.Stop(); });
    std::vector<u8> alice_packet;
    std::vector<u8> bob_packet;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline &&
           (alice_packet.empty() || bob_packet.empty())) {
        if (alice_packet.empty()) {
            std::vector<u8> packet;
            if (alice.PollPacket(&packet, 5) && !packet.empty() &&
                packet[0] == static_cast<u8>(MessageId::IdCloseRoom)) {
                alice_packet = std::move(packet);
            }
        }
        if (bob_packet.empty()) {
            std::vector<u8> packet;
            if (bob.PollPacket(&packet, 5) && !packet.empty() &&
                packet[0] == static_cast<u8>(MessageId::IdCloseRoom)) {
                bob_packet = std::move(packet);
            }
        }
    }
    stopper.join();

    const std::vector<u8> close = fastrelay::EncodeCloseRoom();
    CHECK(!alice_packet.empty());
    CHECK(alice_packet == close);
    CHECK(!bob_packet.empty());
    CHECK(bob_packet == close);

    alice.Close();
    bob.Close();
}

void TestPeerThrottleAndHostLimits() {
    ServerConfig config = LoopbackConfig();
    config.max_members = 4;
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient client;
    CHECK(client.Connect("127.0.0.1", port));

    std::vector<u8> ignored;
    CHECK(!client.PollPacket(&ignored, 20));
    RoomServer::TestDiagnostics diag;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    for (;;) {
        diag = fixture.server().test_diagnostics();
        if (diag.peer_throttle_valid || std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(diag.peer_throttle_valid);
    CHECK_EQ(diag.throttle_interval, u32(ENET_PEER_PACKET_THROTTLE_INTERVAL));
    CHECK_EQ(diag.throttle_acceleration, u32(ENET_PEER_PACKET_THROTTLE_SCALE));
    CHECK_EQ(diag.throttle_deceleration, u32(0));
    CHECK_EQ(diag.max_packet_size, std::size_t(64 * 1024));
    CHECK_EQ(diag.max_waiting_data, std::size_t(192 * 1024));
    CHECK_EQ(diag.host_peer_count, std::size_t(32));
}

void TestUnjoinedPeerTimesOut() {
    ServerConfig config = LoopbackConfig();
    config.max_members = 2;
    const u16 port = config.port;
    RoomServer server(config);
    server.SetUnjoinedTimeoutForTest(std::chrono::milliseconds(100));
    std::string error;
    CHECK(server.Start(&error));
    CHECK(error.empty());

    testclient::TestClient lurker;
    CHECK(lurker.Connect("127.0.0.1", port));
    CHECK(lurker.WaitDisconnect(1500));

    // A joined member is not affected by the unjoined-peer timeout.
    testclient::TestClient alice;
    CHECK(alice.Connect("127.0.0.1", port));
    CHECK(alice.Join("alice", "cid-alice"));
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(alice.Send(EncodeSetGameInfo("NSMB2", 123)));
    RoomInfo info;
    CHECK(PollRoomInfo(alice, &info));
    CHECK_EQ(info.members.size(), std::size_t(1));
    if (info.members.size() == 1) {
        CHECK_EQ(info.members[0].game_name, std::string("NSMB2"));
        CHECK_EQ(info.members[0].game_id, u64(123));
    }

    alice.Close();
    server.Stop();
}

void TestFormatStatsAndPeriodicDue() {
    ServerStats stats;
    stats.joins = 2;
    stats.leaves = 1;
    stats.wifi_rx = 10;
    stats.wifi_fast = 7;
    stats.wifi_reliable = 2;
    stats.wifi_unknown_dest = 1;
    CHECK_EQ(fastrelay::FormatStats(stats),
             std::string("joins=2 leaves=1 wifi_rx=10 wifi_fast=7 wifi_reliable=2 "
                         "wifi_unknown_dest=1"));

    const auto t0 = std::chrono::steady_clock::time_point(std::chrono::seconds(100));
    const auto interval = std::chrono::milliseconds(10000);
    CHECK(!fastrelay::PeriodicStatsDue(t0, t0, interval));
    CHECK(!fastrelay::PeriodicStatsDue(t0, t0 + std::chrono::milliseconds(9999), interval));
    CHECK(fastrelay::PeriodicStatsDue(t0, t0 + std::chrono::milliseconds(10000), interval));
    CHECK(fastrelay::PeriodicStatsDue(t0, t0 + std::chrono::milliseconds(10001), interval));
    CHECK(!fastrelay::PeriodicStatsDue(t0, t0 - std::chrono::milliseconds(1), interval));
    CHECK(!fastrelay::PeriodicStatsDue(t0, t0 + std::chrono::seconds(1),
                                       std::chrono::milliseconds(0)));
}

void TestMalformedWifiFromJoinedIgnored() {
    ServerConfig config = LoopbackConfig();
    const u16 port = config.port;
    ServerFixture fixture(config);
    CHECK(fixture.started());

    testclient::TestClient alice;
    testclient::TestClient bob;
    JoinPair(fixture.server(), port, alice, bob);

    const WifiPacket packet = MakeWifiPacket(WifiPacket::Type::Data, alice.assigned_mac(),
                                             kBroadcastMac, SecureDataPayload());
    const std::vector<u8> valid = EncodeWifiPacket(packet);

    std::vector<std::vector<u8>> malformed;
    malformed.push_back({});
    malformed.push_back({static_cast<u8>(MessageId::IdWifiPacket)});
    malformed.push_back({static_cast<u8>(MessageId::IdWifiPacket), 0xFF, 0xFF, 0xFF, 0xFF});
    for (std::size_t n = 0; n < valid.size(); ++n) {
        malformed.push_back(std::vector<u8>(valid.begin(), valid.begin() + n));
    }
    {
        std::vector<u8> bad_type = valid;
        bad_type[1] = 0xFF;
        malformed.push_back(bad_type);
    }
    {
        std::vector<u8> oversized = valid;
        oversized[15] = 0xFF;
        oversized[16] = 0xFF;
        oversized[17] = 0xFF;
        oversized[18] = 0xFF;
        malformed.push_back(oversized);
    }
    for (const auto& bytes : malformed) {
        CHECK(alice.Send(bytes));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::vector<u8> extra;
    CHECK(!bob.PollPacket(&extra, kNoMessageTimeoutMs));
    const ServerStats after_malformed = fixture.server().stats();
    CHECK_EQ(after_malformed.wifi_rx, u64(0));
    CHECK_EQ(after_malformed.wifi_fast, u64(0));
    CHECK_EQ(after_malformed.wifi_reliable, u64(0));
    CHECK_EQ(after_malformed.wifi_unknown_dest, u64(0));

    // The server is still healthy and forwards a valid packet afterwards.
    CHECK(alice.Send(valid));
    std::vector<u8> received;
    CHECK(bob.PollExpect(MessageId::IdWifiPacket, &received, kMessageTimeoutMs));
    CHECK(received == valid);
    CHECK(WaitForStat(fixture.server(), [](const ServerStats& s) {
        return s.wifi_rx == 1 && s.wifi_fast == 1 && s.wifi_reliable == 0;
    }));
    const ServerStats stats = fixture.server().stats();
    CHECK_EQ(stats.wifi_rx, u64(1));
    CHECK_EQ(stats.wifi_fast, u64(1));
    CHECK_EQ(stats.wifi_reliable, u64(0));
    CHECK_EQ(stats.wifi_unknown_dest, u64(0));
}

} // namespace

int main() {
    TestJoinSuccessRoomInfoAndMac();
    TestSetGameInfoBroadcast();
    TestWrongPassword();
    TestVersionMismatch();
    TestNicknameRules();
    TestDuplicateAndInvalidMac();
    TestDuplicateAndEmptyConsoleId();
    TestFullRoom();
    TestDisconnectRemovesMember();
    TestStartBindFailure();
    TestStopStartClean();
    TestMalformedPackets();
    TestBroadcastSecureDataFast();
    TestBeaconBroadcastFast();
    TestEapolBroadcastReliable();
    TestAuthenticationReliable();
    TestUnicastSecureDataReliableToTarget();
    TestUnknownWifiDestination();
    TestReliableDataConfig();
    TestWifiBeforeJoinIgnored();
    TestWifiExactBytesPreserved();
    TestMalformedWifiFromJoinedIgnored();
    TestHostRejectsOversizedPacket();
    TestRoomFullWithSlots16AndLurkers();
    TestConsoleIdHashCap();
    TestGameNameCap();
    TestThreeMemberBroadcastStats();
    TestStopSendsCloseRoom();
    TestPeerThrottleAndHostLimits();
    TestUnjoinedPeerTimesOut();
    TestFormatStatsAndPeriodicDue();
    return testutil::Finish();
}
