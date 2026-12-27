// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Friends over the relay (protocol/friends_protocol.h, friends_list.h). The list
// is a file next to the save folders, one per identity key, never inside a save.
//
// The game's own friends calls are answered from it (rex/xam/friends.h) and its
// invite goes over the relay. What it has no screen for is a text file in the same
// folder: a line written to friends_cmd.txt is carried out (and the file taken
// away), friends_status.txt says how things stand, the log says what happened.
//

#include <cstddef>
#include <cstdint>
#include <string>
#include <memory>
#include <map>
#include <vector>

#include "friends_list.h"
#include "site_friends_core.h"

namespace larecomp::friends {

// Starts the worker, which waits for the profile identity. UI thread, once.
void Start();

// What the player is doing, for the friends who are told. Guest thread, once a frame.
void GuestTick();

// A title message of the friends types, from the SDK's receive thread.
void OnTitleMessage(uint8_t type, const uint8_t* body, size_t len);

// ---- the friends window (friends_ui.cpp); any thread ----

struct Person {
    Id id{};
    std::string nick;
    uint16_t flags = 0;  // StateFlags, 0 = not heard of now
    bool favorite = false;
    int64_t since = 0, last_seen = 0, when = 0;  // unix seconds
    Activity activity = Activity::kUnknown;
    std::string car;
    bool guest = false;
    uint64_t xuid = 0;  // what the game knows the player by
};

enum class Server { kNone, kOk, kNotVerified };

// The list as of the worker's last tick.
struct Picture {
    uint32_t hash = 0;
    std::vector<uint8_t> rgb565;  // kPictureSide squared
};

struct View {
    Server server = Server::kNone;
    std::string code;  // empty: off, or not connected
    std::vector<Person> friends, incoming, sent, recent, blocked;
    std::vector<std::string> waiting;  // codes whose owner has not been online
    Visibility visibility = Visibility::kOnline;
    JoinPolicy policy = JoinPolicy::kFriends;
    bool inbox_open = true, code_enabled = true, show_last_seen = false, show_presence = true;
    std::string add_policy = "met", add_text;  // who can add this player (List::AddPolicy)
    bool share_site = false;  // the list is copied to the website
    bool site_stopping = false;  // turned off, and the website has not answered yet
    SiteShare::State site = SiteShare::State::kOff;
    std::string reply;    // what the last action said
    uint32_t replies = 0;  // counts them
    // This player's own card.
    Person self;
    std::string about, favorite_car, driving;  // driving: empty when not known
    // The friend's card last asked for (RequestProfile).
    Id card_id{};
    bool card_known = false;
    std::string card_about, card_car;
    std::shared_ptr<const Picture> own_picture;
    uint32_t picture_changes = 0;
    std::string picture_message;
    std::map<Id, std::shared_ptr<const Picture>> pictures;  // friends', those asked for with WantPicture
    bool show_pictures = true;
};
View GetView();

// The next thing to tell the player on screen ("netb invites you to play."); false when there is none.
bool TakeNotice(std::string& out);

// Carried out by the worker: a line of friends_cmd.txt, or a verb on a player.
void Do(const std::string& line);
void Do(const std::string& verb, const Id& id);

// What the player writes on the own card; an empty string clears the field.
void SetAbout(const std::string& text);
void SetFavoriteCar(const std::string& car);

// Asks the relay for a friend's card; View::card_* has it when it answers.
void RequestProfile(const Id& id);

// The player's own picture (kPictureBytes of RGB565); empty removes it.
void SetPicture(std::vector<uint8_t> rgb565);
// Whether friends' pictures are fetched and shown.
void SetShowPictures(bool show);
// A friend's picture is on screen: fetch it, or look for a newer one. Call every frame it is drawn.
void WantPicture(const Id& id);

}  // namespace larecomp::friends
