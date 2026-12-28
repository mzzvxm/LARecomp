#pragma once
//
// Proves the player's gamertag to the relay the game is online with
// (identity_protocol.h): asks the relay for a challenge, gets a ticket from
// the master the relay names, and answers. A background thread repeats it
// before the relay's admission runs out, whenever the server changes, and
// when the relay no longer knows us (it restarted).
//
// The proof goes out from our own socket; the SDK's online client sends the
// register from its socket on the same machine, and the relay pairs the two by
// source IP and nick. Until the proof lands, the relay just does not answer
// the register, and the SDK client keeps retrying.
//

#include <cstdint>
#include <string>
#include <vector>

#include "../protocol/identity_protocol.h"
#include "identity_net.h"  // Check and Status

namespace larecomp::identity {

// Starts the worker. After ApplyProfileIdentity; once.
void StartClient();

Status GetStatus();

// identity_notice.h for the last finished check: empty while online is off or the name is fine. It stays up while the
// next check runs.
std::vector<const char*> CurrentNameNotice();

// The ticket that proves our nick, from the master of the server we are on. False
// while the nick is not verified there.
bool VerifiedTicket(Ticket& out);

// Ask again now (server changed, or the player pressed the button).
void CheckNow();

// What the relay says about our admission, from a message that depends on it
// (the friends sync). Lost: it has not verified us, so a pass runs again after a
// random few seconds, backing off while that does not help (identity_schedule.h).
// Confirmed: it knows us.
void AdmissionLost();
void AdmissionConfirmed();

// Recovery code for our nick, owned by another key. The result shows up in
// GetStatus (kClaimPending on success).
void RequestRecover(const std::string& code);

// We own the nick and someone asked for it with the code: stop it. The
// master answers with a new code (PendingRecoveryCode).
void RequestCancelTransfer();

// Tells the master whether the website may move our nick to a new PC. GetStatus().site has what it then says.
void RequestSiteMoves(bool allow);

// The plain sentence shown for a recover or cancel reply that failed; the raw
// master status stays in the game log.
std::string TransferFailureDetail(const std::string& action, const std::string& status);

}  // namespace larecomp::identity
