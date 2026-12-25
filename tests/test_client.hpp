// Test-only ENet loopback client for the room server tests.
#pragma once

#include "room_protocol.hpp"

#include <enet/enet.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace testclient {

// Returns a UDP port that was free a moment ago (binds port 0, reads the
// assigned port, closes the socket).
inline fastrelay::u16 FreeUdpPort() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return 0;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return 0;
    }
    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    fastrelay::u16 port = 0;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
        port = ntohs(bound.sin_port);
    }
    ::close(fd);
    return port;
}

class TestClient {
public:
    TestClient() = default;
    ~TestClient() { Close(); }

    TestClient(const TestClient&) = delete;
    TestClient& operator=(const TestClient&) = delete;

    bool Connect(const std::string& host, fastrelay::u16 port, int timeout_ms = 3000) {
        Close();
        if (enet_initialize() != 0) {
            return false;
        }
        enet_initialized_ = true;
        host_ = enet_host_create(nullptr, 1, 1, 0, 0);
        if (host_ == nullptr) {
            Close();
            return false;
        }
        ENetAddress address{};
        address.port = port;
        if (enet_address_set_host(&address, host.c_str()) != 0) {
            Close();
            return false;
        }
        peer_ = enet_host_connect(host_, &address, 1, 0);
        if (peer_ == nullptr) {
            Close();
            return false;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const int remaining = RemainingMs(deadline);
            if (remaining < 0) {
                break;
            }
            ENetEvent event;
            const int rc = enet_host_service(host_, &event, static_cast<enet_uint32>(remaining));
            if (rc < 0) {
                break;
            }
            if (rc == 0) {
                if (Clock::now() >= deadline) {
                    break;
                }
                continue;
            }
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                connected_ = true;
                return true;
            }
            if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                break;
            }
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
        Close();
        return false;
    }

    void Close() {
        if (host_ != nullptr) {
            if (peer_ != nullptr && connected_) {
                enet_peer_disconnect(peer_, 0);
                const auto deadline = Clock::now() + std::chrono::milliseconds(500);
                bool disconnected = false;
                while (Clock::now() < deadline) {
                    ENetEvent event;
                    const int remaining = RemainingMs(deadline);
                    const int rc = enet_host_service(
                        host_, &event, static_cast<enet_uint32>(remaining > 0 ? remaining : 0));
                    if (rc < 0) {
                        break;
                    }
                    if (rc == 0) {
                        continue;
                    }
                    if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                        disconnected = true;
                        break;
                    }
                    if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                        enet_packet_destroy(event.packet);
                    }
                }
                if (!disconnected) {
                    enet_peer_disconnect_now(peer_, 0);
                }
            }
            enet_host_destroy(host_);
            host_ = nullptr;
            peer_ = nullptr;
            connected_ = false;
        }
        if (enet_initialized_) {
            enet_deinitialize();
            enet_initialized_ = false;
        }
    }

    bool connected() const { return connected_; }

    // Raises/changes this client's ENet host limits (defaults are 32 MiB).
    void SetHostLimits(std::size_t max_packet_size, std::size_t max_waiting_data) {
        if (host_ != nullptr) {
            host_->maximumPacketSize = max_packet_size;
            host_->maximumWaitingData = max_waiting_data;
        }
    }

    // Services the client until ENet reports that the server disconnected it.
    bool WaitDisconnect(int timeout_ms) {
        if (host_ == nullptr) {
            return false;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const int remaining = RemainingMs(deadline);
            ENetEvent event;
            const int rc = enet_host_service(
                host_, &event, static_cast<enet_uint32>(remaining > 0 ? remaining : 0));
            if (rc < 0) {
                return false;
            }
            if (rc > 0) {
                if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                    enet_packet_destroy(event.packet);
                    continue;
                }
                if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                    connected_ = false;
                    peer_ = nullptr;
                    return true;
                }
            }
            if (Clock::now() >= deadline) {
                return false;
            }
        }
    }

    bool Send(const std::vector<fastrelay::u8>& data, bool reliable = true) {
        if (host_ == nullptr || peer_ == nullptr || !connected_) {
            return false;
        }
        ENetPacket* packet = enet_packet_create(
            data.empty() ? nullptr : data.data(), data.size(),
            reliable ? ENET_PACKET_FLAG_RELIABLE : 0);
        if (packet == nullptr) {
            return false;
        }
        if (enet_peer_send(peer_, 0, packet) != 0) {
            enet_packet_destroy(packet);
            return false;
        }
        enet_host_flush(host_);
        return true;
    }

    // Waits up to timeout_ms for the next received packet.
    bool PollPacket(std::vector<fastrelay::u8>* out, int timeout_ms) {
        if (host_ == nullptr) {
            return false;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const int remaining = RemainingMs(deadline);
            ENetEvent event;
            const int rc = enet_host_service(
                host_, &event, static_cast<enet_uint32>(remaining > 0 ? remaining : 0));
            if (rc < 0) {
                return false;
            }
            if (rc > 0) {
                if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                    if (out != nullptr) {
                        out->assign(event.packet->data,
                                    event.packet->data + event.packet->dataLength);
                    }
                    enet_packet_destroy(event.packet);
                    return true;
                }
                if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                    connected_ = false;
                    peer_ = nullptr;
                    return false;
                }
                continue;
            }
            if (Clock::now() >= deadline) {
                return false;
            }
        }
    }

    // Waits for a packet with the given first byte, discarding others.
    bool PollExpect(fastrelay::MessageId id, std::vector<fastrelay::u8>* out, int timeout_ms) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const int remaining = RemainingMs(deadline);
            if (remaining < 0) {
                return false;
            }
            std::vector<fastrelay::u8> packet;
            if (!PollPacket(&packet, remaining)) {
                return false;
            }
            if (!packet.empty() && packet[0] == static_cast<fastrelay::u8>(id)) {
                if (out != nullptr) {
                    *out = std::move(packet);
                }
                return true;
            }
            if (Clock::now() >= deadline) {
                return false;
            }
        }
    }

    bool Join(const fastrelay::JoinRequest& request, int timeout_ms = 3000) {
        last_error_ = 0;
        last_error_payload_.clear();
        assigned_mac_ = {};
        last_room_info_ = {};
        if (!Send(fastrelay::EncodeJoinRequest(request))) {
            return false;
        }
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const int remaining = RemainingMs(deadline);
            if (remaining < 0) {
                return false;
            }
            std::vector<fastrelay::u8> packet;
            if (!PollPacket(&packet, remaining)) {
                return false;
            }
            if (packet.empty()) {
                continue;
            }
            const fastrelay::u8 id = packet[0];
            if (id == static_cast<fastrelay::u8>(fastrelay::MessageId::IdRoomInformation)) {
                fastrelay::RoomInfo info;
                if (fastrelay::DecodeRoomInformation(packet.data(), packet.size(), &info)) {
                    last_room_info_ = std::move(info);
                }
            } else if (id == static_cast<fastrelay::u8>(fastrelay::MessageId::IdJoinSuccess)) {
                if (packet.size() >= 7) {
                    std::memcpy(assigned_mac_.data(), packet.data() + 1, 6);
                    return true;
                }
            } else {
                last_error_ = id;
                last_error_payload_ = std::move(packet);
                return false;
            }
        }
    }

    bool Join(const std::string& nickname, const std::string& console_id_hash,
              const std::string& password = "",
              const fastrelay::Mac& preferred_mac = fastrelay::kNoPreferredMac,
              fastrelay::u32 version = fastrelay::kNetworkVersion, int timeout_ms = 3000) {
        fastrelay::JoinRequest request;
        request.nickname = nickname;
        request.console_id_hash = console_id_hash;
        request.preferred_mac = preferred_mac;
        request.version = version;
        request.password = password;
        request.token.clear();
        return Join(request, timeout_ms);
    }

    const fastrelay::Mac& assigned_mac() const { return assigned_mac_; }
    const fastrelay::RoomInfo& last_room_info() const { return last_room_info_; }
    fastrelay::u8 last_error() const { return last_error_; }
    const std::vector<fastrelay::u8>& last_error_payload() const { return last_error_payload_; }

private:
    using Clock = std::chrono::steady_clock;

    static int RemainingMs(Clock::time_point deadline) {
        const auto now = Clock::now();
        if (now >= deadline) {
            return -1;
        }
        return static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
    }

    ENetHost* host_ = nullptr;
    ENetPeer* peer_ = nullptr;
    bool enet_initialized_ = false;
    bool connected_ = false;
    fastrelay::Mac assigned_mac_{};
    fastrelay::RoomInfo last_room_info_;
    fastrelay::u8 last_error_ = 0;
    std::vector<fastrelay::u8> last_error_payload_;
};

} // namespace testclient
