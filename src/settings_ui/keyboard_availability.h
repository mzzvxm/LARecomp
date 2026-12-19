#pragma once

#include "../../documentation/contract/cpp/mini_json.h"
#include "mc_engine/input/key_names.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace larecomp::settings_ui {

struct ReservedBinding {
    std::string setting, value, default_value, layer;
    bool operator==(const ReservedBinding&) const = default;
    bool operator<(const ReservedBinding& other) const {
        return std::tie(setting, value, default_value, layer) <
               std::tie(other.setting, other.value, other.default_value, other.layer);
    }
};

struct KeyboardAvailability {
    std::vector<std::string> unsupported;
    std::vector<std::string> reserved;
    std::vector<ReservedBinding> reserved_bindings;
    bool operator==(const KeyboardAvailability&) const = default;
};

// Names are deduplicated by the same identity the binding rules use. The
// caller decides which shortcut keys the game intercepts.
inline KeyboardAvailability CollectKeyboardAvailability(
    std::span<const bindings::KeyName> names, const auto& has_scancode, const auto& is_reserved) {
    KeyboardAvailability result;
    std::set<int> seen;
    for (const auto& name : names) {
        if (!seen.insert(name.id).second) continue;
        if (!has_scancode(name.id)) result.unsupported.push_back(name.canonical);
        if (is_reserved(name.id)) result.reserved.push_back(name.canonical);
    }
    return result;
}

namespace availability_detail {
struct Span { size_t begin, end; };

inline void SkipSpace(std::string_view s, size_t& p) {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
}

// Called only after the whole document has passed the JSON parser. Keeping
// offsets into the original bytes preserves numeric precision and formatting.
inline size_t SkipString(std::string_view s, size_t p) {
    ++p;
    while (p < s.size()) {
        if (s[p] == '\\') { p += 2; continue; }
        if (s[p++] == '"') break;
    }
    return p;
}

inline size_t SkipValue(std::string_view s, size_t p) {
    if (s[p] == '"') return SkipString(s, p);
    if (s[p] == '{' || s[p] == '[') {
        std::vector<char> stack;
        do {
            const char c = s[p];
            if (c == '"') { p = SkipString(s, p); continue; }
            if (c == '{' || c == '[') stack.push_back(c);
            else if (c == '}' || c == ']') stack.pop_back();
            ++p;
        } while (!stack.empty());
        return p;
    }
    while (p < s.size() && s[p] != ',' && s[p] != '}' && s[p] != ']' &&
           s[p] != ' ' && s[p] != '\t' && s[p] != '\r' && s[p] != '\n') ++p;
    return p;
}

inline std::optional<Span> Member(std::string_view s, Span object, std::string_view wanted) {
    size_t p = object.begin + 1;
    std::optional<Span> found;
    for (;;) {
        SkipSpace(s, p);
        if (p >= object.end || s[p] == '}') break;
        const size_t key_start = p;
        p = SkipString(s, p);
        minijson::Json key;
        if (!minijson::Parse(s.substr(key_start, p - key_start), &key) || !key.IsString()) return std::nullopt;
        SkipSpace(s, p);
        ++p;  // colon, already validated
        SkipSpace(s, p);
        const size_t start = p;
        p = SkipValue(s, p);
        if (key.s == wanted) {
            if (found) return std::nullopt;  // do not publish ambiguous fields
            found = Span{start, p};
        }
        SkipSpace(s, p);
        if (s[p] == '}') break;
        ++p;  // comma
    }
    return found;
}

inline std::string JsonString(const std::string& name) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const unsigned char c : name) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 0x20) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += char(c);
    }
    return out + '"';
}

inline std::string StringArray(const std::vector<std::string>& names) {
    std::string out = "[";
    for (const auto& name : names) {
        if (out.size() > 1) out += ',';
        out += JsonString(name);
    }
    out += ']';
    return out;
}

inline std::string BindingsArray(const std::vector<ReservedBinding>& bindings) {
    std::string out = "[";
    for (const auto& [setting, value, default_value, layer] : bindings) {
        if (out.size() > 1) out += ',';
        out += "{\"setting\":" + JsonString(setting) + ",\"value\":" + JsonString(value) +
               ",\"default\":" + JsonString(default_value) + ",\"layer\":" + JsonString(layer) + "}";
    }
    out += ']';
    return out;
}
}  // namespace availability_detail

inline std::optional<std::string> PatchKeyboardAvailability(
    std::string_view json, const std::vector<std::string>& unsupported,
    const std::vector<std::string>& reserved,
    const std::vector<ReservedBinding>& reserved_bindings = {}, bool known_value = true) {
    using namespace availability_detail;
    minijson::Json doc;
    if (!minijson::Parse(json, &doc) || !doc.IsObject()) return std::nullopt;
    if (known_value) {
        if (const auto* catalog = doc.Find("settings"); catalog && catalog->IsObject()) {
            for (const auto& [key, item] : catalog->o) {
                const auto* full = item.Find("full");
                const std::string_view name = full && full->IsString() && full->s.starts_with("ui.bind.")
                                                  ? std::string_view(full->s) : std::string_view(key);
                if (name.starts_with("ui.bind.") &&
                    std::none_of(reserved_bindings.begin(), reserved_bindings.end(),
                                 [name](const auto& binding) { return binding.setting == name; })) return std::nullopt;
            }
        }
    }
    const auto* keyboard = doc.Find("keyboard_bindings");
    if (!keyboard || !keyboard->IsObject()) return std::nullopt;
    const auto* known = keyboard->Find("unsupported_keys_known");
    const auto* bad = keyboard->Find("unsupported_keys");
    const auto* shortcuts = keyboard->Find("reserved_keys");
    const auto* settings = keyboard->Find("reserved_bindings");
    if (!known || !known->IsBool() || !bad || !bad->IsArray() || !shortcuts || !shortcuts->IsArray() ||
        !settings || !settings->IsArray())
        return std::nullopt;
    const auto object = Member(json, {json.find('{'), json.size()}, "keyboard_bindings");
    if (!object) return std::nullopt;
    const auto known_span = Member(json, *object, "unsupported_keys_known");
    const auto bad_span = Member(json, *object, "unsupported_keys");
    const auto reserved_span = Member(json, *object, "reserved_keys");
    const auto settings_span = Member(json, *object, "reserved_bindings");
    if (!known_span || !bad_span || !reserved_span || !settings_span) return std::nullopt;
    std::array<std::pair<Span, std::string>, 4> changes{{
        {*known_span, known_value ? "true" : "false"}, {*bad_span, StringArray(unsupported)}, {*reserved_span, StringArray(reserved)},
        {*settings_span, BindingsArray(reserved_bindings)}}};
    std::sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.first.begin > b.first.begin; });
    std::string out(json);
    for (const auto& [span, replacement] : changes) out.replace(span.begin, span.end - span.begin, replacement);
    return out;
}

}  // namespace larecomp::settings_ui
