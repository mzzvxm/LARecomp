#include "ffx_shader_tables.h"
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
using Words = std::vector<uint32_t>;

static Words Module(uint32_t srv = 1, uint32_t uav = 129, uint32_t cb = 256,
                    uint32_t sampler = 320, uint32_t set = 0, uint32_t count = 3,
                    uint32_t entry = 0x5343, uint32_t name = 's', bool buffers = false) {
    Words words{0x07230203, 0x00010500, 0, 30, 0};
    auto add = [&](uint32_t op, std::initializer_list<uint32_t> args) {
        words.push_back((static_cast<uint32_t>(args.size() + 1) << 16) | op);
        words.insert(words.end(), args);
    };
    add(15, {5, 1, entry});
    if (buffers) {
        add(30, {2});
        add(30, {3});
    } else {
        add(25, {2, 0, 0, 0, 0, 0, 1, 0});
        add(25, {3, 0, 0, 0, 0, 0, 2, 0});
    }
    add(26, {4});
    add(30, {5});
    add(43, {0, 6, count});
    add(28, {7, 2, 6});
    const uint32_t types[]{7, 3, 5, 4}, bindings[]{srv, uav, cb, sampler}, names[]{name, 'u', 'c', 'p'};
    for (uint32_t i = 0; i < 4; ++i) {
        add(32, {8 + i, 0, types[i]});
        add(59, {8 + i, 12 + i, 0});
        add(71, {12 + i, 33, bindings[i]});
        add(71, {12 + i, 34, set});
        add(5, {12 + i, names[i]});
    }
    return words;
}

struct TempFolder {
    fs::path path = fs::temp_directory_path() / ("ffx-shader-table-" + std::to_string(std::random_device{}()));
    TempFolder() {
        if (!fs::create_directory(path)) throw std::runtime_error("shader fixture folder already exists");
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

int main() try {
    const TempFolder fixture;
    const auto& dir = fixture.path;
    const auto output = dir / "result.h";
    auto save = [&](uint32_t key, const Words& words) {
        std::ofstream out(dir / (std::to_string(key) + ".spv"), std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.write(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(uint32_t));
    };
    char first[] = "FIRST", second[] = "SECOND";
    char* options[]{first, second};
    auto generate = [&](const Words& words) {
        save(0, words);
        WriteHeader(output, "test", dir, options);
    };
    const auto valid = Module();
    save(1, Module(2));
    save(2, valid);
    save(3, valid);
    generate(valid);
    std::ifstream input(output);
    const std::string table{std::istreambuf_iterator<char>(input), {}};
    input.close();
    for (std::string_view expected : {"FIRST : 1", "SECOND : 1", "0, 1, 0, 0,",
             "SRVTexturesNames[] = {\"s\"", "SRVTexturesCounts[] = {3,", "SRVTexturesSpaces[] = {0,",
             "SRVTexturesBindings[] = {1,", "UAVTexturesBindings[] = {129,",
             "ConstantBuffersBindings[] = {256,", "SamplersBindings[] = {320,"}) {
        if (table.find(expected) == table.npos) throw std::runtime_error(std::string(expected));
    }
    if (table.find("test_2_words") != table.npos) throw std::runtime_error("duplicate blob");
    generate(Module(1, 129, 256, 320, 0, 3, 0x5343, 's', true));
    std::ifstream buffer_input(output);
    const std::string buffer_table{std::istreambuf_iterator<char>(buffer_input), {}};
    buffer_input.close();
    for (std::string_view expected : {"SRVBuffersBindings[] = {1,", "SRVBuffersCounts[] = {3,",
                                     "UAVBuffersBindings[] = {129,", "UAVBuffersNames[] = {\"u\""}) {
        if (buffer_table.find(expected) == buffer_table.npos) throw std::runtime_error(std::string(expected));
    }
    auto magic = valid, truncated = valid, no_entry = valid;
    magic[0] = 0;
    truncated.push_back(0x00020005);
    no_entry.erase(no_entry.begin() + 5, no_entry.begin() + 9);
    auto reject = [&](const Words& words, std::string_view why) {
        try {
            generate(words);
        } catch (const std::exception& e) {
            if (std::string_view(e.what()).find(why) != std::string_view::npos) return;
            throw;
        }
        throw std::runtime_error("accepted " + std::string(why));
    };
    using Bad = std::pair<Words, std::string_view>;
    for (const auto& [words, why] : {
            Bad{{1, 2, 3}, "file size"}, Bad{magic, "header"}, Bad{truncated, "truncated"},
            Bad{no_entry, "missing compute entry"}, Bad{Module(1, 129, 256, 320, 0, 3, 'X'), "entry named CS"},
            Bad{Module(1, 129, 256, 320, 0, 3, 0x5343, 0), "invalid or duplicate"},
            Bad{Module(1, 129, 256, 320, 1), "invalid or duplicate"}, Bad{Module(1, 1), "invalid or duplicate"},
            Bad{Module(1, 129, 256, 320, 0, 0), "no fixed size"}, Bad{Module(128), "binding range"},
            Bad{Module(1, 127), "binding range"}, Bad{Module(1, 129, 320, 321), "binding range"},
            Bad{Module(1, 129, 256, 319), "binding range"}}) {
        reject(words, why);
    }
    for (uint32_t capability : {61, 62, 63, 64, 65, 66, 67, 68, 5019, 5288, 5350}) {
        auto unsupported = valid;
        unsupported.insert(unsupported.begin() + 5, {0x00020011, capability});
        reject(unsupported, "unsupported subgroup or compute derivative capability");
    }
    generate(valid);
    fs::remove_all(dir);
    std::cout << "FidelityFX shader table generation passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
