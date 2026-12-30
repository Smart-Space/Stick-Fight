#include "front/release/lan_net.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>

// Minimal Winsock2 ABI declarations. Including <winsock2.h> in the unity build would pull in
// <windows.h> and conflict with raylib's CloseWindow/ShowCursor/rectangle symbols, so only the
// handful of exported functions and plain-old-data structures we need are declared here.
#if !defined(_WIN32)
#error "LanNet currently targets Windows (Winsock2)."
#endif

namespace sf::front::lan {

namespace {

using SfSocket = uintptr_t;
constexpr SfSocket kInvalidSocket = static_cast<SfSocket>(~static_cast<SfSocket>(0));
constexpr int kWsaWouldBlock = 10035;
constexpr int kWsaConnReset = 10054;
constexpr long kFionbio = 0x8004667E;
constexpr int kSolSocket = 0xFFFF;
constexpr int kSoBroadcast = 0x0020;
constexpr int kAfInet = 2;
constexpr int kSockDgram = 2;
constexpr int kIpprotoUdp = 17;

struct SfInAddr {
    uint32_t s_addr = 0;
};

#pragma pack(push, 1)
struct SfSockAddrIn {
    uint16_t sin_family = 0;
    uint16_t sin_port = 0;
    SfInAddr sin_addr{};
    uint8_t sin_zero[8] = {};
};
#pragma pack(pop)
static_assert(sizeof(SfSockAddrIn) == 16, "sockaddr_in ABI size mismatch");

struct SfHostEnt {
    char* h_name = nullptr;
    char** h_aliases = nullptr;
    int16_t h_addrtype = 0;
    int16_t h_length = 0;
    char** h_addr_list = nullptr;
};

extern "C" {
__declspec(dllimport) int __stdcall WSAStartup(uint16_t versionRequested, void* data);
__declspec(dllimport) int __stdcall WSAGetLastError();
__declspec(dllimport) SfSocket __stdcall socket(int af, int type, int protocol);
__declspec(dllimport) int __stdcall bind(SfSocket s, const void* name, int nameLen);
__declspec(dllimport) int __stdcall sendto(SfSocket s, const char* buf, int len, int flags,
                                           const void* to, int toLen);
__declspec(dllimport) int __stdcall recvfrom(SfSocket s, char* buf, int len, int flags, void* from,
                                             int* fromLen);
__declspec(dllimport) int __stdcall ioctlsocket(SfSocket s, long cmd, uint32_t* argp);
__declspec(dllimport) int __stdcall setsockopt(SfSocket s, int level, int optName, const char* optVal,
                                               int optLen);
__declspec(dllimport) int __stdcall closesocket(SfSocket s);
__declspec(dllimport) int __stdcall gethostname(char* name, int nameLen);
__declspec(dllimport) SfHostEnt* __stdcall gethostbyname(const char* name);
}

using sockaddr_in = SfSockAddrIn;
using SOCKET = SfSocket;

uint16_t Htons(uint16_t v) {
    return static_cast<uint16_t>((v >> 8) | (v << 8));
}

uint32_t MakeIpv4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return a | (b << 8) | (c << 16) | (d << 24);
}

bool ParseIpv4(const char* text, uint32_t& out) {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    uint32_t parts[4] = {};
    const char* p = text;
    for (int i = 0; i < 4; ++i) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        uint32_t value = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10u + static_cast<uint32_t>(*p - '0');
            if (value > 255u) {
                return false;
            }
            ++digits;
            ++p;
        }
        if (digits == 0) {
            return false;
        }
        parts[i] = value;
        if (i < 3) {
            if (*p != '.') {
                return false;
            }
            ++p;
        }
    }
    if (*p != '\0') {
        return false;
    }
    out = MakeIpv4(parts[0], parts[1], parts[2], parts[3]);
    return true;
}

constexpr uint16_t kMagic = 0x5346; // 'SF' little-endian
constexpr uint8_t kVersion = 5;
constexpr size_t kSnapshotChunkPayload = 1180;
constexpr int kMaxSnapshotChunks = 80;
constexpr int kSnapshotHistory = 32;
constexpr int kPendingSnapshotSlots = 4;
constexpr int kMaxCtrlPayload = 192;
constexpr double kReliableResendSec = 0.08;
constexpr double kHeartbeatIntervalSec = 0.25;
constexpr double kJoinRetrySec = 0.22;
constexpr double kPeerTimeoutSec = 5.0;
constexpr double kConnectTimeoutSec = 6.0;

enum PacketType : uint8_t {
    PKT_DISCOVER = 1,
    PKT_DISCOVER_REPLY = 2,
    PKT_JOIN_REQUEST = 3,
    PKT_JOIN_REJECT = 4,
    PKT_CTRL = 5,
    PKT_CTRL_ACK = 6,
    PKT_HEARTBEAT = 7,
    PKT_INPUT = 8,
    PKT_SNAPSHOT = 9,
    PKT_SNAPSHOT_ACK = 10,
    PKT_LEAVE = 11,
    PKT_END_SESSION = 12,
};

enum CtrlSubtype : uint8_t {
    CTRL_JOIN_ACCEPT = 1,
    CTRL_ROSTER = 2,
    CTRL_START_MATCH = 3,
    CTRL_PAUSE = 4,
    CTRL_PROFILE = 5,
    CTRL_LEAVE = 6,
    CTRL_END_SESSION = 7,
};

#pragma pack(push, 1)
struct PacketHeader {
    uint16_t magic = kMagic;
    uint8_t version = kVersion;
    uint8_t type = 0;
};

struct DiscoverPacket {
    PacketHeader h{};
    uint32_t nonce = 0;
};

struct DiscoverReplyPacket {
    PacketHeader h{};
    uint32_t nonce = 0;
    uint16_t port = 0;
    uint16_t reserved = 0;
};

struct JoinRequestPacket {
    PacketHeader h{};
    Profile profile{};
};

struct JoinRejectPacket {
    PacketHeader h{};
    uint8_t reason = 0;
};

struct ReliablePacket {
    PacketHeader h{};
    uint32_t seq = 0;
    uint8_t subtype = 0;
    uint8_t payloadLen = 0;
    uint16_t reserved = 0;
    uint8_t payload[kMaxCtrlPayload] = {};
};

struct ReliableAckPacket {
    PacketHeader h{};
    uint32_t seq = 0;
};

struct HeartbeatPacket {
    PacketHeader h{};
    uint32_t nonce = 0;
    uint8_t reply = 0;
    uint8_t reserved[3] = {};
};

struct InputPacket {
    PacketHeader h{};
    uint8_t buttons = 0;
    uint8_t aimActive = 0;
    uint8_t aimIgnoreButtons = 0;
    uint8_t reserved = 0;
    float aimAngle = 0.0f;
};

struct SnapshotPacket {
    PacketHeader h{};
    uint32_t roundSerial = 0;
    uint32_t tick = 0;
    uint32_t baseTick = 0;
    uint8_t flags = 0; // bit0: full snapshot
    uint8_t phase = 0;
    uint8_t paused = 0;
    int8_t winner = -1;
    int32_t countdown = 0;
    int32_t roundOver = 0;
    int32_t kills[kMaxPlayers] = {};
    int32_t wins[kMaxPlayers] = {};
    uint8_t actorIndex[kMaxPlayers] = {0xFF, 0xFF, 0xFF, 0xFF};
    char mapName[kMapNameBytes] = {};
    uint16_t chunkIndex = 0;
    uint16_t chunkCount = 0;
    uint16_t totalLen = 0;
    uint16_t payloadLen = 0;
    uint8_t payload[kSnapshotChunkPayload] = {};
};

struct SnapshotAckPacket {
    PacketHeader h{};
    uint32_t roundSerial = 0;
    uint32_t tick = 0;
};

struct LeavePacket {
    PacketHeader h{};
};

struct EndSessionPacket {
    PacketHeader h{};
    uint8_t reason = 0;
};

struct StartMatchPayload {
    uint32_t roundSerial = 0;
    uint8_t playerCount = 0;
};
#pragma pack(pop)

static_assert(sizeof(Roster) <= kMaxCtrlPayload, "Roster must fit in reliable payload");
static_assert(sizeof(Profile) <= kMaxCtrlPayload, "Profile must fit in reliable payload");
static_assert(sizeof(World) <= kMaxSnapshotChunks * kSnapshotChunkPayload,
              "World snapshot exceeds fragmentation budget");
static_assert(sizeof(SnapshotPacket) <= 1400, "Snapshot packet must stay under typical MTU");

double NowSeconds() {
    using Clock = std::chrono::steady_clock;
    static const Clock::time_point start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

bool EnsureWinsock() {
    static const bool ok = []() {
        uint8_t wsaData[512] = {};
        return WSAStartup(0x0202u, wsaData) == 0;
    }();
    return ok;
}

void SanitizeProfile(Profile& p) {
    p.name[kNameBytes - 1] = '\0';
    p.weaponId[kWeaponIdBytes - 1] = '\0';
}

void SanitizeRoster(Roster& r) {
    for (int i = 0; i < kMaxPlayers; ++i) {
        r.entries[i].name[kNameBytes - 1] = '\0';
        r.entries[i].weaponId[kWeaponIdBytes - 1] = '\0';
    }
}

sockaddr_in ToSockAddr(const NetAddr& a) {
    sockaddr_in sa{};
    sa.sin_family = static_cast<uint16_t>(kAfInet);
    sa.sin_addr.s_addr = a.ip;
    sa.sin_port = a.port;
    return sa;
}

NetAddr FromSockAddr(const sockaddr_in& sa) {
    NetAddr a{};
    a.ip = sa.sin_addr.s_addr;
    a.port = sa.sin_port;
    return a;
}

bool AddrEquals(const sockaddr_in& sa, const NetAddr& a) {
    return sa.sin_addr.s_addr == a.ip && sa.sin_port == a.port;
}

void WriteVarint(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80u) {
        out.push_back(static_cast<uint8_t>((v & 0x7Fu) | 0x80u));
        v >>= 7;
    }
    out.push_back(static_cast<uint8_t>(v));
}

bool ReadVarint(const uint8_t*& p, const uint8_t* end, uint32_t& out) {
    uint32_t value = 0;
    uint32_t shift = 0;
    while (p < end && shift <= 28u) {
        const uint8_t byte = *p++;
        value |= static_cast<uint32_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0u) {
            out = value;
            return true;
        }
        shift += 7u;
    }
    return false;
}

// Span delta: changed runs are stored as (gap, length, bytes) and nearby changes
// (gap <= 4 bytes) are merged to keep the payload compact and cheap to encode.
void EncodeDelta(const uint8_t* base, const uint8_t* cur, size_t n, std::vector<uint8_t>& out) {
    out.clear();
    size_t prevEnd = 0;
    size_t i = 0;
    while (i < n) {
        while (i < n && base[i] == cur[i]) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        const size_t start = i;
        size_t lastDiff = i;
        size_t j = i + 1;
        while (j < n) {
            if (base[j] != cur[j]) {
                lastDiff = j;
                ++j;
                continue;
            }
            size_t k = j;
            while (k < n && (k - j) < 4 && base[k] == cur[k]) {
                ++k;
            }
            if (k < n && base[k] != cur[k]) {
                j = k;
            } else {
                break;
            }
        }
        const size_t end = lastDiff + 1;
        WriteVarint(out, static_cast<uint32_t>(start - prevEnd));
        WriteVarint(out, static_cast<uint32_t>(end - start));
        out.insert(out.end(), cur + start, cur + end);
        prevEnd = end;
        i = end;
    }
}

bool DecodeDelta(const uint8_t* base, uint8_t* out, size_t n, const uint8_t* data, size_t len) {
    if (n > 0) {
        std::memcpy(out, base, n);
    }
    const uint8_t* p = data;
    const uint8_t* end = data + len;
    size_t outPos = 0;
    while (p < end) {
        uint32_t gap = 0;
        uint32_t spanLen = 0;
        if (!ReadVarint(p, end, gap) || !ReadVarint(p, end, spanLen)) {
            return false;
        }
        if (spanLen == 0) {
            return false;
        }
        const uint64_t next = static_cast<uint64_t>(outPos) + gap;
        if (next + spanLen > static_cast<uint64_t>(n)) {
            return false;
        }
        if (static_cast<size_t>(end - p) < spanLen) {
            return false;
        }
        outPos = static_cast<size_t>(next);
        std::memcpy(out + outPos, p, spanLen);
        p += spanLen;
        outPos += spanLen;
    }
    return true;
}

struct ReliableOut {
    uint8_t subtype = 0;
    uint8_t len = 0;
    uint8_t payload[kMaxCtrlPayload] = {};
};

struct ReliableSender {
    std::deque<ReliableOut> queue;
    bool inFlight = false;
    uint32_t inFlightSeq = 0;
    ReliableOut inFlightMsg{};
    double lastSend = 0.0;
    uint32_t nextSeq = 1;
};

struct HostPeer {
    NetAddr addr{};
    uint8_t slot = 0;
    uint8_t inputButtons = 0;
    uint8_t inputPending = 0;
    AimInput inputAim{};
    double lastHeard = 0.0;
    bool removePending = false;
    ReliableSender sender;
    uint32_t recvExpected = 1;
    bool hasAck = false;
    uint32_t ackRound = 0;
    uint32_t ackTick = 0;
};

struct HostHistoryEntry {
    bool valid = false;
    uint32_t round = 0;
    uint32_t tick = 0;
    World world{};
};

struct ClientHistoryEntry {
    bool valid = false;
    uint32_t round = 0;
    uint32_t tick = 0;
    World world{};
};

struct PendingSnapshot {
    bool active = false;
    uint32_t round = 0;
    uint32_t tick = 0;
    MatchMeta meta{};
    uint16_t chunkCount = 0;
    uint16_t totalLen = 0;
    uint16_t receivedChunks = 0;
    double started = 0.0;
    std::vector<uint8_t> data;
    std::vector<uint64_t> chunkMask;
};

} // namespace

struct LanNet::Impl {
    SOCKET sock = kInvalidSocket;
    Role role = Role::None;
    uint16_t port = 0;
    double startedAt = 0.0;

    // Host state.
    std::vector<HostPeer> peers;
    std::deque<HostEvent> hostEvents;
    std::array<HostHistoryEntry, kSnapshotHistory> hostHistory{};
    int hostHistoryCursor = 0;
    uint32_t hostSnapshotSeq = 0;

    // Client state.
    NetAddr hostAddr{};
    bool haveHostAddr = false;
    bool clientConnected = false;
    uint8_t clientSlot = 0;
    bool clientRejected = false;
    bool clientEnded = false;
    bool clientDisconnected = false;
    double lastJoinSend = 0.0;
    double lastHeartbeatSend = 0.0;
    double lastHostHeard = 0.0;
    uint32_t heartbeatNonce = 1;
    ReliableSender clientSender;
    uint32_t clientRecvExpected = 1;
    std::array<PendingSnapshot, kPendingSnapshotSlots> pending{};
    std::array<ClientHistoryEntry, kSnapshotHistory> clientHistory{};
    int clientHistoryCursor = 0;
    bool hasApplied = false;
    uint32_t lastAppliedRound = 0;
    uint32_t lastAppliedTick = 0;
    World latestWorld{};
    MatchMeta latestMeta{};
    bool worldDirty = false;
    std::deque<ClientEvent> clientEvents;

    ~Impl() { CloseSocket(); }

    void CloseSocket() {
        if (sock != kInvalidSocket) {
            closesocket(sock);
            sock = kInvalidSocket;
        }
    }

    void ResetAll() {
        CloseSocket();
        role = Role::None;
        port = 0;
        startedAt = 0.0;
        peers.clear();
        hostEvents.clear();
        for (auto& e : hostHistory) {
            e.valid = false;
        }
        hostHistoryCursor = 0;
        hostSnapshotSeq = 0;
        hostAddr = NetAddr{};
        haveHostAddr = false;
        clientConnected = false;
        clientSlot = 0;
        clientRejected = false;
        clientEnded = false;
        clientDisconnected = false;
        lastJoinSend = 0.0;
        lastHeartbeatSend = 0.0;
        lastHostHeard = 0.0;
        heartbeatNonce = 1;
        clientSender = ReliableSender{};
        clientRecvExpected = 1;
        for (auto& p : pending) {
            p = PendingSnapshot{};
        }
        for (auto& e : clientHistory) {
            e.valid = false;
        }
        clientHistoryCursor = 0;
        hasApplied = false;
        lastAppliedRound = 0;
        lastAppliedTick = 0;
        latestWorld = World{};
        latestMeta = MatchMeta{};
        worldDirty = false;
        clientEvents.clear();
    }

    bool OpenUdpSocket() {
        if (!EnsureWinsock()) {
            return false;
        }
        sock = socket(kAfInet, kSockDgram, kIpprotoUdp);
        if (sock == kInvalidSocket) {
            return false;
        }
        uint32_t nonBlocking = 1;
        ioctlsocket(sock, kFionbio, &nonBlocking);
        int broadcast = 1;
        setsockopt(sock, kSolSocket, kSoBroadcast,
                   reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));
        return true;
    }

    bool BindPort(uint16_t bindPort) {
        sockaddr_in sa{};
        sa.sin_family = static_cast<uint16_t>(kAfInet);
        sa.sin_addr.s_addr = 0;
        sa.sin_port = Htons(bindPort);
        return bind(sock, &sa, sizeof(sa)) == 0;
    }

    bool SendRaw(const NetAddr& to, const void* data, int len) const {
        if (sock == kInvalidSocket || len <= 0) {
            return false;
        }
        const sockaddr_in sa = ToSockAddr(to);
        const int sent = sendto(sock, reinterpret_cast<const char*>(data), len, 0,
                                &sa, sizeof(sa));
        return sent == len;
    }

    bool SendRawSock(const sockaddr_in& to, const void* data, int len) const {
        if (sock == kInvalidSocket || len <= 0) {
            return false;
        }
        const int sent = sendto(sock, reinterpret_cast<const char*>(data), len, 0,
                                reinterpret_cast<const void*>(&to), sizeof(to));
        return sent == len;
    }

    HostPeer* FindPeerByAddr(const NetAddr& addr) {
        for (auto& peer : peers) {
            if (!peer.removePending && peer.addr == addr) {
                return &peer;
            }
        }
        return nullptr;
    }

    HostPeer* FindPeerBySlot(uint8_t slot) {
        for (auto& peer : peers) {
            if (!peer.removePending && peer.slot == slot) {
                return &peer;
            }
        }
        return nullptr;
    }

    void QueueReliable(ReliableSender& sender, uint8_t subtype, const void* payload, uint8_t len) {
        ReliableOut out{};
        out.subtype = subtype;
        out.len = len;
        if (payload != nullptr && len > 0) {
            std::memcpy(out.payload, payload, len);
        }
        sender.queue.push_back(out);
    }

    void SendReliablePacket(const NetAddr& to, const ReliableSender& sender) {
        ReliablePacket pkt{};
        pkt.h.magic = kMagic;
        pkt.h.version = kVersion;
        pkt.h.type = PKT_CTRL;
        pkt.seq = sender.inFlightSeq;
        pkt.subtype = sender.inFlightMsg.subtype;
        pkt.payloadLen = sender.inFlightMsg.len;
        if (sender.inFlightMsg.len > 0) {
            std::memcpy(pkt.payload, sender.inFlightMsg.payload, sender.inFlightMsg.len);
        }
        const int size = static_cast<int>(offsetof(ReliablePacket, payload) +
                                          sender.inFlightMsg.len);
        SendRaw(to, &pkt, size);
    }

    void PumpSender(ReliableSender& sender, const NetAddr& to, double now) {
        if (!sender.inFlight && !sender.queue.empty()) {
            sender.inFlightMsg = sender.queue.front();
            sender.queue.pop_front();
            sender.inFlight = true;
            sender.inFlightSeq = sender.nextSeq++;
            sender.lastSend = now;
            SendReliablePacket(to, sender);
            return;
        }
        if (sender.inFlight && (now - sender.lastSend) >= kReliableResendSec) {
            sender.lastSend = now;
            SendReliablePacket(to, sender);
        }
    }

    void OnAck(ReliableSender& sender, uint32_t seq) {
        if (sender.inFlight && seq == sender.inFlightSeq) {
            sender.inFlight = false;
        }
    }

    void SendReliableAck(const sockaddr_in& to, uint32_t seq) const {
        ReliableAckPacket ack{};
        ack.h.magic = kMagic;
        ack.h.version = kVersion;
        ack.h.type = PKT_CTRL_ACK;
        ack.seq = seq;
        SendRawSock(to, &ack, static_cast<int>(sizeof(ack)));
    }

    void SendJoinReject(const sockaddr_in& to, uint8_t reason) const {
        JoinRejectPacket pkt{};
        pkt.h.magic = kMagic;
        pkt.h.version = kVersion;
        pkt.h.type = PKT_JOIN_REJECT;
        pkt.reason = reason;
        for (int i = 0; i < 2; ++i) {
            SendRawSock(to, &pkt, static_cast<int>(sizeof(pkt)));
        }
    }

    void SendEndSession(const NetAddr& to, uint8_t reason) const {
        EndSessionPacket pkt{};
        pkt.h.magic = kMagic;
        pkt.h.version = kVersion;
        pkt.h.type = PKT_END_SESSION;
        pkt.reason = reason;
        for (int i = 0; i < 3; ++i) {
            SendRaw(to, &pkt, static_cast<int>(sizeof(pkt)));
        }
    }

    void SendLeaveBurst(const NetAddr& to) const {
        LeavePacket pkt{};
        pkt.h.magic = kMagic;
        pkt.h.version = kVersion;
        pkt.h.type = PKT_LEAVE;
        for (int i = 0; i < 3; ++i) {
            SendRaw(to, &pkt, static_cast<int>(sizeof(pkt)));
        }
    }

    void StoreHostHistory(uint32_t round, uint32_t tick, const World& world) {
        for (auto& e : hostHistory) {
            if (e.valid && e.round == round && e.tick == tick) {
                e.world = world;
                return;
            }
        }
        HostHistoryEntry& e = hostHistory[static_cast<size_t>(hostHistoryCursor)];
        hostHistoryCursor = (hostHistoryCursor + 1) % kSnapshotHistory;
        e.valid = true;
        e.round = round;
        e.tick = tick;
        e.world = world;
    }

    const HostHistoryEntry* FindHostHistory(uint32_t round, uint32_t tick) const {
        for (const auto& e : hostHistory) {
            if (e.valid && e.round == round && e.tick == tick) {
                return &e;
            }
        }
        return nullptr;
    }

    void HostSendSnapshot(const World& world, const MatchMeta& metaIn) {
        MatchMeta meta = metaIn;
        // Snapshot sequence advances every send tick even while the simulation tick is frozen
        // (countdown / paused transitions), so clients receive phase & countdown updates.
        ++hostSnapshotSeq;
        if (hostSnapshotSeq == 0u) {
            hostSnapshotSeq = 1u;
        }
        meta.tick = hostSnapshotSeq;
        meta.full = 0;
        StoreHostHistory(meta.roundSerial, meta.tick, world);
        if (peers.empty()) {
            return;
        }

        const uint8_t* current = reinterpret_cast<const uint8_t*>(&world);
        const size_t worldSize = sizeof(World);

        struct PayloadCache {
            bool full = false;
            uint32_t round = 0;
            uint32_t baseTick = 0;
            std::vector<uint8_t> bytes;
        };
        PayloadCache fullCache;
        bool haveFullCache = false;
        std::vector<PayloadCache> deltaCaches;

        auto EnsureFullCache = [&]() {
            if (!haveFullCache) {
                fullCache.full = true;
                fullCache.bytes.assign(current, current + worldSize);
                haveFullCache = true;
            }
            return &fullCache;
        };

        for (auto& peer : peers) {
            if (peer.removePending) {
                continue;
            }
            const HostHistoryEntry* base = nullptr;
            bool full = true;
            uint32_t baseTick = 0;
            if (peer.hasAck && peer.ackRound == meta.roundSerial) {
                base = FindHostHistory(peer.ackRound, peer.ackTick);
                if (base != nullptr) {
                    full = false;
                    baseTick = peer.ackTick;
                }
            }

            const PayloadCache* cache = nullptr;
            if (full) {
                cache = EnsureFullCache();
                baseTick = 0;
            } else {
                for (const auto& c : deltaCaches) {
                    if (!c.full && c.round == meta.roundSerial && c.baseTick == baseTick) {
                        cache = &c;
                        break;
                    }
                }
                if (cache == nullptr) {
                    PayloadCache entry;
                    entry.full = false;
                    entry.round = meta.roundSerial;
                    entry.baseTick = baseTick;
                    EncodeDelta(reinterpret_cast<const uint8_t*>(&base->world), current,
                                worldSize, entry.bytes);
                    if (entry.bytes.size() >= worldSize) {
                        full = true;
                        baseTick = 0;
                        cache = EnsureFullCache();
                    } else {
                        deltaCaches.push_back(std::move(entry));
                        cache = &deltaCaches.back();
                    }
                }
            }

            const std::vector<uint8_t>& payload = cache->bytes;
            const size_t totalLen = payload.size();
            const size_t chunkCount = totalLen == 0
                                    ? 1
                                    : (totalLen + kSnapshotChunkPayload - 1) / kSnapshotChunkPayload;
            if (chunkCount > static_cast<size_t>(kMaxSnapshotChunks)) {
                continue;
            }
            for (size_t chunk = 0; chunk < chunkCount; ++chunk) {
                const size_t offset = chunk * kSnapshotChunkPayload;
                const size_t len = offset >= totalLen ? 0 : std::min(kSnapshotChunkPayload, totalLen - offset);
                SnapshotPacket pkt{};
                pkt.h.magic = kMagic;
                pkt.h.version = kVersion;
                pkt.h.type = PKT_SNAPSHOT;
                pkt.roundSerial = meta.roundSerial;
                pkt.tick = meta.tick;
                pkt.baseTick = baseTick;
                pkt.flags = full ? 1u : 0u;
                pkt.phase = meta.phase;
                pkt.paused = meta.paused;
                pkt.winner = meta.winner;
                pkt.countdown = meta.countdown;
                pkt.roundOver = meta.roundOver;
                std::memcpy(pkt.kills, meta.kills, sizeof(pkt.kills));
                std::memcpy(pkt.wins, meta.wins, sizeof(pkt.wins));
                std::memcpy(pkt.actorIndex, meta.actorIndex, sizeof(pkt.actorIndex));
                std::memcpy(pkt.mapName, meta.mapName, sizeof(pkt.mapName));
                pkt.mapName[kMapNameBytes - 1] = '\0';
                pkt.chunkIndex = static_cast<uint16_t>(chunk);
                pkt.chunkCount = static_cast<uint16_t>(chunkCount);
                pkt.totalLen = static_cast<uint16_t>(totalLen);
                pkt.payloadLen = static_cast<uint16_t>(len);
                if (len > 0) {
                    std::memcpy(pkt.payload, payload.data() + offset, len);
                }
                const int packetSize = static_cast<int>(offsetof(SnapshotPacket, payload) + len);
                SendRaw(peer.addr, &pkt, packetSize);
            }
        }
    }

    void ClearClientHistory() {
        for (auto& e : clientHistory) {
            e.valid = false;
        }
        clientHistoryCursor = 0;
    }

    void StoreClientHistory(uint32_t round, uint32_t tick, const World& world) {
        for (auto& e : clientHistory) {
            if (e.valid && e.round == round && e.tick == tick) {
                e.world = world;
                return;
            }
        }
        ClientHistoryEntry& e = clientHistory[static_cast<size_t>(clientHistoryCursor)];
        clientHistoryCursor = (clientHistoryCursor + 1) % kSnapshotHistory;
        e.valid = true;
        e.round = round;
        e.tick = tick;
        e.world = world;
    }

    const ClientHistoryEntry* FindClientHistory(uint32_t round, uint32_t tick) const {
        for (const auto& e : clientHistory) {
            if (e.valid && e.round == round && e.tick == tick) {
                return &e;
            }
        }
        return nullptr;
    }

    void SendSnapshotAck(uint32_t round, uint32_t tick) const {
        if (!haveHostAddr) {
            return;
        }
        SnapshotAckPacket ack{};
        ack.h.magic = kMagic;
        ack.h.version = kVersion;
        ack.h.type = PKT_SNAPSHOT_ACK;
        ack.roundSerial = round;
        ack.tick = tick;
        SendRaw(hostAddr, &ack, static_cast<int>(sizeof(ack)));
    }

    void TryApplyPending(PendingSnapshot& p) {
        if (hasApplied) {
            if (p.round < lastAppliedRound) {
                return;
            }
            if (p.round == lastAppliedRound && p.tick <= lastAppliedTick) {
                return;
            }
        }
        const bool full = (p.meta.full & 1u) != 0u;
        World result{};
        if (full) {
            if (p.data.size() != sizeof(World)) {
                return;
            }
            std::memcpy(&result, p.data.data(), sizeof(World));
            ClearClientHistory();
        } else {
            if (hasApplied && p.round != lastAppliedRound) {
                return;
            }
            const ClientHistoryEntry* base = FindClientHistory(p.round, p.meta.baseTick);
            if (base == nullptr) {
                return;
            }
            result = base->world;
            if (!DecodeDelta(reinterpret_cast<const uint8_t*>(&base->world),
                             reinterpret_cast<uint8_t*>(&result), sizeof(World),
                             p.data.data(), p.data.size())) {
                return;
            }
        }

        StoreClientHistory(p.round, p.tick, result);
        latestWorld = result;
        latestMeta = p.meta;
        latestMeta.full = full ? 1u : 0u;
        latestMeta.tick = p.tick;
        worldDirty = true;
        hasApplied = true;
        lastAppliedRound = p.round;
        lastAppliedTick = p.tick;
        SendSnapshotAck(p.round, p.tick);
    }

    void ReceiveSnapshot(const sockaddr_in& from, const uint8_t* buf, int n, double now) {
        if (role != Role::Client) {
            return;
        }
        if (haveHostAddr && !AddrEquals(from, hostAddr)) {
            return;
        }
        constexpr size_t kBase = offsetof(SnapshotPacket, payload);
        if (n < static_cast<int>(kBase)) {
            return;
        }
        SnapshotPacket pkt{};
        std::memcpy(&pkt, buf, kBase);
        if (pkt.payloadLen > kSnapshotChunkPayload || kBase + pkt.payloadLen > static_cast<size_t>(n)) {
            return;
        }
        if (pkt.chunkCount == 0 || pkt.chunkCount > kMaxSnapshotChunks ||
            pkt.chunkIndex >= pkt.chunkCount || pkt.totalLen > sizeof(World)) {
            return;
        }
        const size_t expectedChunkCount =
            pkt.totalLen == 0
                ? 1
                : (static_cast<size_t>(pkt.totalLen) + kSnapshotChunkPayload - 1) /
                      kSnapshotChunkPayload;
        if (pkt.chunkCount != expectedChunkCount) {
            return;
        }
        const size_t offset = static_cast<size_t>(pkt.chunkIndex) * kSnapshotChunkPayload;
        const size_t expectedLen =
            offset >= pkt.totalLen
                ? 0
                : std::min(kSnapshotChunkPayload, static_cast<size_t>(pkt.totalLen) - offset);
        if (pkt.payloadLen != expectedLen) {
            return;
        }

        lastHostHeard = now;

        PendingSnapshot* slot = nullptr;
        PendingSnapshot* freeSlot = nullptr;
        PendingSnapshot* oldestSlot = nullptr;
        for (auto& p : pending) {
            if (p.active && p.round == pkt.roundSerial && p.tick == pkt.tick) {
                slot = &p;
                break;
            }
            if (!p.active && freeSlot == nullptr) {
                freeSlot = &p;
            }
            if (p.active && (oldestSlot == nullptr || p.started < oldestSlot->started)) {
                oldestSlot = &p;
            }
        }
        if (slot == nullptr) {
            slot = freeSlot != nullptr ? freeSlot : oldestSlot;
            if (slot == nullptr) {
                return;
            }
            *slot = PendingSnapshot{};
            slot->active = true;
            slot->round = pkt.roundSerial;
            slot->tick = pkt.tick;
            slot->meta.roundSerial = pkt.roundSerial;
            slot->meta.baseTick = pkt.baseTick;
            slot->meta.full = pkt.flags;
            slot->meta.phase = pkt.phase;
            slot->meta.paused = pkt.paused;
            slot->meta.winner = pkt.winner;
            slot->meta.countdown = pkt.countdown;
            slot->meta.roundOver = pkt.roundOver;
            std::memcpy(slot->meta.kills, pkt.kills, sizeof(pkt.kills));
            std::memcpy(slot->meta.wins, pkt.wins, sizeof(pkt.wins));
            std::memcpy(slot->meta.actorIndex, pkt.actorIndex, sizeof(pkt.actorIndex));
            std::memcpy(slot->meta.mapName, pkt.mapName, sizeof(pkt.mapName));
            slot->meta.mapName[kMapNameBytes - 1] = '\0';
            slot->chunkCount = pkt.chunkCount;
            slot->totalLen = pkt.totalLen;
            slot->started = now;
            slot->data.assign(pkt.totalLen, 0);
            slot->chunkMask.assign((pkt.chunkCount + 63) / 64, 0);
        }
        if (slot->chunkCount != pkt.chunkCount || slot->totalLen != pkt.totalLen) {
            return;
        }
        const size_t word = pkt.chunkIndex / 64;
        const uint64_t bit = 1ull << (pkt.chunkIndex % 64);
        if ((slot->chunkMask[word] & bit) != 0ull) {
            return;
        }
        slot->chunkMask[word] |= bit;
        ++slot->receivedChunks;
        if (pkt.payloadLen > 0) {
            std::memcpy(slot->data.data() + offset, buf + kBase, pkt.payloadLen);
        }
        if (slot->receivedChunks == slot->chunkCount) {
            TryApplyPending(*slot);
            slot->active = false;
        }
    }

    void HandleReliableHost(HostPeer& peer, const sockaddr_in& from, const uint8_t* buf, int n,
                            double now) {
        constexpr size_t kBase = offsetof(ReliablePacket, payload);
        if (n < static_cast<int>(kBase)) {
            return;
        }
        ReliablePacket pkt{};
        std::memcpy(&pkt, buf, kBase);
        const size_t payloadLen = pkt.payloadLen;
        if (payloadLen > kMaxCtrlPayload || kBase + payloadLen > static_cast<size_t>(n)) {
            return;
        }
        if (payloadLen > 0) {
            std::memcpy(pkt.payload, buf + kBase, payloadLen);
        }
        peer.lastHeard = now;
        if (pkt.seq > peer.recvExpected) {
            return;
        }
        SendReliableAck(from, pkt.seq);
        if (pkt.seq < peer.recvExpected) {
            return;
        }
        ++peer.recvExpected;
        if (pkt.subtype == CTRL_PROFILE && payloadLen >= sizeof(Profile)) {
            Profile profile{};
            std::memcpy(&profile, pkt.payload, sizeof(Profile));
            SanitizeProfile(profile);
            HostEvent ev;
            ev.type = HostEventType::ProfileUpdate;
            ev.slot = peer.slot;
            ev.profile = profile;
            hostEvents.push_back(ev);
        } else if (pkt.subtype == CTRL_LEAVE) {
            HostEvent ev;
            ev.type = HostEventType::ClientLeft;
            ev.slot = peer.slot;
            hostEvents.push_back(ev);
            peer.removePending = true;
        }
    }

    void HandleReliableClient(const sockaddr_in& from, const uint8_t* buf, int n, double now) {
        if (haveHostAddr && !AddrEquals(from, hostAddr)) {
            return;
        }
        constexpr size_t kBase = offsetof(ReliablePacket, payload);
        if (n < static_cast<int>(kBase)) {
            return;
        }
        ReliablePacket pkt{};
        std::memcpy(&pkt, buf, kBase);
        const size_t payloadLen = pkt.payloadLen;
        if (payloadLen > kMaxCtrlPayload || kBase + payloadLen > static_cast<size_t>(n)) {
            return;
        }
        if (payloadLen > 0) {
            std::memcpy(pkt.payload, buf + kBase, payloadLen);
        }
        if (pkt.seq > clientRecvExpected) {
            return;
        }
        SendReliableAck(from, pkt.seq);
        lastHostHeard = now;
        if (pkt.seq < clientRecvExpected) {
            return;
        }
        ++clientRecvExpected;
        switch (pkt.subtype) {
        case CTRL_JOIN_ACCEPT: {
            if (payloadLen >= 1 && !clientConnected) {
                clientConnected = true;
                clientSlot = pkt.payload[0];
                ClientEvent ev;
                ev.type = ClientEventType::Connected;
                ev.value = clientSlot;
                clientEvents.push_back(ev);
            }
            break;
        }
        case CTRL_ROSTER: {
            if (payloadLen >= sizeof(Roster)) {
                Roster roster{};
                std::memcpy(&roster, pkt.payload, sizeof(Roster));
                SanitizeRoster(roster);
                ClientEvent ev;
                ev.type = ClientEventType::RosterUpdated;
                ev.roster = roster;
                clientEvents.push_back(ev);
            }
            break;
        }
        case CTRL_START_MATCH: {
            if (payloadLen >= sizeof(StartMatchPayload)) {
                StartMatchPayload start{};
                std::memcpy(&start, pkt.payload, sizeof(start));
                ClientEvent ev;
                ev.type = ClientEventType::MatchStarted;
                ev.value = start.playerCount;
                clientEvents.push_back(ev);
            }
            break;
        }
        case CTRL_PAUSE: {
            if (payloadLen >= 1) {
                ClientEvent ev;
                ev.type = ClientEventType::PauseChanged;
                ev.value = pkt.payload[0] != 0 ? 1 : 0;
                clientEvents.push_back(ev);
            }
            break;
        }
        case CTRL_END_SESSION: {
            if (!clientEnded) {
                clientEnded = true;
                ClientEvent ev;
                ev.type = ClientEventType::EndSession;
                ev.value = payloadLen >= 1 ? pkt.payload[0] : 0;
                clientEvents.push_back(ev);
            }
            break;
        }
        default:
            break;
        }
    }

    void HandlePacket(const sockaddr_in& from, const uint8_t* buf, int n, double now) {
        if (n < static_cast<int>(sizeof(PacketHeader))) {
            return;
        }
        PacketHeader header{};
        std::memcpy(&header, buf, sizeof(header));
        if (header.magic != kMagic) {
            return;
        }
        if (header.version != kVersion) {
            if (role == Role::Host && header.type == PKT_JOIN_REQUEST) {
                SendJoinReject(from, REJECT_VERSION);
            }
            return;
        }

        const NetAddr fromAddr = FromSockAddr(from);
        switch (header.type) {
        case PKT_DISCOVER: {
            if (role != Role::Host || n < static_cast<int>(sizeof(DiscoverPacket))) {
                break;
            }
            DiscoverPacket in{};
            std::memcpy(&in, buf, sizeof(in));
            DiscoverReplyPacket reply{};
            reply.h.magic = kMagic;
            reply.h.version = kVersion;
            reply.h.type = PKT_DISCOVER_REPLY;
            reply.nonce = in.nonce;
            reply.port = Htons(port);
            SendRawSock(from, &reply, static_cast<int>(sizeof(reply)));
            break;
        }
        case PKT_DISCOVER_REPLY: {
            if (role != Role::Client || clientConnected || clientRejected || haveHostAddr) {
                break;
            }
            if (n < static_cast<int>(sizeof(DiscoverReplyPacket))) {
                break;
            }
            hostAddr = fromAddr;
            haveHostAddr = true;
            lastJoinSend = 0.0;
            break;
        }
        case PKT_JOIN_REQUEST: {
            if (role != Role::Host || n < static_cast<int>(sizeof(JoinRequestPacket))) {
                break;
            }
            JoinRequestPacket in{};
            std::memcpy(&in, buf, sizeof(in));
            SanitizeProfile(in.profile);
            if (FindPeerByAddr(fromAddr) != nullptr) {
                break;
            }
            HostEvent ev;
            ev.type = HostEventType::JoinRequest;
            ev.addr = fromAddr;
            ev.profile = in.profile;
            hostEvents.push_back(ev);
            break;
        }
        case PKT_JOIN_REJECT: {
            if (role != Role::Client || clientConnected || clientRejected) {
                break;
            }
            if (haveHostAddr && !AddrEquals(from, hostAddr)) {
                break;
            }
            if (n < static_cast<int>(sizeof(JoinRejectPacket))) {
                break;
            }
            JoinRejectPacket in{};
            std::memcpy(&in, buf, sizeof(in));
            clientRejected = true;
            ClientEvent ev;
            ev.type = ClientEventType::Rejected;
            ev.reason = in.reason;
            clientEvents.push_back(ev);
            break;
        }
        case PKT_CTRL: {
            if (role == Role::Host) {
                HostPeer* peer = FindPeerByAddr(fromAddr);
                if (peer != nullptr) {
                    HandleReliableHost(*peer, from, buf, n, now);
                }
            } else if (role == Role::Client) {
                HandleReliableClient(from, buf, n, now);
            }
            break;
        }
        case PKT_CTRL_ACK: {
            if (n < static_cast<int>(sizeof(ReliableAckPacket))) {
                break;
            }
            ReliableAckPacket ack{};
            std::memcpy(&ack, buf, sizeof(ack));
            if (role == Role::Host) {
                HostPeer* peer = FindPeerByAddr(fromAddr);
                if (peer != nullptr) {
                    peer->lastHeard = now;
                    OnAck(peer->sender, ack.seq);
                }
            } else if (role == Role::Client) {
                if (!haveHostAddr || AddrEquals(from, hostAddr)) {
                    lastHostHeard = now;
                    OnAck(clientSender, ack.seq);
                }
            }
            break;
        }
        case PKT_HEARTBEAT: {
            if (n < static_cast<int>(sizeof(HeartbeatPacket))) {
                break;
            }
            HeartbeatPacket hb{};
            std::memcpy(&hb, buf, sizeof(hb));
            if (role == Role::Host) {
                HostPeer* peer = FindPeerByAddr(fromAddr);
                if (peer != nullptr) {
                    peer->lastHeard = now;
                    if (hb.reply == 0) {
                        hb.h.type = PKT_HEARTBEAT;
                        hb.reply = 1;
                        SendRawSock(from, &hb, static_cast<int>(sizeof(hb)));
                    }
                }
            } else if (role == Role::Client) {
                if (!haveHostAddr || AddrEquals(from, hostAddr)) {
                    lastHostHeard = now;
                    if (hb.reply == 0) {
                        hb.h.type = PKT_HEARTBEAT;
                        hb.reply = 1;
                        SendRawSock(from, &hb, static_cast<int>(sizeof(hb)));
                    }
                }
            }
            break;
        }
        case PKT_INPUT: {
            if (role != Role::Host || n < static_cast<int>(sizeof(InputPacket))) {
                break;
            }
            InputPacket in{};
            std::memcpy(&in, buf, sizeof(in));
            HostPeer* peer = FindPeerByAddr(fromAddr);
            if (peer != nullptr) {
                peer->lastHeard = now;
                peer->inputButtons = static_cast<uint8_t>(in.buttons & 0x3Fu);
                peer->inputPending = static_cast<uint8_t>(peer->inputPending | peer->inputButtons);
                peer->inputAim.active = (in.aimActive != 0) ? 1 : 0;
                peer->inputAim.ignoreButtons = (in.aimIgnoreButtons != 0) ? 1 : 0;
                peer->inputAim.angle = std::isfinite(in.aimAngle) ? in.aimAngle : 0.0f;
            }
            break;
        }
        case PKT_SNAPSHOT: {
            ReceiveSnapshot(from, buf, n, now);
            break;
        }
        case PKT_SNAPSHOT_ACK: {
            if (role != Role::Host || n < static_cast<int>(sizeof(SnapshotAckPacket))) {
                break;
            }
            SnapshotAckPacket ack{};
            std::memcpy(&ack, buf, sizeof(ack));
            HostPeer* peer = FindPeerByAddr(fromAddr);
            if (peer != nullptr) {
                peer->lastHeard = now;
                if (!peer->hasAck || ack.roundSerial > peer->ackRound ||
                    (ack.roundSerial == peer->ackRound && ack.tick > peer->ackTick)) {
                    peer->hasAck = true;
                    peer->ackRound = ack.roundSerial;
                    peer->ackTick = ack.tick;
                }
            }
            break;
        }
        case PKT_LEAVE: {
            if (role != Role::Host) {
                break;
            }
            HostPeer* peer = FindPeerByAddr(fromAddr);
            if (peer != nullptr) {
                peer->removePending = true;
                HostEvent ev;
                ev.type = HostEventType::ClientLeft;
                ev.slot = peer->slot;
                hostEvents.push_back(ev);
            }
            break;
        }
        case PKT_END_SESSION: {
            if (role != Role::Client || clientEnded) {
                break;
            }
            if (haveHostAddr && !AddrEquals(from, hostAddr)) {
                break;
            }
            EndSessionPacket in{};
            if (n >= static_cast<int>(sizeof(EndSessionPacket))) {
                std::memcpy(&in, buf, sizeof(in));
            }
            clientEnded = true;
            lastHostHeard = now;
            ClientEvent ev;
            ev.type = ClientEventType::EndSession;
            ev.value = in.reason;
            clientEvents.push_back(ev);
            break;
        }
        default:
            break;
        }
    }

    void ReceiveAll(double now) {
        uint8_t buffer[1600];
        for (;;) {
            sockaddr_in from{};
            int fromLen = static_cast<int>(sizeof(from));
            const int n = recvfrom(sock, reinterpret_cast<char*>(buffer),
                                   static_cast<int>(sizeof(buffer)), 0,
                                   reinterpret_cast<void*>(&from), &fromLen);
            if (n == -1) {
                const int err = WSAGetLastError();
                if (err == kWsaWouldBlock) {
                    break;
                }
                if (err == kWsaConnReset) {
                    continue;
                }
                break;
            }
            if (n > 0) {
                HandlePacket(from, buffer, n, now);
            }
        }
    }

    void PollHost(double now) {
        ReceiveAll(now);
        for (auto& peer : peers) {
            if (!peer.removePending) {
                PumpSender(peer.sender, peer.addr, now);
            }
        }
        for (auto& peer : peers) {
            if (!peer.removePending && (now - peer.lastHeard) > kPeerTimeoutSec) {
                peer.removePending = true;
                HostEvent ev;
                ev.type = HostEventType::ClientLeft;
                ev.slot = peer.slot;
                hostEvents.push_back(ev);
            }
        }
        peers.erase(std::remove_if(peers.begin(), peers.end(),
                                   [](const HostPeer& p) { return p.removePending; }),
                    peers.end());
    }

    void PollClient(double now) {
        ReceiveAll(now);

        if (!clientConnected && !clientRejected) {
            if ((now - startedAt) > kConnectTimeoutSec) {
                clientRejected = true;
                ClientEvent ev;
                ev.type = ClientEventType::Rejected;
                ev.reason = REJECT_TIMEOUT;
                clientEvents.push_back(ev);
            } else if ((now - lastJoinSend) >= kJoinRetrySec) {
                lastJoinSend = now;
                if (haveHostAddr) {
                    JoinRequestPacket req{};
                    req.h.magic = kMagic;
                    req.h.version = kVersion;
                    req.h.type = PKT_JOIN_REQUEST;
                    // Profile is supplied below through the stored join profile.
                    // (Set in StartClient / stored in joinProfile.)
                    req.profile = joinProfile;
                    SendRaw(hostAddr, &req, static_cast<int>(sizeof(req)));
                } else {
                    DiscoverPacket disc{};
                    disc.h.magic = kMagic;
                    disc.h.version = kVersion;
                    disc.h.type = PKT_DISCOVER;
                    disc.nonce = heartbeatNonce++;
                    NetAddr loopback{};
                    loopback.ip = MakeIpv4(127, 0, 0, 1);
                    loopback.port = Htons(port);
                    SendRaw(loopback, &disc, static_cast<int>(sizeof(disc)));
                    NetAddr broadcast{};
                    broadcast.ip = MakeIpv4(255, 255, 255, 255);
                    broadcast.port = Htons(port);
                    SendRaw(broadcast, &disc, static_cast<int>(sizeof(disc)));
                }
            }
        }

        if (clientConnected && haveHostAddr) {
            if (!clientEnded && !clientDisconnected &&
                (now - lastHeartbeatSend) >= kHeartbeatIntervalSec) {
                lastHeartbeatSend = now;
                HeartbeatPacket hb{};
                hb.h.magic = kMagic;
                hb.h.version = kVersion;
                hb.h.type = PKT_HEARTBEAT;
                hb.nonce = heartbeatNonce++;
                hb.reply = 0;
                SendRaw(hostAddr, &hb, static_cast<int>(sizeof(hb)));
            }
            PumpSender(clientSender, hostAddr, now);
        }

        if (clientConnected && !clientEnded && !clientDisconnected &&
            (now - lastHostHeard) > kPeerTimeoutSec) {
            clientDisconnected = true;
            ClientEvent ev;
            ev.type = ClientEventType::Disconnected;
            clientEvents.push_back(ev);
        }
    }

    Profile joinProfile{};
};

LanNet::LanNet() : impl_(std::make_unique<Impl>()) {}
LanNet::~LanNet() = default;

Role LanNet::GetRole() const { return impl_->role; }

void LanNet::Stop() { impl_->ResetAll(); }

void LanNet::Poll() {
    if (impl_->sock == kInvalidSocket || impl_->role == Role::None) {
        return;
    }
    const double now = NowSeconds();
    if (impl_->role == Role::Host) {
        impl_->PollHost(now);
    } else {
        impl_->PollClient(now);
    }
}

bool LanNet::StartHost(uint16_t port) {
    impl_->ResetAll();
    if (port == 0 || !impl_->OpenUdpSocket()) {
        impl_->ResetAll();
        return false;
    }
    if (!impl_->BindPort(port)) {
        impl_->ResetAll();
        return false;
    }
    impl_->role = Role::Host;
    impl_->port = port;
    impl_->startedAt = NowSeconds();
    return true;
}

void LanNet::HostAccept(const NetAddr& addr, uint8_t slot, const Profile& profile) {
    if (impl_->role != Role::Host) {
        return;
    }
    if (impl_->FindPeerByAddr(addr) != nullptr || impl_->FindPeerBySlot(slot) != nullptr) {
        return;
    }
    HostPeer peer{};
    peer.addr = addr;
    peer.slot = slot;
    peer.lastHeard = NowSeconds();
    impl_->peers.push_back(peer);
    HostPeer& added = impl_->peers.back();
    impl_->QueueReliable(added.sender, CTRL_JOIN_ACCEPT, &slot, 1);
    (void)profile; // Profile is applied to the roster by the application layer.
}

void LanNet::HostReject(const NetAddr& addr, uint8_t reason) {
    if (impl_->role != Role::Host) {
        return;
    }
    impl_->SendJoinReject(ToSockAddr(addr), reason);
}

bool LanNet::NextHostEvent(HostEvent& out) {
    if (impl_->hostEvents.empty()) {
        return false;
    }
    out = impl_->hostEvents.front();
    impl_->hostEvents.pop_front();
    return true;
}

uint8_t LanNet::HostInput(uint8_t slot) {
    for (auto& peer : impl_->peers) {
        if (!peer.removePending && peer.slot == slot) {
            const uint8_t result = static_cast<uint8_t>(peer.inputButtons | peer.inputPending);
            peer.inputPending = 0;
            return result;
        }
    }
    return 0;
}

AimInput LanNet::HostAim(uint8_t slot) {
    for (auto& peer : impl_->peers) {
        if (!peer.removePending && peer.slot == slot) {
            return peer.inputAim;
        }
    }
    return AimInput{};
}

void LanNet::HostClearInputs() {
    for (auto& peer : impl_->peers) {
        peer.inputButtons = 0;
        peer.inputPending = 0;
        peer.inputAim = AimInput{};
    }
}

void LanNet::HostSendRoster(const Roster& roster) {
    if (impl_->role != Role::Host) {
        return;
    }
    for (auto& peer : impl_->peers) {
        if (!peer.removePending) {
            impl_->QueueReliable(peer.sender, CTRL_ROSTER, &roster,
                                 static_cast<uint8_t>(sizeof(Roster)));
        }
    }
}

void LanNet::HostSendPause(bool paused) {
    if (impl_->role != Role::Host) {
        return;
    }
    const uint8_t value = paused ? 1u : 0u;
    for (auto& peer : impl_->peers) {
        if (!peer.removePending) {
            impl_->QueueReliable(peer.sender, CTRL_PAUSE, &value, 1);
        }
    }
}

void LanNet::HostSendStartMatch(uint32_t roundSerial, uint8_t playerCount) {
    if (impl_->role != Role::Host) {
        return;
    }
    StartMatchPayload payload{};
    payload.roundSerial = roundSerial;
    payload.playerCount = playerCount;
    for (auto& peer : impl_->peers) {
        if (!peer.removePending) {
            impl_->QueueReliable(peer.sender, CTRL_START_MATCH, &payload,
                                 static_cast<uint8_t>(sizeof(payload)));
        }
    }
}

void LanNet::HostSendEndSession(uint8_t reason) {
    if (impl_->role != Role::Host) {
        return;
    }
    for (auto& peer : impl_->peers) {
        if (!peer.removePending) {
            impl_->SendEndSession(peer.addr, reason);
        }
    }
}

void LanNet::HostSendSnapshot(const World& world, const MatchMeta& meta) {
    if (impl_->role != Role::Host) {
        return;
    }
    impl_->HostSendSnapshot(world, meta);
}

int LanNet::HostPeerCount() const {
    int count = 0;
    for (const auto& peer : impl_->peers) {
        if (!peer.removePending) {
            ++count;
        }
    }
    return count;
}

bool LanNet::HostHasPeer(uint8_t slot) const {
    for (const auto& peer : impl_->peers) {
        if (!peer.removePending && peer.slot == slot) {
            return true;
        }
    }
    return false;
}

bool LanNet::StartClient(uint16_t port, const char* hostIpOrEmpty, const Profile& profile) {
    impl_->ResetAll();
    if (port == 0 || !impl_->OpenUdpSocket()) {
        impl_->ResetAll();
        return false;
    }
    if (!impl_->BindPort(0)) {
        impl_->ResetAll();
        return false;
    }
    impl_->role = Role::Client;
    impl_->port = port;
    impl_->startedAt = NowSeconds();
    impl_->lastJoinSend = 0.0;
    impl_->lastHostHeard = impl_->startedAt;
    impl_->joinProfile = profile;
    SanitizeProfile(impl_->joinProfile);

    if (hostIpOrEmpty != nullptr && hostIpOrEmpty[0] != '\0') {
        uint32_t ip = 0;
        if (!ParseIpv4(hostIpOrEmpty, ip)) {
            impl_->ResetAll();
            return false;
        }
        impl_->hostAddr.ip = ip;
        impl_->hostAddr.port = Htons(port);
        impl_->haveHostAddr = true;
        impl_->lastJoinSend = 0.0;
    }
    return true;
}

void LanNet::ClientSendInput(uint8_t buttons) {
    ClientSendInput(buttons, AimInput{});
}

void LanNet::ClientSendInput(uint8_t buttons, const AimInput& aim) {
    if (impl_->role != Role::Client || !impl_->clientConnected || !impl_->haveHostAddr ||
        impl_->clientEnded || impl_->clientDisconnected) {
        return;
    }
    InputPacket pkt{};
    pkt.h.magic = kMagic;
    pkt.h.version = kVersion;
    pkt.h.type = PKT_INPUT;
    pkt.buttons = buttons;
    pkt.aimActive = (aim.active != 0) ? 1 : 0;
    pkt.aimIgnoreButtons = (aim.ignoreButtons != 0) ? 1 : 0;
    pkt.aimAngle = std::isfinite(aim.angle) ? aim.angle : 0.0f;
    impl_->SendRaw(impl_->hostAddr, &pkt, static_cast<int>(sizeof(pkt)));
}

void LanNet::ClientSendProfile(const Profile& profile) {
    if (impl_->role != Role::Client || !impl_->clientConnected) {
        return;
    }
    Profile copy = profile;
    SanitizeProfile(copy);
    impl_->QueueReliable(impl_->clientSender, CTRL_PROFILE, &copy,
                         static_cast<uint8_t>(sizeof(Profile)));
}

void LanNet::ClientLeave() {
    if (impl_->role != Role::Client) {
        return;
    }
    if (impl_->haveHostAddr) {
        impl_->SendLeaveBurst(impl_->hostAddr);
    }
}

bool LanNet::NextClientEvent(ClientEvent& out) {
    if (impl_->clientEvents.empty()) {
        return false;
    }
    out = impl_->clientEvents.front();
    impl_->clientEvents.pop_front();
    return true;
}

bool LanNet::ClientTakeWorld(World& outWorld, MatchMeta& outMeta) {
    if (!impl_->worldDirty) {
        return false;
    }
    outWorld = impl_->latestWorld;
    outMeta = impl_->latestMeta;
    impl_->worldDirty = false;
    return true;
}

bool LanNet::ClientConnected() const {
    return impl_->role == Role::Client && impl_->clientConnected;
}

uint8_t LanNet::ClientSlot() const { return impl_->clientSlot; }

std::vector<std::string> LanNet::LocalIPv4Strings() {
    std::vector<std::string> out;
    if (!EnsureWinsock()) {
        return out;
    }
    char hostName[256] = {};
    if (gethostname(hostName, static_cast<int>(sizeof(hostName))) != 0) {
        return out;
    }
    const SfHostEnt* he = gethostbyname(hostName);
    if (he == nullptr || he->h_addr_list == nullptr) {
        return out;
    }
    for (int i = 0; he->h_addr_list[i] != nullptr; ++i) {
        const auto* bytes = reinterpret_cast<const uint8_t*>(he->h_addr_list[i]);
        char text[32] = {};
        std::snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(bytes[0]),
                      static_cast<unsigned>(bytes[1]), static_cast<unsigned>(bytes[2]),
                      static_cast<unsigned>(bytes[3]));
        std::string s(text);
        if (s != "127.0.0.1" && std::find(out.begin(), out.end(), s) == out.end()) {
            out.push_back(s);
        }
    }
    return out;
}

} // namespace sf::front::lan
