// LARecomp — online multiplayer wire protocol (SERVER copy).
//
// The SessionInfo/message layouts and wire constants stay byte-identical to
// the client copy at rexglue-sdk/src/kernel/xam/mcla_online_protocol.h; this
// copy also carries the reserved SDK property ids/slots and helpers the relay
// uses (the SDK copy gains them in a later SDK change). Plain UDP, little-endian,
// packed structs.
//
// Two jobs: (1) session DIRECTORY (hosts register, clients query), (2) packet
// RELAY so emulated LAN broadcast/unicast crosses processes/machines. Each
// instance gets a server-assigned VIRTUAL IP used as its peer identity.

#pragma once
#include <cstdint>

namespace larecomp::net {

constexpr uint32_t kMagic = 0x3230434D;  // "MC02"
constexpr uint16_t kServerPort = 31000;
// Bumping is mandatory whenever SessionInfo changes size: peers and server
// validate MsgHeader::version and drop mismatches, which is what keeps an old
// build from misreading the struct.
//   v3 added SessionInfo::gamertag.
//   v4 added SessionInfo::props (host session properties/contexts).
//   v5 added SessionInfo::xuid, and kPing/kPong for server-measured RTT.
constexpr uint32_t kProtocolVersion = 5;
constexpr uint32_t kSessionTimeoutSec = 15;

enum class MsgType : uint8_t {
  kRegister = 1,
  kUnregister = 2,
  kHeartbeat = 3,
  kQuery = 4,
  kList = 5,
  kRegisterAck = 6,
  kRelay = 7,
  kRelayDeliver = 8,
  kPing = 9,   // server -> peer: echo the token back (RTT probe)
  kPong = 10,  // peer -> server: token echoed
};

#pragma pack(push, 1)

struct MsgHeader {
  uint32_t magic;
  uint32_t version;
  uint8_t type;
};

// One host session property/context, {id, 32-bit value}. Must match the SDK
// copy in mcla_online_protocol.h byte-for-byte.
struct SessionProp {
  uint32_t id;
  uint32_t value;
};
constexpr uint16_t kMaxSessionProps = 40;
// Reserved session properties written by the SDK, never by game code. The
// game's own properties use slots 0..37; slot 38 holds the online version
// (value = online_version::kGame; 0 or absent means the baseline) and slot 39
// holds the protected-room marker (written last by the SDK). Their ids carry
// the INT32 XUSER_PROPERTY type nibble (1) and low bits far above the game's
// own 0x100000xx property ids (its 32-entry table at 0x827DEE20), so the SDK
// stamps them as type 1 (INT32) and they cannot clash with a game property.
// The relay strips them from stored and forwarded copies. SessionInfo itself
// stays byte-identical.
inline constexpr uint16_t kGameMaxSessionProps = 38;
inline constexpr uint32_t kOnlineVersionPropId = 0x1C415256u;
inline constexpr uint16_t kOnlineVersionPropSlot = 38;
inline constexpr uint32_t kRoomMarkerPropId = 0x1C41524Du;
inline constexpr uint16_t kRoomMarkerPropSlot = 39;
static_assert((kOnlineVersionPropId >> 28) == 1 && (kRoomMarkerPropId >> 28) == 1,
              "reserved property ids carry the INT32 type nibble");
static_assert(kGameMaxSessionProps + 2 == kMaxSessionProps,
              "the two reserved properties sit after the game's 38 slots");
constexpr bool IsReservedSessionPropId(uint32_t id) {
  return id == kOnlineVersionPropId || id == kRoomMarkerPropId;
}
constexpr bool IsReservedSessionPropSlot(uint16_t slot) {
  return slot == kOnlineVersionPropSlot || slot == kRoomMarkerPropSlot;
}

struct SessionInfo {
  uint64_t session_id;
  uint32_t virtual_ip;  // server-assigned peer identity (host order)
  uint32_t host_ip;     // real source IP (network order)
  uint16_t host_port;
  uint32_t gamemode;
  uint32_t map;
  uint8_t max_players;
  uint8_t cur_players;
  uint8_t is_host;
  char name[32];
  // Profile gamertag of this peer, NUL terminated. Sent by every peer, host or
  // not, so the server can identify who is connected (name[] is the session
  // name, which only a host sets). Xbox gamertags are at most 15 chars.
  // NEVER printed raw -- it is attacker controlled; see SafeTag() in server.cpp.
  char gamertag[16];
  // Profile XUID of this peer (0 if not signed in / unavailable). Identifies a
  // user across reconnects and IP changes; used by the admin panel.
  uint64_t xuid;
  // Host session properties/contexts (event definition). prop_count valid; rest
  // zero. Relayed verbatim; the server does not interpret them.
  uint16_t prop_count;
  SessionProp props[kMaxSessionProps];
};

// RTT probe. Server sends kPing with an opaque token; peer echoes it back in a
// kPong. Server matches the token to the send time to compute round-trip.
struct PingMsg {
  MsgHeader hdr;
  uint64_t token;
};

struct RegisterMsg {
  MsgHeader hdr;
  SessionInfo session;
};
static_assert(sizeof(SessionInfo) == 407, "SessionInfo wire size changed");
static_assert(sizeof(RegisterMsg) == 416, "RegisterMsg wire size changed");

struct QueryMsg {
  MsgHeader hdr;
};

struct ListMsg {
  MsgHeader hdr;
  uint16_t count;
  // SessionInfo entries[count] follow.
};

struct RelayMsg {
  MsgHeader hdr;
  uint32_t addr;      // dest vip (kRelay) or src vip (kRelayDeliver), host order
  uint16_t src_port;
  uint16_t inner_len;
  // uint8_t inner[inner_len] follows.
};
constexpr uint16_t kMaxInner = 1408;

#pragma pack(pop)

}  // namespace larecomp::net
