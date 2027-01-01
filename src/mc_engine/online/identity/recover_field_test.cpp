// What "Recover" does with a typed code, and that every answer of the name server has words.
#include <cstdio>
#include <string>

#include "recover_field.h"

using namespace larecomp::identity;

namespace {
int g_failed = 0;
void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAILED: %s\n", what);
    ++g_failed;
}
bool Says(const RecoverText& text, const char* key) { return text.key && std::string(text.key) == key && text.english; }

void Sent(const char* typed, const char* expected, const char* what) {
    const RecoverEntry entry = CheckRecoverEntry(typed, true, true);
    Check(entry.send == expected && !entry.problem.key, what);
}
void Refused(const char* typed, const char* key, const char* what) {
    const RecoverEntry entry = CheckRecoverEntry(typed, true, true);
    Check(entry.send.empty() && Says(entry.problem, key), what);
}
}  // namespace

int main() {
    const char* code = "K7QF92MDXXRA4TN8PHWE";  // made up
    Sent("K7QF9-2MDXX-RA4TN-8PHWE", code, "with dashes");
    Sent("k7qf92mdxxra4tn8phwe", code, "lower case, no dashes");
    Sent("  K7QF9 2MDXX RA4TN 8PHWE \r\n", code, "pasted with spaces and a line end");
    Sent("K7QF9\xE2\x80\x93" "2MDXX\xE2\x80\x94RA4TN\xC2\xA0" "8PHWE\t", code, "long dashes, no-break space, tab");
    Sent("OIL00-00000-00000-00000", "01100000000000000000", "O, I and L read as 0, 1 and 1");

    Refused("", "online.names.code_empty", "nothing typed");
    Refused(" - - ", "online.names.code_empty", "only dashes and spaces");
    Refused("K7QF9-2MDXX-RA4TN-8PHW", "online.names.code_length", "one short");
    Refused("K7QF9-2MDXX-RA4TN-8PHWEE", "online.names.code_length", "one too many");
    Refused("K7QF9-2MDXX-RA4TN-8PHWU", "online.names.code_character", "a U");
    Refused("K7QF9-2MDXX-RA4TN-8PHW.", "online.names.code_character", "a full stop");
    Refused("K7QF9_2MDXX_RA4TN_8PHWE", "online.names.code_character", "underscores");

    const RecoverEntry offline = CheckRecoverEntry(code, false, true);
    Check(offline.send.empty() && Says(offline.problem, "online.names.code_offline"), "online off");
    const RecoverEntry no_key = CheckRecoverEntry(code, true, false);
    Check(no_key.send.empty() && Says(no_key.problem, "online.names.code_no_key"), "no stored key");
    // What is wrong with the code itself is said first: going online would not help it.
    Check(Says(CheckRecoverEntry("K7", false, false).problem, "online.names.code_length"), "short and offline");

    // Every status the name server gives to a code (identity_registry.cpp, Registry::Recover), and what the call itself
    // makes of no answer.
    Check(Says(RecoverAnswer("pending"), "online.names.code_accepted"), "pending");
    Check(Says(RecoverAnswer("bad_code"), "online.names.code_wrong"), "bad_code");
    Check(Says(RecoverAnswer("rate_limited"), "online.names.too_many_tries"), "rate_limited");
    Check(Says(RecoverAnswer("already_yours"), "online.names.already_yours"), "already_yours");
    Check(Says(RecoverAnswer("unknown_nick"), "online.names.code_unknown_name"), "unknown_nick");
    Check(Says(RecoverAnswer("taken"), "online.names.code_reserved"), "a reserved name");
    Check(Says(RecoverAnswer("down"), "online.names.code_no_answer"), "down");
    Check(Says(RecoverAnswer(""), "online.names.code_no_answer"), "an answer without a status");
    Check(Says(RecoverAnswer("bad_clock"), "online.names.code_clock"), "bad_clock");
    // These have no words of their own: the window says "recovery failed: <status>".
    for (const char* other : {"storage_error", "bad_request", "bad_signature", "replay", "bad_nick", "something_new"})
        Check(!RecoverAnswer(other).key, other);

    // A shown code: digits and the rest in turns, nothing lost or added.
    const auto runs = CodeRuns("S5B-8Z2G6");
    std::string joined, classes;
    for (const CodeRun& run : runs) joined += run.text + "|", classes += run.digits ? 'd' : 'l';
    Check(joined == "S|5|B-|8|Z|2|G|6|" && classes == "ldldldld", "digits are cut apart from letters");
    Check(CodeRuns("").empty(), "no code, no runs");
    Check(std::string(RecoverAnswer("bad_code").english).find("8 and B") != std::string::npos,
          "a refused code names the look-alikes");

    std::printf("recover_field_test: %d failures\n", g_failed);
    return g_failed ? 1 : 0;
}
