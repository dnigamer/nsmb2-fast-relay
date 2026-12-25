#include "room_protocol.hpp"
#include "test_util.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using fastrelay::Mac;
using fastrelay::MessageId;
using fastrelay::RoomInfo;
using fastrelay::WifiPacket;

std::string Hex(const std::vector<fastrelay::u8>& data) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (fastrelay::u8 b : data) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0F]);
    }
    return out;
}

void AppendString(std::vector<fastrelay::u8>* out, const std::string& s) {
    const fastrelay::u32 n = static_cast<fastrelay::u32>(s.size());
    out->push_back(static_cast<fastrelay::u8>(n >> 24));
    out->push_back(static_cast<fastrelay::u8>(n >> 16));
    out->push_back(static_cast<fastrelay::u8>(n >> 8));
    out->push_back(static_cast<fastrelay::u8>(n));
    out->insert(out->end(), s.begin(), s.end());
}

void TestConstants() {
    CHECK_EQ(fastrelay::kNetworkVersion, 4u);
    CHECK_EQ(fastrelay::kSecureDataEtherType, static_cast<fastrelay::u16>(0x876D));
    CHECK(fastrelay::kBroadcastMac == (Mac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
    CHECK(fastrelay::kNoPreferredMac == (Mac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdJoinRequest), 1u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdJoinSuccess), 2u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdRoomInformation), 3u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdSetGameInfo), 4u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdWifiPacket), 5u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdChatMessage), 6u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdNameCollision), 7u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdMacCollision), 8u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdVersionMismatch), 9u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdWrongPassword), 10u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdCloseRoom), 11u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdRoomIsFull), 12u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdConsoleIdCollision), 13u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdStatusMessage), 14u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdHostKicked), 15u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdHostBanned), 16u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModKick), 17u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModBan), 18u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModUnban), 19u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModGetBanList), 20u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModBanListResponse), 21u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModPermissionDenied), 22u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdModNoSuchUser), 23u);
    CHECK_EQ(static_cast<fastrelay::u8>(MessageId::IdJoinSuccessAsMod), 24u);
}

void TestJoinRequest() {
    fastrelay::JoinRequest req;
    req.nickname = "alice";
    req.console_id_hash = "h";
    req.preferred_mac = {0x00, 0x1F, 0x32, 0xAA, 0xBB, 0xCC};
    req.version = 0x01020304u;
    req.password = "pw";
    req.token = "tok";

    const std::vector<fastrelay::u8> enc = fastrelay::EncodeJoinRequest(req);
    std::vector<fastrelay::u8> expected;
    expected.push_back(static_cast<fastrelay::u8>(MessageId::IdJoinRequest));
    AppendString(&expected, "alice");
    AppendString(&expected, "h");
    expected.insert(expected.end(), req.preferred_mac.begin(), req.preferred_mac.end());
    expected.insert(expected.end(), {0x01, 0x02, 0x03, 0x04});
    AppendString(&expected, "pw");
    AppendString(&expected, "tok");
    CHECK_EQ(Hex(enc), Hex(expected));

    fastrelay::JoinRequest decoded;
    CHECK(fastrelay::DecodeJoinRequest(enc.data(), enc.size(), &decoded));
    CHECK_EQ(decoded.nickname, req.nickname);
    CHECK_EQ(decoded.console_id_hash, req.console_id_hash);
    CHECK(decoded.preferred_mac == req.preferred_mac);
    CHECK_EQ(decoded.version, req.version);
    CHECK_EQ(decoded.password, req.password);
    CHECK_EQ(decoded.token, req.token);

    // Every proper prefix is rejected.
    for (std::size_t n = 0; n < enc.size(); ++n) {
        fastrelay::JoinRequest part;
        CHECK(!fastrelay::DecodeJoinRequest(enc.data(), n, &part));
    }

    // A string length beyond the packet is rejected (including 4 GB).
    {
        const fastrelay::u8 bad[] = {static_cast<fastrelay::u8>(MessageId::IdJoinRequest),
                                     0xFF, 0xFF, 0xFF, 0xFF};
        fastrelay::JoinRequest out;
        CHECK(!fastrelay::DecodeJoinRequest(bad, sizeof(bad), &out));
    }
    {
        const fastrelay::u8 bad[] = {static_cast<fastrelay::u8>(MessageId::IdJoinRequest),
                                     0x00, 0x00, 0x00, 0x09, 'a', 'b'};
        fastrelay::JoinRequest out;
        CHECK(!fastrelay::DecodeJoinRequest(bad, sizeof(bad), &out));
    }
    // Wrong message id is rejected.
    {
        std::vector<fastrelay::u8> wrong = enc;
        wrong[0] = static_cast<fastrelay::u8>(MessageId::IdJoinSuccess);
        fastrelay::JoinRequest out;
        CHECK(!fastrelay::DecodeJoinRequest(wrong.data(), wrong.size(), &out));
    }
    // Truncated string length prefix is rejected.
    {
        const fastrelay::u8 bad[] = {static_cast<fastrelay::u8>(MessageId::IdJoinRequest), 0x00, 0x00};
        fastrelay::JoinRequest out;
        CHECK(!fastrelay::DecodeJoinRequest(bad, sizeof(bad), &out));
    }
}

void TestJoinSuccess() {
    const Mac mac = {0x00, 0x1F, 0x32, 0x01, 0x02, 0x03};
    const std::vector<fastrelay::u8> enc = fastrelay::EncodeJoinSuccess(mac);
    const std::vector<fastrelay::u8> expected = {static_cast<fastrelay::u8>(MessageId::IdJoinSuccess),
                                                  0x00, 0x1F, 0x32, 0x01, 0x02, 0x03};
    CHECK_EQ(Hex(enc), Hex(expected));
}

void TestRoomInformation() {
    RoomInfo info;
    info.name = "My Room";
    info.description = "desc";
    info.member_slots = 16;
    info.port = 24872;
    info.preferred_game = "NSMB2";
    info.host_username = "host";
    info.members.push_back({"alice", {0x00, 0x1F, 0x32, 0, 0, 1}, "New Super Mario Bros. 2",
                            0x000400000007AF00ull});
    info.members.push_back({"bob", {0x00, 0x1F, 0x32, 0, 0, 2}, "", 0});

    const std::vector<fastrelay::u8> enc = fastrelay::EncodeRoomInformation(info);

    // Layout matches Azahar's Room::BroadcastRoomInformation, including the three
    // member strings the relay does not keep (username, display name, avatar URL).
    std::vector<fastrelay::u8> expected;
    expected.push_back(static_cast<fastrelay::u8>(MessageId::IdRoomInformation));
    AppendString(&expected, info.name);
    AppendString(&expected, info.description);
    expected.insert(expected.end(), {0x00, 0x00, 0x00, 0x10});
    expected.insert(expected.end(), {0x61, 0x28}); // 24872
    AppendString(&expected, info.preferred_game);
    AppendString(&expected, info.host_username);
    expected.insert(expected.end(), {0x00, 0x00, 0x00, 0x02});
    for (const auto& m : info.members) {
        AppendString(&expected, m.nickname);
        expected.insert(expected.end(), m.mac.begin(), m.mac.end());
        AppendString(&expected, m.game_name);
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 56));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 48));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 40));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 32));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 24));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 16));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id >> 8));
        expected.push_back(static_cast<fastrelay::u8>(m.game_id));
        AppendString(&expected, "");
        AppendString(&expected, "");
        AppendString(&expected, "");
    }
    CHECK_EQ(Hex(enc), Hex(expected));

    RoomInfo decoded;
    CHECK(fastrelay::DecodeRoomInformation(enc.data(), enc.size(), &decoded));
    CHECK_EQ(decoded.name, info.name);
    CHECK_EQ(decoded.description, info.description);
    CHECK_EQ(decoded.member_slots, info.member_slots);
    CHECK_EQ(decoded.port, info.port);
    CHECK_EQ(decoded.preferred_game, info.preferred_game);
    CHECK_EQ(decoded.host_username, info.host_username);
    CHECK_EQ(decoded.members.size(), std::size_t(2));
    if (decoded.members.size() == 2) {
        CHECK_EQ(decoded.members[0].nickname, "alice");
        CHECK(decoded.members[0].mac == (Mac{0x00, 0x1F, 0x32, 0, 0, 1}));
        CHECK_EQ(decoded.members[0].game_name, "New Super Mario Bros. 2");
        CHECK_EQ(decoded.members[0].game_id, 0x000400000007AF00ull);
        CHECK_EQ(decoded.members[1].nickname, "bob");
        CHECK(decoded.members[1].mac == (Mac{0x00, 0x1F, 0x32, 0, 0, 2}));
        CHECK_EQ(decoded.members[1].game_name, "");
        CHECK_EQ(decoded.members[1].game_id, 0ull);
    }

    // Every proper prefix is rejected.
    for (std::size_t n = 0; n < enc.size(); ++n) {
        RoomInfo part;
        CHECK(!fastrelay::DecodeRoomInformation(enc.data(), n, &part));
    }

    // Garbage member count must not allocate or loop forever.
    {
        std::vector<fastrelay::u8> bad;
        bad.push_back(static_cast<fastrelay::u8>(MessageId::IdRoomInformation));
        AppendString(&bad, "a");
        AppendString(&bad, "b");
        bad.insert(bad.end(), {0, 0, 0, 1, 0, 1});
        AppendString(&bad, "c");
        AppendString(&bad, "d");
        bad.insert(bad.end(), {0x7F, 0xFF, 0xFF, 0xFF});
        RoomInfo out;
        CHECK(!fastrelay::DecodeRoomInformation(bad.data(), bad.size(), &out));
    }

    // Oversized field length past the packet is rejected.
    {
        std::vector<fastrelay::u8> bad;
        bad.push_back(static_cast<fastrelay::u8>(MessageId::IdRoomInformation));
        bad.insert(bad.end(), {0x7F, 0xFF, 0xFF, 0xFF, 'x'});
        RoomInfo out;
        CHECK(!fastrelay::DecodeRoomInformation(bad.data(), bad.size(), &out));
    }

    // Wrong message id is rejected.
    {
        std::vector<fastrelay::u8> wrong = enc;
        wrong[0] = static_cast<fastrelay::u8>(MessageId::IdJoinRequest);
        RoomInfo out;
        CHECK(!fastrelay::DecodeRoomInformation(wrong.data(), wrong.size(), &out));
    }
}

void TestSetGameInfo() {
    const std::string name = "New Super Mario Bros. 2";
    const fastrelay::u64 id = 0x000400000007AF00ull;
    const std::vector<fastrelay::u8> enc = fastrelay::EncodeSetGameInfo(name, id);

    std::vector<fastrelay::u8> expected;
    expected.push_back(static_cast<fastrelay::u8>(MessageId::IdSetGameInfo));
    AppendString(&expected, name);
    expected.insert(expected.end(), {0x00, 0x04, 0x00, 0x00, 0x00, 0x07, 0xAF, 0x00});
    CHECK_EQ(Hex(enc), Hex(expected));

    std::string out_name;
    fastrelay::u64 out_id = 0;
    CHECK(fastrelay::DecodeSetGameInfo(enc.data(), enc.size(), &out_name, &out_id));
    CHECK_EQ(out_name, name);
    CHECK_EQ(out_id, id);

    for (std::size_t n = 0; n < enc.size(); ++n) {
        std::string part_name;
        fastrelay::u64 part_id = 0;
        CHECK(!fastrelay::DecodeSetGameInfo(enc.data(), n, &part_name, &part_id));
    }

    {
        const fastrelay::u8 bad[] = {static_cast<fastrelay::u8>(MessageId::IdSetGameInfo),
                                     0xFF, 0xFF, 0xFF, 0xFF, 'x'};
        std::string out;
        fastrelay::u64 out_id = 0;
        CHECK(!fastrelay::DecodeSetGameInfo(bad, sizeof(bad), &out, &out_id));
    }
    {
        std::vector<fastrelay::u8> wrong = enc;
        wrong[0] = static_cast<fastrelay::u8>(MessageId::IdWifiPacket);
        std::string out;
        fastrelay::u64 out_id = 0;
        CHECK(!fastrelay::DecodeSetGameInfo(wrong.data(), wrong.size(), &out, &out_id));
    }
}

void TestWifiPacket() {
    WifiPacket p;
    p.type = WifiPacket::Type::Data;
    p.channel = 11;
    p.transmitter_address = {1, 2, 3, 4, 5, 6};
    p.destination_address = fastrelay::kBroadcastMac;
    p.data = {9, 8, 7, 6, 5};

    const std::vector<fastrelay::u8> enc = fastrelay::EncodeWifiPacket(p);
    const std::vector<fastrelay::u8> expected = {
        static_cast<fastrelay::u8>(MessageId::IdWifiPacket), 1, 11,
        1, 2, 3, 4, 5, 6,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0, 0, 0, 5, 9, 8, 7, 6, 5,
    };
    CHECK_EQ(Hex(enc), Hex(expected));

    WifiPacket decoded;
    CHECK(fastrelay::DecodeWifiPacket(enc.data(), enc.size(), &decoded));
    CHECK(decoded.type == p.type);
    CHECK_EQ(decoded.channel, p.channel);
    CHECK(decoded.transmitter_address == p.transmitter_address);
    CHECK(decoded.destination_address == p.destination_address);
    CHECK(decoded.data == p.data);

    for (std::size_t n = 0; n < enc.size(); ++n) {
        WifiPacket part;
        CHECK(!fastrelay::DecodeWifiPacket(enc.data(), n, &part));
    }

    // Invalid type values are rejected.
    for (fastrelay::u8 bad_type : {fastrelay::u8(6), fastrelay::u8(7), fastrelay::u8(0xFF)}) {
        std::vector<fastrelay::u8> bad = enc;
        bad[1] = bad_type;
        WifiPacket out;
        CHECK(!fastrelay::DecodeWifiPacket(bad.data(), bad.size(), &out));
    }

    // Oversized data length is rejected.
    {
        std::vector<fastrelay::u8> bad = enc;
        bad[15] = 0xFF;
        bad[16] = 0xFF;
        bad[17] = 0xFF;
        bad[18] = 0xFF;
        WifiPacket out;
        CHECK(!fastrelay::DecodeWifiPacket(bad.data(), bad.size(), &out));
    }

    // Wrong message id is rejected.
    {
        std::vector<fastrelay::u8> wrong = enc;
        wrong[0] = static_cast<fastrelay::u8>(MessageId::IdRoomInformation);
        WifiPacket out;
        CHECK(!fastrelay::DecodeWifiPacket(wrong.data(), wrong.size(), &out));
    }

    // Every valid type decodes.
    for (fastrelay::u8 t = 0; t <= static_cast<fastrelay::u8>(WifiPacket::Type::NodeMap); ++t) {
        WifiPacket in;
        in.type = static_cast<WifiPacket::Type>(t);
        in.channel = t;
        in.transmitter_address = {0, 0, 0, 0, 0, t};
        in.destination_address = fastrelay::kBroadcastMac;
        in.data = {t, static_cast<fastrelay::u8>(t + 1)};
        const std::vector<fastrelay::u8> bytes = fastrelay::EncodeWifiPacket(in);
        WifiPacket out;
        CHECK(fastrelay::DecodeWifiPacket(bytes.data(), bytes.size(), &out));
        CHECK(out.type == in.type);
        CHECK_EQ(out.channel, in.channel);
        CHECK(out.transmitter_address == in.transmitter_address);
        CHECK(out.destination_address == in.destination_address);
        CHECK(out.data == in.data);
    }
}

void TestSimpleMessages() {
    CHECK_EQ(Hex(fastrelay::EncodeSimple(MessageId::IdRoomIsFull)), std::string("0c"));
    CHECK_EQ(Hex(fastrelay::EncodeSimple(MessageId::IdNameCollision)), std::string("07"));
    CHECK_EQ(Hex(fastrelay::EncodeSimple(MessageId::IdWrongPassword)), std::string("0a"));
    CHECK_EQ(Hex(fastrelay::EncodeCloseRoom()), std::string("0b"));
    CHECK_EQ(Hex(fastrelay::EncodeVersionMismatch(4)), std::string("0900000004"));
    CHECK_EQ(Hex(fastrelay::EncodeVersionMismatch(0x01020304u)), std::string("0901020304"));
}

void TestFastForward() {
    CHECK(fastrelay::IsBroadcast(fastrelay::kBroadcastMac));
    CHECK(!fastrelay::IsBroadcast(Mac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE}));
    CHECK(!fastrelay::IsBroadcast(Mac{}));

    const std::vector<fastrelay::u8> secure = {0, 0, 0, 0, 0, 0, 0x87, 0x6D, 1, 2};
    const std::vector<fastrelay::u8> eapol = {0, 0, 0, 0, 0, 0, 0x88, 0x8E, 1, 2};
    const std::vector<fastrelay::u8> short_secure = {0, 0, 0, 0, 0, 0, 0x87};

    CHECK(fastrelay::IsSecureData(secure));
    CHECK(!fastrelay::IsSecureData(eapol));
    CHECK(!fastrelay::IsSecureData(short_secure));
    CHECK(!fastrelay::IsSecureData({}));

    auto make_packet = [](WifiPacket::Type type, const Mac& dst, const std::vector<fastrelay::u8>& data) {
        WifiPacket p;
        p.type = type;
        p.destination_address = dst;
        p.transmitter_address = {0, 0x1F, 0x32, 0, 0, 1};
        p.channel = 11;
        p.data = data;
        return p;
    };

    CHECK(fastrelay::IsFastForward(make_packet(WifiPacket::Type::Beacon, fastrelay::kBroadcastMac, {})));
    CHECK(fastrelay::IsFastForward(make_packet(WifiPacket::Type::Beacon, Mac{}, secure)));
    CHECK(fastrelay::IsFastForward(make_packet(WifiPacket::Type::Data, fastrelay::kBroadcastMac, secure)));

    // Everything else stays reliable.
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Data, fastrelay::kBroadcastMac, eapol)));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Data, Mac{0, 0x1F, 0x32, 0, 0, 2}, secure)));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Data, fastrelay::kBroadcastMac, short_secure)));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Data, fastrelay::kBroadcastMac, {})));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Authentication, fastrelay::kBroadcastMac, secure)));
    CHECK(!fastrelay::IsFastForward(
        make_packet(WifiPacket::Type::AssociationResponse, fastrelay::kBroadcastMac, secure)));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::Deauthentication, fastrelay::kBroadcastMac, secure)));
    CHECK(!fastrelay::IsFastForward(make_packet(WifiPacket::Type::NodeMap, fastrelay::kBroadcastMac, secure)));
}

} // namespace

int main() {
    TestConstants();
    TestJoinRequest();
    TestJoinSuccess();
    TestRoomInformation();
    TestSetGameInfo();
    TestWifiPacket();
    TestSimpleMessages();
    TestFastForward();
    return testutil::Finish();
}
