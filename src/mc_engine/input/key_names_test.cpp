#include "key_names.h"
#include "kbm_input.h"
#include <rex/input_keys.h>

#include <iostream>
#include <set>
#include <string>

int main() {
    std::set<std::string> seen;
    int checks = 0;
    for (const auto& name : larecomp::bindings::key_names()) {
        if (!seen.insert(name.name).second) { std::cerr << "duplicate " << name.name << '\n'; return 1; }
        const auto* mouse = larecomp::kbm::FindMouseKeyByName(name.name);
        const int actual = mouse ? mouse->id : static_cast<int>(rex::ParseVirtualKey(name.name));
        if (!actual || actual != name.id || (mouse && name.canonical != mouse->name)) {
            std::cerr << "mapper disagrees about " << name.name << '\n'; return 1;
        }
        if (!mouse && rex::VirtualKeyToString(static_cast<rex::VirtualKey>(actual)) != name.canonical) {
            std::cerr << "canonical name disagrees for " << name.name << '\n'; return 1;
        }
        if (bool(mouse) != name.case_insensitive) { std::cerr << "case rule for " << name.name << '\n'; return 1; }
        ++checks;
    }
    for (int id = 1; id < 255; ++id) {
        const auto name = rex::VirtualKeyToString(static_cast<rex::VirtualKey>(id));
        if (name.empty()) continue;
        // Wheel and mouse identities are supplied by the native mouse table.
        if (!seen.contains(name)) { std::cerr << "missing SDK key " << name << '\n'; return 1; }
    }
    std::cout << checks << " key names match the input mapper\n";
}
