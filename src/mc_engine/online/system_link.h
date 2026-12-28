#pragma once
//
// Online play switched on and off in a running game (system_link.cpp). The
// ONLINE checkbox in the SYSTEM LINK menu and the F4 overlay's row
// (pause_menu.cpp) are the callers. The server browser moves a running game to another relay here too.
//

#include <atomic>
#include <cstdint>
#include <string>

namespace larecomp::online {

// A brief loss of the session flag alone does not make a new room. Remember a
// new peer session until the game confirms it, even while the UI is loading.
class RoomGeneration {
 public:
  void Creating(uint32_t flags, bool up) {
    if (!up && (flags & 0x20)) pending_ = true;
  }
  void Ready(bool up) {
    if (up && pending_.exchange(false)) ++number_;
  }
  void ServerChanged() { ++number_; }
  uint32_t Current() const { return number_.load(); }

 private:
  std::atomic<bool> pending_{false};
  std::atomic<uint32_t> number_{0};
};

inline RoomGeneration room_generation;

}  // namespace larecomp::online

// Queues a switch; the game's next net update carries it out. Lock-free, so
// it can be called from the cvar change callback, which runs with the cvar
// registry locked. Switching on can still end offline: the SDK gives up on a
// server that does not answer (mcla_online_connect_timeout_ms).
void SystemLinkOnlineRequest(bool on);

// Moves the game to the relay at "host:port" without a restart, switching
// online on if it was off. A server that does not answer is dropped for the one
// before; one that does is written to larecomp.toml. False, with nothing
// changed, inside a session or while another switch is under way.
// `for_now`: the move is never written down (a Quick Match or a friend's session on the other official server).
bool SystemLinkRelayRequest(const std::string& address, bool for_now = false);

// +1 while a switch on or a change of relay is under way, -1 a switch off, 0 none.
int SystemLinkOnlinePending();

// While a version check holds an F4 switch on before the first online request,
// keep Applied() from latching the setting's "true" as sockets opened online:
// an unknown applied state becomes offline, so the later request still resets
// the network. Does nothing once the applied state is known.
void SystemLinkOnlineLatchOffline();

// Whether the last change of server asked for did not happen: the player is where they were.
bool SystemLinkMoveFailed();

// Online is on and the game's sockets were opened with it on.
bool SystemLinkOnlineConnected();

// True while system_link.cpp itself is setting mcla_online_enable, which the
// change callback must not take for the player's own switch.
bool SystemLinkOnlineSettingCvar();

// The switch off asked for last came from the SDK's client giving up on a silent server, not from the player:
// their choice stays saved.
bool SystemLinkClientGaveUp();

// The online choice held for larecomp.toml (pause_menu.cpp). A change of server asked for while offline switches
// online on, and puts the choice back when it fails.
bool SystemLinkSavedChoice();
void SystemLinkKeepChoice(bool on);

// The game is in an online session (hosting one or joined to one): its own "session up at all" answer (sub_8226BE68), as the net
// tick last saw it. False before the first net tick. Any thread. The server browser's join does not start from inside a session.
bool SystemLinkSessionUp();

// Game thread, once a frame after the net tick: lists the room under this player once the game has
// made a guest its leader (room_leader.h).
void SystemLinkRoomLeaderTick();

// The XSessionCreate flags of a session the game asks for. Any thread.
void SystemLinkSessionCreated(uint32_t flags);

// The flags of an XNetQosListen call the game makes. Any thread.
void SystemLinkQosListened(uint32_t flags);
