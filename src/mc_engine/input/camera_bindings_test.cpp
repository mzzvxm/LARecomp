#include "camera_bindings.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace larecomp::camera_bindings;
static int checks = 0;
static void check(bool ok, const char* message) {
    ++checks;
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

int main() {
    const auto normal = migrate({"1", "2", "3", "4", "5"}, {4, 0, 3, 2, 1});
    check(normal[0].keys == "1" && normal[0].view == 4, "first default camera");
    check(normal[4].keys == "5" && normal[4].view == 1, "last default camera");
    const auto custom = migrate({"Q", "F2", "Mouse1", "3", "4", "5"}, {2, 4, 0, 1, 3, 8});
    check(custom[0].keys == "Q" && custom[0].view == 2 && custom[2].keys == "Mouse1" && custom[2].view == 0,
          "custom order and views remain paired");
    check(custom[4].keys == "4" && custom[4].view == 3, "legacy sixth key remains inactive");
    const auto missing = migrate({"2", "3"}, {4});
    check(missing[0].keys == "2" && missing[0].view == 4, "compacted empty and unknown legacy tokens");
    check(missing[1].keys == "3" && !missing[1].view, "a key without a view stays inactive");
    check(missing[2].keys.empty() && !missing[2].view, "unassigned position stays inactive");
    const auto no_keys = migrate({}, {4, 0, 3, 2, 1});
    check(no_keys[0].keys.empty() && no_keys[0].view == 4, "empty keys do not discard view values");
    const auto unusual = migrate({"A"}, {-5});
    check(unusual[0].view == -5, "retain legacy negative view");
    const auto linked = flatten({{{"A,B", 3}, {"C", 0}, {"", -1}, {"A", 4}, {"Z", 2}}},
                                [](std::string_view s) {
                                    std::vector<std::string> result;
                                    for (size_t p = 0; p < s.size();) {
                                        size_t n = s.find(',', p);
                                        result.emplace_back(s.substr(p, n == s.npos ? n : n-p));
                                        if (n == s.npos) break;
                                        p = n + 1;
                                    }
                                    return result;
                                });
    check(linked.size() == 5 && linked[0].key == "A" && linked[0].view == 3 &&
          linked[1].key == "B" && linked[1].view == 3 && linked[3].key == "A" && linked[3].view == 4,
          "multiple keys, duplicate keys and camera order");
    std::cout << checks << " checks passed\n";
}
