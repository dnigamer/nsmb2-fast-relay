// Azahar room protocol (network version 4) codec.
// Wire format: SFML-style packets, big-endian integers, strings and byte
// vectors prefixed with a big-endian u32 length.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fastrelay {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using Mac = std::array<u8, 6>;

constexpr Mac kBroadcastMac = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr Mac kNoPreferredMac = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

constexpr u16 kSecureDataEtherType = 0x876D;
constexpr u32 kNetworkVersion = 4;

enum MessageId : u8 {
    IdJoinRequest = 1,
    IdJoinSuccess,
    IdRoomInformation,
    IdSetGameInfo,
    IdWifiPacket,
    IdChatMessage,
    IdNameCollision,
    IdMacCollision,
    IdVersionMismatch,
    IdWrongPassword,
    IdCloseRoom,
    IdRoomIsFull,
    IdConsoleIdCollision,
    IdStatusMessage,
    IdHostKicked,
    IdHostBanned,
    IdModKick,
    IdModBan,
    IdModUnban,
    IdModGetBanList,
    IdModBanListResponse,
    IdModPermissionDenied,
    IdModNoSuchUser,
    IdJoinSuccessAsMod,
};

struct JoinRequest {
    std::string nickname;
    std::string console_id_hash;
    Mac preferred_mac = kNoPreferredMac;
    u32 version = kNetworkVersion;
    std::string password;
    std::string token;
};

struct MemberInfo {
    std::string nickname;
    Mac mac{};
    std::string game_name;
    u64 game_id = 0;
};

struct RoomInfo {
    std::string name;
    std::string description;
    u32 member_slots = 0;
    u16 port = 0;
    std::string preferred_game;
    std::string host_username;
    std::vector<MemberInfo> members;
};

struct WifiPacket {
    enum class Type : u8 {
        Beacon = 0,
        Data,
        Authentication,
        AssociationResponse,
        Deauthentication,
        NodeMap,
    };

    Type type = Type::Data;
    std::vector<u8> data;
    Mac transmitter_address{};
    Mac destination_address{};
    u8 channel = 0;
};

bool DecodeJoinRequest(const u8* data, std::size_t size, JoinRequest* out);
std::vector<u8> EncodeJoinRequest(const JoinRequest& request);

std::vector<u8> EncodeJoinSuccess(const Mac& assigned_mac);

std::vector<u8> EncodeRoomInformation(const RoomInfo& room);
bool DecodeRoomInformation(const u8* data, std::size_t size, RoomInfo* out);

std::vector<u8> EncodeSetGameInfo(const std::string& name, u64 id);
bool DecodeSetGameInfo(const u8* data, std::size_t size, std::string* name, u64* id);

std::vector<u8> EncodeWifiPacket(const WifiPacket& packet);
bool DecodeWifiPacket(const u8* data, std::size_t size, WifiPacket* out);

std::vector<u8> EncodeSimple(MessageId id);
std::vector<u8> EncodeVersionMismatch(u32 version);
std::vector<u8> EncodeCloseRoom();

bool IsBroadcast(const Mac& mac);
bool IsSecureData(const std::vector<u8>& data);
bool IsFastForward(const WifiPacket& packet);

} // namespace fastrelay
