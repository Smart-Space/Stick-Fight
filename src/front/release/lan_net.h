#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "sim/types.h"

namespace sf::front::lan {

constexpr int kMaxPlayers = 4;
constexpr int kNameBytes = 13;      // 12 ASCII chars + NUL
constexpr int kWeaponIdBytes = 24;  // 23 ASCII chars + NUL
constexpr int kMapNameBytes = 32;   // map display name (UTF-8 bytes) + NUL

#pragma pack(push, 1)
struct Profile {
    uint8_t colorIndex = 0;
    uint8_t headgear = 0; // StickHeadgear index; host/client clamp on apply
    char name[kNameBytes] = {};
    char weaponId[kWeaponIdBytes] = {};
};

struct RosterEntry {
    uint8_t connected = 0;
    uint8_t actorIndex = 0xFF;
    uint8_t colorIndex = 0;
    uint8_t headgear = 0; // replaces former reserved byte; bump protocol version
    char name[kNameBytes] = {};
    char weaponId[kWeaponIdBytes] = {};
};

struct Roster {
    RosterEntry entries[kMaxPlayers] = {};
};
#pragma pack(pop)

enum class Role : uint8_t {
    None = 0,
    Host,
    Client,
};

struct NetAddr {
    uint32_t ip = 0;   // network byte order (IPv4)
    uint16_t port = 0; // network byte order
    bool operator==(const NetAddr& other) const {
        return ip == other.ip && port == other.port;
    }
    bool operator!=(const NetAddr& other) const { return !(*this == other); }
};

// Metadata carried in every snapshot packet.
// Kills / wins are indexed by lobby slot (0..3), actorIndex maps lobby slot -> sim actor slot.
struct MatchMeta {
    uint32_t roundSerial = 0;
    uint32_t tick = 0;
    uint32_t baseTick = 0;
    uint8_t full = 0;
    uint8_t phase = 0; // 1 countdown, 2 playing, 3 round over
    uint8_t paused = 0;
    int8_t winner = -1;
    int32_t countdown = 0;
    int32_t roundOver = 0;
    int32_t kills[kMaxPlayers] = {};
    int32_t wins[kMaxPlayers] = {};
    uint8_t actorIndex[kMaxPlayers] = {0xFF, 0xFF, 0xFF, 0xFF};
    char mapName[kMapNameBytes] = {}; // host-selected map label (empty = built-in fallback)
};

enum RejectReason : uint8_t {
    REJECT_FULL = 1,
    REJECT_IN_MATCH = 2,
    REJECT_VERSION = 3,
    REJECT_TIMEOUT = 4,
    REJECT_BAD_ADDRESS = 5,
};

enum class HostEventType : uint8_t {
    JoinRequest = 0,
    ClientLeft,
    ProfileUpdate,
};

struct HostEvent {
    HostEventType type = HostEventType::JoinRequest;
    NetAddr addr{};
    uint8_t slot = 0;
    Profile profile{};
};

enum class ClientEventType : uint8_t {
    Connected = 0,
    Rejected,
    RosterUpdated,
    MatchStarted,
    PauseChanged,
    EndSession,
    Disconnected,
};

struct ClientEvent {
    ClientEventType type = ClientEventType::Connected;
    uint8_t value = 0;  // slot / paused / playerCount
    uint8_t reason = 0; // reject reason / end reason
    Roster roster{};
};

// UDP LAN transport:
// - host authoritative simulation snapshots (delta + span compressed, fragmented)
// - client inputs / reliable control messages with stop-and-wait ACK
// - LAN broadcast discovery, heartbeat and timeout handling
class LanNet {
public:
    LanNet();
    ~LanNet();
    LanNet(const LanNet&) = delete;
    LanNet& operator=(const LanNet&) = delete;

    Role GetRole() const;
    void Stop();
    void Poll();

    // --- Host ---
    bool StartHost(uint16_t port);
    void HostAccept(const NetAddr& addr, uint8_t slot, const Profile& profile);
    void HostReject(const NetAddr& addr, uint8_t reason);
    bool NextHostEvent(HostEvent& out);
    uint8_t HostInput(uint8_t slot);
    AimInput HostAim(uint8_t slot);
    void HostClearInputs();
    void HostSendRoster(const Roster& roster);
    void HostSendPause(bool paused);
    void HostSendStartMatch(uint32_t roundSerial, uint8_t playerCount);
    void HostSendEndSession(uint8_t reason);
    void HostSendSnapshot(const World& world, const MatchMeta& meta);
    int HostPeerCount() const;
    bool HostHasPeer(uint8_t slot) const;

    // --- Client ---
    bool StartClient(uint16_t port, const char* hostIpOrEmpty, const Profile& profile);
    void ClientSendInput(uint8_t buttons);
    void ClientSendInput(uint8_t buttons, const AimInput& aim);
    void ClientSendProfile(const Profile& profile);
    void ClientLeave();
    bool NextClientEvent(ClientEvent& out);
    bool ClientTakeWorld(World& outWorld, MatchMeta& outMeta);
    bool ClientConnected() const;
    uint8_t ClientSlot() const;

    static std::vector<std::string> LocalIPv4Strings();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace sf::front::lan
