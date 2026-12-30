// The crew list's reader: good answers, answers of a newer website, broken ones. Exit 0 = passed.

#include <cstdio>
#include <string>

#include "mc_engine/online/crews/crew_list.h"

using namespace larecomp::crew;

static int g_failed = 0;
#define CHECK(x) \
    do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); ++g_failed; } } while (0)

int main() {
    const std::string head = "status=ok\nversion=0123456789abcdef\n";
    List list;
    CHECK(ReadList(head + "crew=ARC\tbolt\t35b5b5\tboss\ttlmol\ncrew=NCR\tcrown\tA07BE8\txavler\n", list) == Answer::kNew);
    CHECK(list.version == "0123456789abcdef" && list.crews.size() == 2 && list.players.size() == 3);
    CHECK(list.Of("Tim_01") && list.Of("Tim_01")->tag == "ARC" && list.Of("Tim_01")->rgb == 0x35B5B5);
    CHECK(list.Of("T1M-0l") == list.Of("Tim_01"));
    CHECK(list.Of("Xavier") && list.Of("Xavier")->symbol == "crown");
    CHECK(!list.Of("Tim") && !list.Of("") && !List().Of("Boss"));

    const List before = list;
    CHECK(ReadList("status=same\nversion=0123456789abcdef\n", list) == Answer::kSame);
    CHECK(list.crews == before.crews);
    for (const std::string bad : {std::string(), std::string("<html>\n"), std::string("status=ok\n"), std::string("status=busy\nversion=0123456789abcdef\n"),
                                  std::string("status=ok\nversion=../../etc/passwd\n"), std::string("version=0123456789abcdef\ncrew=ARC\tbolt\t35b5b5\tx")})
        CHECK(ReadList(bad, list) == Answer::kBad);
    CHECK(list.crews == before.crews);

    std::puts(g_failed ? "FAILED" : "passed");
    return g_failed != 0;
}
