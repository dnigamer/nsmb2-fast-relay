#include "room_server.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

namespace fastrelay {

namespace {

constexpr std::size_t kMinHostPeers = 32;
constexpr std::size_t kExtraPeerSlots = 8;
constexpr std::size_t kHostMaxPacketSize = 64 * 1024;
constexpr std::size_t kHostMaxWaitingData = 192 * 1024;
constexpr std::size_t kChannelCount = 1;
constexpr enet_uint8 kChannel = 0;
constexpr enet_uint32 kServiceTimeoutMs = 5;
constexpr int kCloseRoomFlushTimeoutMs = 200;
constexpr std::size_t kMaxGameNameBytes = 255;
constexpr std::size_t kMaxConsoleIdHashBytes = 128;

bool IsValidNickname(const std::string& nickname) {
    // Equivalent to ^[ a-zA-Z0-9._-]{4,20}$ over ASCII bytes.
    if (nickname.size() < 4 || nickname.size() > 20) {
        return false;
    }
    for (unsigned char c : nickname) {
        const bool allowed = c == ' ' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool IsValidPreferredMac(const Mac& mac) {
    if (mac == kNoPreferredMac || mac == kBroadcastMac) {
        return false;
    }
    if ((mac[0] & 0x01) != 0) {
        return false; // multicast
    }
    for (u8 byte : mac) {
        if (byte != 0) {
            return true;
        }
    }
    return false; // all zero
}

} // namespace

RoomServer::RoomServer(ServerConfig config) : config_(std::move(config)), port_(config_.port) {}

RoomServer::~RoomServer() {
    Stop();
}

bool RoomServer::Start(std::string* error) {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (error != nullptr) {
        error->clear();
    }
    if (running_.load()) {
        if (error != nullptr) {
            *error = "server is already running";
        }
        return false;
    }
    if (enet_initialize() != 0) {
        if (error != nullptr) {
            *error = "failed to initialize ENet";
        }
        return false;
    }
    ENetAddress address{};
    if (enet_address_set_host(&address, config_.bind_address.c_str()) != 0) {
        enet_deinitialize();
        if (error != nullptr) {
            *error = "invalid bind address: " + config_.bind_address;
        }
        return false;
    }
    address.port = config_.port;
    const std::size_t peer_count = std::min<std::size_t>(
        ENET_PROTOCOL_MAXIMUM_PEER_ID,
        std::max<std::size_t>(kMinHostPeers,
                              static_cast<std::size_t>(config_.max_members) + kExtraPeerSlots));
    ENetHost* host = enet_host_create(&address, peer_count, kChannelCount, 0, 0);
    if (host == nullptr) {
        enet_deinitialize();
        if (error != nullptr) {
            *error = "failed to bind UDP " + config_.bind_address + ":" +
                     std::to_string(config_.port);
        }
        return false;
    }
    // Bound untrusted UDP allocations: same 64 KiB packet and 192 KiB
    // waiting-data limits the 3DS Link client uses.
    host->maximumPacketSize = kHostMaxPacketSize;
    host->maximumWaitingData = kHostMaxWaitingData;

    host_ = host;
    port_.store(host_->address.port);
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        stats_ = ServerStats{};
#ifdef FASTRELAY_TESTING
        test_diagnostics_ = TestDiagnostics{};
        test_diagnostics_.host_peer_count = host->peerCount;
        test_diagnostics_.max_packet_size = host->maximumPacketSize;
        test_diagnostics_.max_waiting_data = host->maximumWaitingData;
#endif
    }
    peers_.clear();
    mac_counter_ = 0;
    stop_.store(false);
    running_.store(true);
    thread_ = std::thread(&RoomServer::Loop, this);
    return true;
}

void RoomServer::Stop() {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
    if (running_.load()) {
        stop_.store(true);
        if (thread_.joinable()) {
            thread_.join();
        }
        running_.store(false);
    } else if (thread_.joinable()) {
        thread_.join();
    }
    if (host_ != nullptr) {
        ENetHost* host = host_;
        host_ = nullptr;
        for (std::size_t i = 0; i < host->peerCount; ++i) {
            ENetPeer* peer = &host->peers[i];
            if (peer->state != ENET_PEER_STATE_DISCONNECTED) {
                enet_peer_disconnect_now(peer, 0);
            }
        }
        enet_host_destroy(host);
        enet_deinitialize();
    }
    peers_.clear();
}

u16 RoomServer::port() const {
    return port_.load();
}

ServerStats RoomServer::stats() const {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return stats_;
}

std::string FormatStats(const ServerStats& stats) {
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "joins=%llu leaves=%llu wifi_rx=%llu wifi_fast=%llu "
                  "wifi_reliable=%llu wifi_unknown_dest=%llu",
                  static_cast<unsigned long long>(stats.joins),
                  static_cast<unsigned long long>(stats.leaves),
                  static_cast<unsigned long long>(stats.wifi_rx),
                  static_cast<unsigned long long>(stats.wifi_fast),
                  static_cast<unsigned long long>(stats.wifi_reliable),
                  static_cast<unsigned long long>(stats.wifi_unknown_dest));
    return std::string(buffer);
}

bool PeriodicStatsDue(std::chrono::steady_clock::time_point last,
                      std::chrono::steady_clock::time_point now,
                      std::chrono::milliseconds interval) {
    if (interval.count() <= 0 || now < last) {
        return false;
    }
    return now - last >= interval;
}

#ifdef FASTRELAY_TESTING
RoomServer::TestDiagnostics RoomServer::test_diagnostics() const {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return test_diagnostics_;
}

void RoomServer::SetUnjoinedTimeoutForTest(std::chrono::milliseconds timeout) {
    unjoined_timeout_ = timeout;
}
#endif

void RoomServer::Loop() {
    while (!stop_.load()) {
        ENetEvent event;
        const int rc = enet_host_service(host_, &event, kServiceTimeoutMs);
        if (rc < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else if (rc > 0) {
            switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT:
                HandleConnect(event.peer);
                break;
            case ENET_EVENT_TYPE_DISCONNECT:
                HandleDisconnect(event.peer);
                break;
            case ENET_EVENT_TYPE_RECEIVE:
                if (event.packet != nullptr) {
                    HandlePacket(event.peer, event.packet->data, event.packet->dataLength);
                    enet_packet_destroy(event.packet);
                }
                break;
            default:
                break;
            }
        }
        SweepExpiredUnjoinedPeers();
    }
    SendCloseRoomAndFlush();
}

void RoomServer::SweepExpiredUnjoinedPeers() {
    const auto now = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < peers_.size();) {
        PeerState& state = peers_[i];
        if (!state.joined && now - state.connected_at >= unjoined_timeout_) {
            ENetPeer* peer = state.peer;
            peers_.erase(peers_.begin() + static_cast<std::ptrdiff_t>(i));
            if (peer != nullptr) {
                enet_peer_disconnect_now(peer, 0);
            }
            if (config_.verbose) {
                std::fprintf(stderr, "room: unjoined peer timed out\n");
            }
            continue;
        }
        ++i;
    }
}

void RoomServer::SendCloseRoomAndFlush() {
    if (host_ == nullptr) {
        return;
    }
    const std::vector<u8> close = EncodeCloseRoom();
    bool has_joined = false;
    for (const PeerState& state : peers_) {
        if (state.joined) {
            SendBytes(state.peer, close, true);
            has_joined = true;
        }
    }
    enet_host_flush(host_);
    if (!has_joined) {
        return;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kCloseRoomFlushTimeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        bool pending = false;
        for (const PeerState& state : peers_) {
            if (state.joined && state.peer != nullptr &&
                state.peer->state == ENET_PEER_STATE_CONNECTED &&
                enet_peer_has_outgoing_commands(state.peer)) {
                pending = true;
                break;
            }
        }
        if (!pending) {
            break;
        }
        ENetEvent event;
        const int rc = enet_host_service(host_, &event, 5);
        if (rc < 0) {
            break;
        }
        if (rc > 0 && event.type == ENET_EVENT_TYPE_RECEIVE && event.packet != nullptr) {
            enet_packet_destroy(event.packet);
        }
    }
    enet_host_flush(host_);
}

void RoomServer::HandleConnect(ENetPeer* peer) {
    // Game traffic is not a bulk transfer: never let ENet's congestion
    // throttle drop unreliable frames.
    enet_peer_throttle_configure(peer, ENET_PEER_PACKET_THROTTLE_INTERVAL,
                                 ENET_PEER_PACKET_THROTTLE_SCALE, 0);
#ifdef FASTRELAY_TESTING
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        test_diagnostics_.peer_throttle_valid = true;
        test_diagnostics_.throttle_interval = peer->packetThrottleInterval;
        test_diagnostics_.throttle_acceleration = peer->packetThrottleAcceleration;
        test_diagnostics_.throttle_deceleration = peer->packetThrottleDeceleration;
    }
#endif
    PeerState state;
    state.peer = peer;
    state.connected_at = std::chrono::steady_clock::now();
    peers_.push_back(std::move(state));
    if (config_.verbose) {
        std::fprintf(stderr, "room: peer connected\n");
    }
    enet_host_flush(host_);
}

void RoomServer::HandleDisconnect(ENetPeer* peer) {
    for (std::size_t i = 0; i < peers_.size(); ++i) {
        if (peers_[i].peer != peer) {
            continue;
        }
        const bool was_joined = peers_[i].joined;
        const std::string nickname = peers_[i].nickname;
        peers_.erase(peers_.begin() + static_cast<std::ptrdiff_t>(i));
        if (was_joined) {
            {
                std::lock_guard<std::mutex> lock(stats_mutex_);
                ++stats_.leaves;
            }
            if (config_.verbose) {
                std::fprintf(stderr, "room: '%s' left (%zu/%u)\n", nickname.c_str(),
                             JoinedCount(), static_cast<unsigned>(config_.max_members));
            }
            BroadcastRoomInfo();
        }
        return;
    }
}

void RoomServer::HandlePacket(ENetPeer* peer, const u8* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return;
    }
    PeerState* state = FindPeer(peer);
    if (state == nullptr) {
        return;
    }
    switch (static_cast<MessageId>(data[0])) {
    case MessageId::IdJoinRequest: {
        JoinRequest request;
        if (!DecodeJoinRequest(data, size, &request)) {
            return; // malformed or truncated: ignore safely
        }
        HandleJoinRequest(*state, request);
        break;
    }
    case MessageId::IdSetGameInfo: {
        std::string name;
        u64 id = 0;
        if (!DecodeSetGameInfo(data, size, &name, &id)) {
            return; // malformed or truncated: ignore safely
        }
        HandleSetGameInfo(*state, name, id);
        break;
    }
    case MessageId::IdWifiPacket:
        HandleWifiPacket(*state, data, size);
        break;
    default:
        // Other messages are ignored.
        break;
    }
}

void RoomServer::HandleJoinRequest(PeerState& state, const JoinRequest& request) {
    if (state.joined) {
        return;
    }
    if (request.version != kNetworkVersion) {
        SendBytes(state.peer, EncodeVersionMismatch(kNetworkVersion), true);
        enet_host_flush(host_);
        return;
    }
    if (JoinedCount() >= config_.max_members) {
        SendSimple(state.peer, MessageId::IdRoomIsFull);
        return;
    }
    if (request.password != config_.password) {
        SendSimple(state.peer, MessageId::IdWrongPassword);
        return;
    }
    if (!IsValidNickname(request.nickname) || NicknameInUse(request.nickname)) {
        SendSimple(state.peer, MessageId::IdNameCollision);
        return;
    }
    Mac assigned_mac{};
    if (request.preferred_mac == kNoPreferredMac) {
        assigned_mac = GenerateMac();
    } else {
        if (!IsValidPreferredMac(request.preferred_mac) || MacInUse(request.preferred_mac)) {
            SendSimple(state.peer, MessageId::IdMacCollision);
            return;
        }
        assigned_mac = request.preferred_mac;
    }
    if (request.console_id_hash.empty() ||
        request.console_id_hash.size() > kMaxConsoleIdHashBytes ||
        ConsoleIdInUse(request.console_id_hash)) {
        SendSimple(state.peer, MessageId::IdConsoleIdCollision);
        return;
    }

    state.joined = true;
    state.nickname = request.nickname;
    state.console_id_hash = request.console_id_hash;
    state.mac = assigned_mac;
    state.game_name.clear();
    state.game_id = 0;
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.joins;
    }
    if (config_.verbose) {
        std::fprintf(stderr, "room: '%s' joined (%zu/%u)\n", state.nickname.c_str(),
                     JoinedCount(), static_cast<unsigned>(config_.max_members));
    }
    BroadcastRoomInfo();
    SendBytes(state.peer, EncodeJoinSuccess(assigned_mac), true);
    enet_host_flush(host_);
}

void RoomServer::HandleSetGameInfo(PeerState& state, const std::string& name, u64 id) {
    if (!state.joined) {
        return;
    }
    if (name.size() > kMaxGameNameBytes) {
        return; // reject oversized title names (3DS Link maximum is 255 bytes)
    }
    state.game_name = name;
    state.game_id = id;
    BroadcastRoomInfo();
}

void RoomServer::HandleWifiPacket(PeerState& sender, const u8* data, std::size_t size) {
    if (!sender.joined) {
        return; // only joined members may relay game traffic
    }
    WifiPacket packet;
    if (!DecodeWifiPacket(data, size, &packet)) {
        return; // malformed or truncated: ignore safely
    }
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        ++stats_.wifi_rx;
    }

    std::vector<ENetPeer*> recipients;
    if (IsBroadcast(packet.destination_address)) {
        for (const PeerState& state : peers_) {
            if (state.joined && state.peer != sender.peer) {
                recipients.push_back(state.peer);
            }
        }
    } else {
        bool found = false;
        for (const PeerState& state : peers_) {
            if (!state.joined || state.mac != packet.destination_address) {
                continue;
            }
            found = true;
            if (state.peer != sender.peer) {
                recipients.push_back(state.peer);
            }
            break;
        }
        if (!found) {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++stats_.wifi_unknown_dest;
            return;
        }
    }
    if (recipients.empty()) {
        return; // nobody to forward to (e.g. broadcast alone or self-unicast)
    }

    const bool fast = !config_.reliable_data && IsFastForward(packet);
    const enet_uint32 flags =
        fast ? static_cast<enet_uint32>(ENET_PACKET_FLAG_UNSEQUENCED |
                                        ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT)
             : static_cast<enet_uint32>(ENET_PACKET_FLAG_RELIABLE);
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        if (fast) {
            ++stats_.wifi_fast;
        } else {
            ++stats_.wifi_reliable;
        }
    }
    for (ENetPeer* recipient : recipients) {
        ENetPacket* out = enet_packet_create(data, size, flags);
        if (out == nullptr) {
            continue;
        }
        if (enet_peer_send(recipient, kChannel, out) != 0) {
            enet_packet_destroy(out);
        }
    }
    if (host_ != nullptr) {
        enet_host_flush(host_);
    }
}

RoomServer::PeerState* RoomServer::FindPeer(ENetPeer* peer) {
    for (PeerState& state : peers_) {
        if (state.peer == peer) {
            return &state;
        }
    }
    return nullptr;
}

std::size_t RoomServer::JoinedCount() const {
    std::size_t count = 0;
    for (const PeerState& state : peers_) {
        if (state.joined) {
            ++count;
        }
    }
    return count;
}

bool RoomServer::NicknameInUse(const std::string& nickname) const {
    for (const PeerState& state : peers_) {
        if (state.joined && state.nickname == nickname) {
            return true;
        }
    }
    return false;
}

bool RoomServer::MacInUse(const Mac& mac) const {
    for (const PeerState& state : peers_) {
        if (state.joined && state.mac == mac) {
            return true;
        }
    }
    return false;
}

bool RoomServer::ConsoleIdInUse(const std::string& console_id_hash) const {
    for (const PeerState& state : peers_) {
        if (state.joined && state.console_id_hash == console_id_hash) {
            return true;
        }
    }
    return false;
}

Mac RoomServer::GenerateMac() {
    for (;;) {
        ++mac_counter_;
        const Mac mac = {0x00, 0x1F, 0x32,
                         static_cast<u8>((mac_counter_ >> 16) & 0xFF),
                         static_cast<u8>((mac_counter_ >> 8) & 0xFF),
                         static_cast<u8>(mac_counter_ & 0xFF)};
        if (!MacInUse(mac)) {
            return mac;
        }
    }
}

RoomInfo RoomServer::BuildRoomInfo() const {
    RoomInfo info;
    info.name = config_.room_name;
    info.description.clear();
    info.member_slots = config_.max_members;
    info.port = port_.load();
    info.preferred_game.clear();
    info.host_username.clear();
    for (const PeerState& state : peers_) {
        if (!state.joined) {
            continue;
        }
        MemberInfo member;
        member.nickname = state.nickname;
        member.mac = state.mac;
        member.game_name = state.game_name;
        member.game_id = state.game_id;
        info.members.push_back(std::move(member));
    }
    return info;
}

void RoomServer::BroadcastRoomInfo() {
    const std::vector<u8> bytes = EncodeRoomInformation(BuildRoomInfo());
    for (const PeerState& state : peers_) {
        if (state.joined) {
            SendBytes(state.peer, bytes, true);
        }
    }
    if (host_ != nullptr) {
        enet_host_flush(host_);
    }
}

void RoomServer::SendBytes(ENetPeer* peer, const std::vector<u8>& bytes, bool reliable) {
    if (peer == nullptr) {
        return;
    }
    ENetPacket* packet = enet_packet_create(
        bytes.empty() ? nullptr : bytes.data(), bytes.size(),
        reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
    if (packet == nullptr) {
        return;
    }
    if (enet_peer_send(peer, kChannel, packet) != 0) {
        enet_packet_destroy(packet);
    }
}

void RoomServer::SendSimple(ENetPeer* peer, MessageId id) {
    SendBytes(peer, EncodeSimple(id), true);
    if (host_ != nullptr) {
        enet_host_flush(host_);
    }
}

} // namespace fastrelay
