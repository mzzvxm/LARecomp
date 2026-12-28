// SPDX-License-Identifier: GPL-3.0-only
// Checks of protocol/chat_protocol.h. No game, no SDK, no network:
//   cmake --build <dir> --target larecomp_chat_protocol_test   (exit 0 = passed)

#include <cstdio>
#include <string>

#include "../protocol/chat_protocol.h"
#include "room_queue.h"

using namespace larecomp::chat;

static int g_checks = 0, g_failed = 0;
#define CHECK(x)                                           \
    do {                                                   \
        ++g_checks;                                        \
        if (!(x)) {                                        \
            ++g_failed;                                    \
            std::printf("FAIL line %d: %s\n", __LINE__, #x); \
        }                                                  \
    } while (0)

int main() {
    RoomQueue<int> room;
    CHECK(room.Select(7, 7));
    room.lines.push_back(1);
    room.notes.push_back(2);
    room.says.push_back("car");
    room.acked.push_back(3);
    room.has_last = true;
    CHECK(!room.Ready(7, 7, false, false));
    CHECK(room.Ready(7, 7, true, false));
    CHECK(room.lines.size() && room.notes.size() && room.says.size() && room.acked.size());
    CHECK(room.Select(8, 8));
    CHECK(room.lines.empty() && room.notes.empty() && room.says.empty() && room.acked.empty() && !room.has_last);
    room.lines.push_back(4);
    CHECK(!room.Select(7, 8) && !room.Ready(7, 8, true, false) && room.lines.size() == 1);
    CHECK(!room.Ready(8, 8, false, true) && room.lines.empty());

    Outbox<std::string> backlog;
    for (size_t i = 0; i < kQueueMax; ++i) backlog.Push("typed");
    room.says.push_back("garage");
    const auto forward = [&](const std::string& text) { return backlog.Push(text); };
    room.ForwardReports(forward);
    CHECK(room.says.size() == 1 && backlog.size() == kQueueMax);
    backlog.Tick(1, [&](uint32_t, const auto&) {});
    backlog.Ack(1);
    room.ForwardReports(forward);
    CHECK(room.says.empty() && backlog.size() == kQueueMax);
    backlog.DropIf([](const auto& text) { return text == "typed"; });
    CHECK(backlog.size() == 1);
    room.says.push_back("old");
    CHECK(room.Select(9, 9) && room.says.empty());
    CHECK(ValidText("hi"));
    CHECK(ValidText("ol\xC3\xA1, corrida?"));
    CHECK(!ValidText(""));
    CHECK(!ValidText("   "));
    CHECK(!ValidText("a\nb"));
    CHECK(!ValidText("a\x7F"));
    CHECK(!ValidText("\xFF"));
    CHECK(!ValidText("\xC0\xAF"));          // overlong
    CHECK(!ValidText("\xED\xA0\x80"));      // surrogate
    CHECK(!ValidText("\xE2\x80\xAE txet"));  // right-to-left override
    CHECK(!ValidText(std::string(kTextMax + 1, 'x')));
    CHECK(ValidText(std::string(kTextMax, 'x')));
    CHECK(ValidName("Speed Demon"));
    CHECK(ValidName("Jo\xC3\xA3o-2"));
    CHECK(!ValidName("sixteen_chars_xx"));

    CHECK(ReadsAsServer("SERVER"));
    CHECK(ReadsAsServer("server"));
    CHECK(ReadsAsServer(" S.e r..V e R. "));
    for (const char* name : {"SERV3R", "5ERVER", "$ERVER", "SERVER_", "-SERVER-", "[SERVER]", "SERVER:", "SERVER!",
                             "SERVER\xC2\xA0",               // no-break space
                             "SER\xE2\x80\x8B" "VER",        // zero width space
                             "\xEF\xBC\xB3" "ERVER",         // full width S
                             "\xE2\x80\x99SERVER\xE2\x80\x99"}) {
        CHECK(ValidName(name));
        CHECK(ReadsAsServer(name));
    }
    for (const char* name : {"SERVERUS", "MYSERVER", "SERVER5", "Sever", "S\xC3\x89RVER", "Jo\xC3\xA3o-2", "$"})
        CHECK(!ReadsAsServer(name));
    CHECK(!ReadsAsServer("SERVE\xC3"));
    CHECK(!ReadsAsServer(""));
    CHECK(!ReadsAsServer(" . "));
    CHECK(!ReadsAsServer("Serve"));
    CHECK(!ReadsAsServer("Servers"));
    CHECK(!ReadsAsServer("TheServer"));
    CHECK(!ReadsAsServer("Server_1"));
    CHECK(ValidName(kServerName));

    // A line lost on the way is resent; the next one waits for it.
    Outbox<std::string> out;
    out.Seed(100);
    CHECK(out.Push("one") && out.Push("two"));
    int sends = 0;
    uint32_t last = 0;
    auto send = [&](uint32_t id, const std::string&) { ++sends, last = id; };
    out.Tick(1000, send);
    CHECK(sends == 1 && last == 101);
    out.Tick(1100, send);
    CHECK(sends == 1);
    out.Tick(1400, send);
    CHECK(sends == 2 && last == 101);
    out.Ack(999);
    CHECK(out.size() == 2);
    out.Ack(101);
    out.Tick(1401, send);
    CHECK(sends == 3 && last == 102);
    bool gave_up = false;
    for (int i = 1; i <= kTries; ++i) gave_up |= out.Tick(1401 + i * kResendMs, send);
    CHECK(gave_up && out.size() == 0 && sends == 2 + kTries);
    Outbox<std::string> mixed;
    mixed.Push("typed");
    mixed.Push("notice");
    mixed.Push("typed");
    mixed.Tick(0, send);
    const auto typed = [](const std::string& text) { return text == "typed"; };
    mixed.DropIf(typed);
    CHECK(mixed.size() == 1);
    mixed.Tick(1, send);
    CHECK(last == 2);
    mixed.Push("typed");
    mixed.DropIf(typed);
    mixed.Ack(2);
    CHECK(mixed.size() == 0);

    Outbox<std::string> full;
    for (size_t i = 0; i < kQueueMax; ++i) CHECK(full.Push("x"));
    CHECK(!full.Push("x"));

    // The relay: a duplicate is forwarded once; a line over the budget is left
    // unanswered and goes through when resent later.
    Intake in;
    CHECK(in.Take(1, "a", 1000) == Intake::Result::kForward);
    CHECK(in.Take(1, "a", 1001) == Intake::Result::kDuplicate);
    CHECK(in.Take(2, "b", 1002) == Intake::Result::kForward);
    CHECK(in.Take(3, "c", 1003) == Intake::Result::kForward);
    CHECK(in.Take(4, "d", 1004) == Intake::Result::kForward);
    CHECK(in.Take(5, "e", 1005) == Intake::Result::kTooFast);
    CHECK(in.Take(5, "e", 1000 + kRefillMs) == Intake::Result::kForward);
    CHECK(in.Take(6, "\n", 2000) == Intake::Result::kBad);

    const std::string body = "rigged GT-R, back to street legal (grip: 125% -> 100%)";
    const std::string notice = std::string(kCarNotice) + body;
    CHECK(ValidText(notice));
    NoticeEchoes echoes;
    echoes.Sent(1, "Ana", notice, 0);
    CHECK(!echoes.Take("Bob", notice, 1));
    CHECK(!echoes.Take("Ana", "other", 2));
    CHECK(echoes.Take("Ana", notice, 3));
    echoes.Sent(1, "Ana", notice, 400);
    CHECK(!echoes.Take("Ana", notice, 401));
    echoes.Sent(2, "Ana", notice, 500);
    CHECK(echoes.Take("Ana", notice, 501));
    CHECK(!echoes.Take("Bob", notice, 502));
    echoes.Sent(3, "Ana", notice, 600);
    echoes.Failed();
    CHECK(!echoes.Take("Ana", notice, 601));
    echoes.Sent(4, "Ana", notice, 700);
    CHECK(!echoes.Take("Ana", notice, 60700));
    CHECK(CarNoticeBody(notice) == body);
    CHECK(CarNoticeBody(notice.substr(0, notice.size() - 1) + ", paint type: 9 -> Gloss and 2 more)").size());
    CHECK(CarNoticeBody("hello").empty());
    CHECK(CarNoticeBody(" " + notice).empty());
    CHECK(CarNoticeBody(kCarNotice).empty());
    CHECK(CarNoticeBody(std::string(kCarNotice) + "hello").empty());
    CHECK(CarNoticeBody(std::string(kCarNotice) + "rigged GT-R, back to street legal (hello)").empty());
    CHECK(CarNoticeBody(notice + " extra").empty());

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
