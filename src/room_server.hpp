// Minimal Azahar room protocol v4 server (membership and join handshake).
#pragma once

#include "room_protocol.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct _ENetHost;
struct _ENetPeer;

namespace fastrelay {

struct ServerConfig {
    std::string bind_address = "0.0.0.0";
    u16 port = 24872;
    std::string room_name = "NSMB2 Fast Relay";
    std::string password;
    u32 max_members = 8;
    bool reliable_data = false;
    bool verbose = false;
};

struct ServerStats {
    u64 joins = 0;
    u64 leaves = 0;
    u64 wifi_rx = 0;
    u64 wifi_fast = 0;
    u64 wifi_reliable = 0;
    u64 wifi_unknown_dest = 0;
};

class RoomServer {
public:
    explicit RoomServer(ServerConfig config);
    ~RoomServer();

    RoomServer(const RoomServer&) = delete;
    RoomServer& operator=(const RoomServer&) = delete;

    bool Start(std::string* error);
    void Stop();
    u16 port() const;
    ServerStats stats() const;

private:
    struct PeerState {
        _ENetPeer* peer = nullptr;
        bool joined = false;
        std::string nickname;
        std::string console_id_hash;
        Mac mac{};
        std::string game_name;
        u64 game_id = 0;
    };

    void Loop();
    void HandleConnect(_ENetPeer* peer);
    void HandleDisconnect(_ENetPeer* peer);
    void HandlePacket(_ENetPeer* peer, const u8* data, std::size_t size);
    void HandleJoinRequest(PeerState& state, const JoinRequest& request);
    void HandleSetGameInfo(PeerState& state, const std::string& name, u64 id);
    void HandleWifiPacket(PeerState& sender, const u8* data, std::size_t size);

    PeerState* FindPeer(_ENetPeer* peer);
    std::size_t JoinedCount() const;
    bool NicknameInUse(const std::string& nickname) const;
    bool MacInUse(const Mac& mac) const;
    bool ConsoleIdInUse(const std::string& console_id_hash) const;
    Mac GenerateMac();

    RoomInfo BuildRoomInfo() const;
    void BroadcastRoomInfo();
    void SendBytes(_ENetPeer* peer, const std::vector<u8>& bytes, bool reliable);
    void SendSimple(_ENetPeer* peer, MessageId id);

    ServerConfig config_;
    _ENetHost* host_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::atomic<u16> port_;
    std::mutex lifecycle_mutex_;
    mutable std::mutex stats_mutex_;
    ServerStats stats_;
    std::vector<PeerState> peers_; // owned and touched only by the loop thread
    u32 mac_counter_ = 0;
};

} // namespace fastrelay
