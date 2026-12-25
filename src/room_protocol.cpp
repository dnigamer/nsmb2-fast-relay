#include "room_protocol.hpp"

#include <cstring>
#include <utility>

namespace fastrelay {

namespace {

u16 LoadBE16(const u8* p) {
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) | p[1]);
}

u32 LoadBE32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

u64 LoadBE64(const u8* p) {
    return (static_cast<u64>(LoadBE32(p)) << 32) | LoadBE32(p + 4);
}

void StoreBE16(u8* p, u16 v) {
    p[0] = static_cast<u8>(v >> 8);
    p[1] = static_cast<u8>(v);
}

void StoreBE32(u8* p, u32 v) {
    StoreBE16(p, static_cast<u16>(v >> 16));
    StoreBE16(p + 2, static_cast<u16>(v));
}

void StoreBE64(u8* p, u64 v) {
    StoreBE32(p, static_cast<u32>(v >> 32));
    StoreBE32(p + 4, static_cast<u32>(v));
}

class PacketWriter {
public:
    void Reserve(std::size_t n) { buf_.reserve(n); }

    void U8(u8 v) { buf_.push_back(v); }

    void U16(u16 v) {
        u8 b[2];
        StoreBE16(b, v);
        buf_.insert(buf_.end(), b, b + 2);
    }

    void U32(u32 v) {
        u8 b[4];
        StoreBE32(b, v);
        buf_.insert(buf_.end(), b, b + 4);
    }

    void U64(u64 v) {
        u8 b[8];
        StoreBE64(b, v);
        buf_.insert(buf_.end(), b, b + 8);
    }

    void String(const std::string& s) {
        U32(static_cast<u32>(s.size()));
        buf_.insert(buf_.end(), s.begin(), s.end());
    }

    void MacAddress(const Mac& mac) { buf_.insert(buf_.end(), mac.begin(), mac.end()); }

    void ByteVector(const std::vector<u8>& v) {
        U32(static_cast<u32>(v.size()));
        buf_.insert(buf_.end(), v.begin(), v.end());
    }

    std::vector<u8> Take() { return std::move(buf_); }

private:
    std::vector<u8> buf_;
};

class PacketReader {
public:
    PacketReader(const u8* data, std::size_t size) : data_(data), size_(size) {}

    bool ok() const { return ok_; }

    std::size_t remaining() const { return ok_ ? size_ - pos_ : 0; }

    void Skip(std::size_t n) {
        if (Check(n)) {
            pos_ += n;
        }
    }

    u8 U8() { return Check(1) ? data_[pos_++] : 0; }

    u16 U16() {
        if (!Check(2)) {
            return 0;
        }
        const u16 v = LoadBE16(data_ + pos_);
        pos_ += 2;
        return v;
    }

    u32 U32() {
        if (!Check(4)) {
            return 0;
        }
        const u32 v = LoadBE32(data_ + pos_);
        pos_ += 4;
        return v;
    }

    u64 U64() {
        if (!Check(8)) {
            return 0;
        }
        const u64 v = LoadBE64(data_ + pos_);
        pos_ += 8;
        return v;
    }

    std::string String() {
        const u32 len = U32();
        if (!ok_ || len > remaining()) {
            ok_ = false;
            return {};
        }
        std::string s;
        if (len > 0) {
            s.assign(reinterpret_cast<const char*>(data_ + pos_), len);
            pos_ += len;
        }
        return s;
    }

    Mac MacAddress() {
        Mac mac{};
        if (Check(6)) {
            std::memcpy(mac.data(), data_ + pos_, 6);
            pos_ += 6;
        }
        return mac;
    }

    std::vector<u8> ByteVector() {
        const u32 len = U32();
        if (!ok_ || len > remaining()) {
            ok_ = false;
            return {};
        }
        std::vector<u8> v;
        if (len > 0) {
            v.assign(data_ + pos_, data_ + pos_ + len);
            pos_ += len;
        }
        return v;
    }

private:
    bool Check(std::size_t n) {
        if (!ok_ || n > size_ - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    const u8* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

} // namespace

std::vector<u8> EncodeJoinRequest(const JoinRequest& request) {
    PacketWriter w;
    w.U8(static_cast<u8>(IdJoinRequest));
    w.String(request.nickname);
    w.String(request.console_id_hash);
    w.MacAddress(request.preferred_mac);
    w.U32(request.version);
    w.String(request.password);
    w.String(request.token);
    return w.Take();
}

bool DecodeJoinRequest(const u8* data, std::size_t size, JoinRequest* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    PacketReader r(data, size);
    if (r.U8() != static_cast<u8>(IdJoinRequest)) {
        return false;
    }
    JoinRequest request;
    request.nickname = r.String();
    request.console_id_hash = r.String();
    request.preferred_mac = r.MacAddress();
    request.version = r.U32();
    request.password = r.String();
    request.token = r.String();
    if (!r.ok()) {
        return false;
    }
    *out = std::move(request);
    return true;
}

std::vector<u8> EncodeJoinSuccess(const Mac& assigned_mac) {
    PacketWriter w;
    w.Reserve(1 + 6);
    w.U8(static_cast<u8>(IdJoinSuccess));
    w.MacAddress(assigned_mac);
    return w.Take();
}

std::vector<u8> EncodeRoomInformation(const RoomInfo& room) {
    PacketWriter w;
    w.U8(static_cast<u8>(IdRoomInformation));
    w.String(room.name);
    w.String(room.description);
    w.U32(room.member_slots);
    w.U16(room.port);
    w.String(room.preferred_game);
    w.String(room.host_username);
    w.U32(static_cast<u32>(room.members.size()));
    for (const MemberInfo& member : room.members) {
        w.String(member.nickname);
        w.MacAddress(member.mac);
        w.String(member.game_name);
        w.U64(member.game_id);
        // Fields nobody in the relay reads, still present on the wire.
        w.String("");
        w.String("");
        w.String("");
    }
    return w.Take();
}

bool DecodeRoomInformation(const u8* data, std::size_t size, RoomInfo* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    PacketReader r(data, size);
    if (r.U8() != static_cast<u8>(IdRoomInformation)) {
        return false;
    }
    RoomInfo room;
    room.name = r.String();
    room.description = r.String();
    room.member_slots = r.U32();
    room.port = r.U16();
    room.preferred_game = r.String();
    room.host_username = r.String();
    const u32 count = r.U32();
    if (!r.ok()) {
        return false;
    }
    // Each member needs at least 5 string lengths (20), a 6-byte MAC and an 8-byte game id.
    if (count > r.remaining() / 34) {
        return false;
    }
    room.members.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        MemberInfo member;
        member.nickname = r.String();
        member.mac = r.MacAddress();
        member.game_name = r.String();
        member.game_id = r.U64();
        r.String(); // username
        r.String(); // display name
        r.String(); // avatar URL
        if (!r.ok()) {
            return false;
        }
        room.members.push_back(std::move(member));
    }
    if (!r.ok()) {
        return false;
    }
    *out = std::move(room);
    return true;
}

std::vector<u8> EncodeSetGameInfo(const std::string& name, u64 id) {
    PacketWriter w;
    w.U8(static_cast<u8>(IdSetGameInfo));
    w.String(name);
    w.U64(id);
    return w.Take();
}

bool DecodeSetGameInfo(const u8* data, std::size_t size, std::string* name, u64* id) {
    if (data == nullptr || name == nullptr || id == nullptr) {
        return false;
    }
    PacketReader r(data, size);
    if (r.U8() != static_cast<u8>(IdSetGameInfo)) {
        return false;
    }
    std::string parsed_name = r.String();
    const u64 parsed_id = r.U64();
    if (!r.ok()) {
        return false;
    }
    *name = std::move(parsed_name);
    *id = parsed_id;
    return true;
}

std::vector<u8> EncodeWifiPacket(const WifiPacket& packet) {
    PacketWriter w;
    w.Reserve(1 + 1 + 1 + 6 + 6 + 4 + packet.data.size());
    w.U8(static_cast<u8>(IdWifiPacket));
    w.U8(static_cast<u8>(packet.type));
    w.U8(packet.channel);
    w.MacAddress(packet.transmitter_address);
    w.MacAddress(packet.destination_address);
    w.ByteVector(packet.data);
    return w.Take();
}

bool DecodeWifiPacket(const u8* data, std::size_t size, WifiPacket* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    PacketReader r(data, size);
    if (r.U8() != static_cast<u8>(IdWifiPacket)) {
        return false;
    }
    const u8 type = r.U8();
    WifiPacket packet;
    packet.channel = r.U8();
    packet.transmitter_address = r.MacAddress();
    packet.destination_address = r.MacAddress();
    packet.data = r.ByteVector();
    if (!r.ok() || type > static_cast<u8>(WifiPacket::Type::NodeMap)) {
        return false;
    }
    packet.type = static_cast<WifiPacket::Type>(type);
    *out = std::move(packet);
    return true;
}

std::vector<u8> EncodeSimple(MessageId id) {
    return {static_cast<u8>(id)};
}

std::vector<u8> EncodeVersionMismatch(u32 version) {
    PacketWriter w;
    w.U8(static_cast<u8>(IdVersionMismatch));
    w.U32(version);
    return w.Take();
}

std::vector<u8> EncodeCloseRoom() {
    return EncodeSimple(IdCloseRoom);
}

bool IsBroadcast(const Mac& mac) {
    return mac == kBroadcastMac;
}

bool IsSecureData(const std::vector<u8>& data) {
    return data.size() >= 8 && LoadBE16(data.data() + 6) == kSecureDataEtherType;
}

bool IsFastForward(const WifiPacket& packet) {
    if (packet.type == WifiPacket::Type::Beacon) {
        return true;
    }
    return packet.type == WifiPacket::Type::Data && IsSecureData(packet.data) &&
           IsBroadcast(packet.destination_address);
}

} // namespace fastrelay
