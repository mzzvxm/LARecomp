// What "Recover" does with the typed recovery code, and what each answer of the name server is called. Kept apart from
// the window and the worker so that recover_field_test can go through every case.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../protocol/identity_protocol.h"

namespace larecomp::identity {

struct RecoverText {
    const char* key = nullptr;  // in assets/lang; nullptr when there is nothing to say
    const char* english = nullptr;
};

// The code without the things a paste or a phone keyboard adds: white space, no-break spaces and long dashes.
inline std::string CleanTypedCode(std::string_view typed) {
    std::string out;
    for (size_t i = 0; i < typed.size(); ++i) {
        const char c = typed[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '-') continue;
        const std::string_view rest = typed.substr(i);
        if (rest.starts_with("\xC2\xA0")) { i += 1; continue; }                                   // no-break space
        if (rest.starts_with("\xE2\x80\x93") || rest.starts_with("\xE2\x80\x94")) { i += 2; continue; }  // dashes
        out += c;
    }
    return out;
}

// A shown code cut where digits and other characters take turns: the two are drawn in two colours, because the game's
// font draws 5 like S, 8 like B, 2 like Z and 6 like G.
struct CodeRun {
    std::string text;
    bool digits = false;
};

inline std::vector<CodeRun> CodeRuns(std::string_view code) {
    std::vector<CodeRun> runs;
    for (const char c : code) {
        const bool digit = c >= '0' && c <= '9';
        if (runs.empty() || runs.back().digits != digit) runs.push_back({{}, digit});
        runs.back().text += c;
    }
    return runs;
}

struct RecoverEntry {
    std::string send;     // the code to send, empty when it is not sent
    RecoverText problem;  // why it is not sent
};

// A code the server could never accept is answered here, and stays in the field to be corrected.
inline RecoverEntry CheckRecoverEntry(std::string_view typed, bool online, bool key_stored) {
    const std::string clean = CleanTypedCode(typed);
    if (clean.empty()) return {{}, {"online.names.code_empty", "Type your recovery code first."}};
    const std::string code = CanonicalCode(clean);
    for (const char c : code)
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) || c == 'U')
            return {{}, {"online.names.code_character",
                         "Recovery codes have only letters and digits, and never a U. Check what you typed."}};
    if (code.size() != 20)
        return {{}, {"online.names.code_length",
                     "A recovery code has 20 letters and digits. Check that none is missing or typed twice."}};
    if (!key_stored)
        return {{}, {"online.names.code_no_key",
                     "Your key cannot be saved yet. Close other copies of the game, restart and try again."}};
    if (!online) return {{}, {"online.names.code_offline", "Turn Online on, then send your code again."}};
    return {code, {}};
}

// The name server's answer to a code. Nothing for a status without words of its own.
inline RecoverText RecoverAnswer(std::string_view status) {
    if (status == "pending")
        return {"online.names.code_accepted",
                "Code accepted. The name moves to this PC after a few days, unless its owner cancels."};
    if (status == "bad_code")
        return {"online.names.code_wrong",
                "That code does not fit this name. Only the newest code for the name works. "
                "5 and S, 8 and B, 2 and Z, 6 and G look alike. Check those."};
    if (status == "rate_limited") return {"online.names.too_many_tries", "Too many tries. Wait an hour."};
    if (status == "already_yours") return {"online.names.already_yours", "This name is already yours."};
    if (status == "unknown_nick")
        return {"online.names.code_unknown_name",
                "Nobody has this name on this server. Check how your name is spelled."};
    if (status == "taken")
        return {"online.names.code_reserved",
                "This name is reserved and a code cannot move it. Write to us on the LARecomp Discord."};
    if (status == "down" || status.empty())
        return {"online.names.code_no_answer", "The name server did not answer. Try again in a minute."};
    if (status == "bad_clock")
        return {"online.names.code_clock", "This PC's clock is wrong. Set it and try again."};
    return {};
}

}  // namespace larecomp::identity
