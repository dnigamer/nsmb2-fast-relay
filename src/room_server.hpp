// Minimal Azahar room protocol v4 server (membership and join handshake).
#pragma once

#include "room_protocol.hpp"

#include <atomic>
#include <chrono>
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

// Server counters. Wifi frame counters are per received frame, not per
// recipient copy:
//   wifi_rx          valid IdWifiPacket messages received from joined members
//                    (includes unknown-destination and no-recipient frames).
//   wifi_fast        frames forwarded on the fast (unreliable) path; counted
//                    once per received frame even if sent to several members.
//   wifi_reliable    frames forwarded on the reliable path; counted once per
//                    received frame even if sent to several members.
//   wifi_unknown_dest subset of wifi_rx: unicast frames addressed to a MAC
//                    that is not a joined member (not forwarded).
// Frames with no recipients (broadcast alone, self-unicast) and
// unknown-destination frames are counted in wifi_rx only, so
// wifi_rx >= wifi_fast + wifi_reliable in general.
struct ServerStats {
    u64 joins = 0;
    u64 leaves = 0;
    u64 wifi_rx = 0;
    u64 wifi_fast = 0;
    u64 wifi_reliable = 0;
    u64 wifi_unknown_dest = 0;
};

// Formats the stats line body ("joins=... leaves=... ...") used by the CLI.
std::string FormatStats(const ServerStats& stats);

// Returns true when a periodic stats line is due at `now`, given the time of
// the previous print (`last`) and the reporting interval.
bool PeriodicStatsDue(std::chrono::steady_clock::time_point last,
                      std::chrono::steady_clock::time_point now,
                      std::chrono::milliseconds interval);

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

#ifdef FASTRELAY_TESTING
    // Test-only snapshot of host limits and the throttle configuration
    // applied to the most recently connected peer.
    struct TestDiagnostics {
        std::size_t host_peer_count = 0;
        std::size_t max_packet_size = 0;
        std::size_t max_waiting_data = 0;
        bool peer_throttle_valid = false;
        u32 throttle_interval = 0;
        u32 throttle_acceleration = 0;
        u32 throttle_deceleration = 0;
    };
    TestDiagnostics test_diagnostics() const;
    // Must be called before Start(); lets tests exercise the unjoined-peer
    // timeout without waiting the production 30 s.
    void SetUnjoinedTimeoutForTest(std::chrono::milliseconds timeout);
#endif

private:
    struct PeerState {
        _ENetPeer* peer = nullptr;
        bool joined = false;
        std::string nickname;
        std::string console_id_hash;
        Mac mac{};
        std::string game_name;
        u64 game_id = 0;
        std::chrono::steady_clock::time_point connected_at;
    };

    void Loop();
    void SweepExpiredUnjoinedPeers();
    void SendCloseRoomAndFlush();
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
    std::chrono::milliseconds unjoined_timeout_{std::chrono::seconds(30)};
#ifdef FASTRELAY_TESTING
    TestDiagnostics test_diagnostics_;
#endif
};

} // namespace fastrelay
