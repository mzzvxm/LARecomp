#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ffx_shader_tables.h"

namespace {

constexpr std::array kResources = {
    "ConstantBuffers", "SRVTextures", "UAVTextures", "SRVBuffers",
    "UAVBuffers", "Samplers", "RTAccelerationStructures",
};
constexpr std::array kFields = {"Names", "Bindings", "Counts", "Spaces"};

enum class Resource : size_t { Constant, SrvTexture, UavTexture, SrvBuffer, UavBuffer, Sampler };
enum class Type { Other, Image, Sampler, Array, Struct, Pointer };
enum Op : uint32_t {
    Name = 5, EntryPoint = 15, TypeImage = 25, TypeSampler = 26, TypeArray = 28,
    Capability = 17, TypeStruct = 30, TypePointer = 32, Constant = 43, Variable = 59, Decorate = 71,
};
constexpr uint32_t kComputeEntry = 5;
constexpr uint32_t kBindingDecoration = 33;
constexpr uint32_t kDescriptorSetDecoration = 34;
constexpr uint32_t kComputeDerivativeGroupQuads = 5288;
constexpr uint32_t kComputeDerivativeGroupLinear = 5350;

struct Id {
    std::string name;
    Type kind = Type::Other;
    uint32_t type = 0;
    uint32_t value = 0;
    uint32_t binding = UINT32_MAX;
    uint32_t space = UINT32_MAX;
    bool variable = false;
};

struct Binding {
    std::string name;
    uint32_t binding;
    uint32_t count;
    uint32_t space;
};

using Bindings = std::array<std::vector<Binding>, kResources.size()>;

void Require(bool ok, const char* message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}

std::string Text(std::span<const uint32_t> words) {
    const char* data = reinterpret_cast<const char*>(words.data());
    const char* end = static_cast<const char*>(std::memchr(data, 0, words.size_bytes()));
    Require(end != nullptr, "unterminated SPIR-V string");
    return {data, end};
}

bool IsIdentifier(std::string_view text) {
    return !text.empty() && text.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") == text.npos &&
        text.front() >= 'A';
}

std::vector<uint32_t> ReadModule(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    Require(size >= 20 && size % sizeof(uint32_t) == 0, "invalid SPIR-V file size");
    std::vector<uint32_t> words(static_cast<size_t>(size) / sizeof(uint32_t));
    input.seekg(0);
    Require(!!input.read(reinterpret_cast<char*>(words.data()), size), "incomplete SPIR-V file");
    Require(words[0] == 0x07230203 && words[3] != 0, "invalid SPIR-V header");
    return words;
}

Bindings Reflect(std::span<const uint32_t> words) {
    std::map<uint32_t, Id> ids;
    bool found_compute = false;
    for (size_t offset = 5; offset < words.size();) {
        const uint32_t word = words[offset];
        const uint32_t length = word >> 16;
        Require(length > 0 && length <= words.size() - offset, "truncated SPIR-V instruction");
        const auto op = words.subspan(offset + 1, length - 1);
        offset += length;
        switch (word & 0xffff) {
        case Name:
            Require(op.size() >= 2, "invalid OpName");
            ids[op[0]].name = Text(op.subspan(1));
            break;
        case EntryPoint:
            Require(op.size() >= 3 && op[0] == kComputeEntry && Text(op.subspan(2)) == "CS" && !found_compute,
                    "expected one compute entry named CS");
            found_compute = true;
            break;
        case Capability:
            Require(op.size() == 1, "invalid OpCapability");
            // The shared-memory SPD path requires neither group operations nor compute derivatives.
            Require((op[0] < 61 || op[0] > 68) && op[0] != 5019 &&
                    op[0] != kComputeDerivativeGroupQuads && op[0] != kComputeDerivativeGroupLinear,
                    "unsupported subgroup or compute derivative capability");
            break;
        case TypeImage:
            Require(op.size() >= 8, "invalid OpTypeImage");
            ids[op[0]].kind = Type::Image;
            ids[op[0]].value = op[6];
            break;
        case TypeSampler:
        case TypeStruct:
            Require(!op.empty(), "missing SPIR-V type ID");
            ids[op[0]].kind = (word & 0xffff) == TypeSampler ? Type::Sampler : Type::Struct;
            break;
        case TypeArray:
        case TypePointer:
            Require(op.size() == 3, "invalid SPIR-V array or pointer");
            if ((word & 0xffff) == TypeArray) {
                ids[op[0]].kind = Type::Array;
                ids[op[0]].type = op[1];
                ids[op[0]].value = op[2];
            } else {
                ids[op[0]].kind = Type::Pointer;
                ids[op[0]].type = op[2];
            }
            break;
        case Constant:
            if (op.size() == 3) {
                ids[op[1]].value = op[2];
            }
            break;
        case Variable:
            Require(op.size() >= 3, "invalid OpVariable");
            ids[op[1]].type = op[0];
            ids[op[1]].variable = true;
            break;
        case Decorate:
            Require(op.size() >= 2, "invalid OpDecorate");
            if (op[1] == kBindingDecoration || op[1] == kDescriptorSetDecoration) {
                Require(op.size() == 3, "missing descriptor binding or set value");
                auto& item = ids[op[0]];
                (op[1] == kBindingDecoration ? item.binding : item.space) = op[2];
            }
            break;
        }
    }
    Require(found_compute, "missing compute entry");
    Bindings reflected;
    std::set<uint32_t> used_bindings;
    for (const auto& [id, item] : ids) {
        if (item.binding == UINT32_MAX && item.space == UINT32_MAX) {
            continue;
        }
        Require(item.variable && item.binding != UINT32_MAX && item.space == 0 &&
                IsIdentifier(item.name) && used_bindings.insert(item.binding).second,
                "invalid or duplicate Vulkan descriptor");
        const Id& ptr = ids.at(item.type);
        Require(ptr.kind == Type::Pointer, "descriptor is missing its pointer type");
        const Id* type = &ids.at(ptr.type);
        uint32_t count = 1;
        if (type->kind == Type::Array) {
            count = ids.at(type->value).value;
            type = &ids.at(type->type);
            Require(count != 0, "descriptor array has no fixed size");
        }
        Resource resource;
        if (type->kind == Type::Image && type->value == 1 && item.binding < 128) {
            resource = Resource::SrvTexture;
        } else if (type->kind == Type::Image && type->value == 2 && item.binding >= 128 && item.binding < 256) {
            resource = Resource::UavTexture;
        } else if (type->kind == Type::Sampler && item.binding >= 320 && count == 1) {
            resource = Resource::Sampler;
        } else if (type->kind == Type::Struct && item.binding < 320) {
            resource = item.binding >= 256 ? Resource::Constant :
                (item.binding >= 128 ? Resource::UavBuffer : Resource::SrvBuffer);
        } else {
            throw std::runtime_error("descriptor type does not match the FidelityFX Vulkan binding range");
        }
        reflected[static_cast<size_t>(resource)].push_back({item.name, item.binding, count, item.space});
    }
    return reflected;
}

void EmitType(std::ostream& out) {
    out << "#pragma once\n#include <bit>\n#include <cstdint>\n\n"
           "#ifndef LARECOMP_FFX_SHADER_INFO\n#define LARECOMP_FFX_SHADER_INFO\n"
           "struct FfxLinuxPermutationInfo {\n"
           "    const uint8_t* blobData;\n    uint32_t blobSize;\n    const char* entryName;\n";
    for (auto resource : kResources) {
        out << "    uint32_t num" << resource << ";\n";
    }
    for (auto resource : kResources) {
        const std::string_view type(resource);
        const auto field = type == "ConstantBuffers" ? "constantBuffer" :
            type == "SRVTextures" ? "srvTexture" : type == "UAVTextures" ? "uavTexture" :
            type == "SRVBuffers" ? "srvBuffer" : type == "UAVBuffers" ? "uavBuffer" :
            type == "Samplers" ? "sampler" : "rtAccelerationStructure";
        out << "    const char** " << field << "Names;\n";
        for (auto member : {"Bindings", "Counts", "Spaces"}) {
            out << "    const uint32_t* " << field << member << ";\n";
        }
    }
    out << "};\n#endif\n\n";
}

void EmitBlob(std::ostream& out, const std::string& name, std::span<const uint32_t> words,
              const Bindings& groups) {
    out << "static constexpr uint32_t " << name << "_words[] = {\n" << std::hex;
    for (size_t i = 0; i < words.size(); ++i) {
        out << "0x" << words[i] << (i % 8 == 7 ? ",\n" : ", ");
    }
    out << std::dec << "\n};\n";
    for (size_t i = 0; i < groups.size(); ++i) {
        const auto& group = groups[i];
        if (group.empty()) {
            continue;
        }
        const std::string prefix = name + '_' + kResources[i];
        out << "static const char* " << prefix << "Names[] = {";
        for (const auto& item : group) {
            out << '"' << item.name << "\", ";
        }
        out << "};\n";
        for (size_t field = 1; field < kFields.size(); ++field) {
            out << "static constexpr uint32_t " << prefix << kFields[field] << "[] = {";
            for (const auto& item : group) {
                out << (field == 1 ? item.binding : (field == 2 ? item.count : item.space)) << ", ";
            }
            out << "};\n";
        }
    }

    out << "static const FfxLinuxPermutationInfo " << name << "_info = {\n"
        << "    reinterpret_cast<const uint8_t*>(" << name << "_words), sizeof(" << name
        << "_words), \"CS\",\n    ";
    for (const auto& group : groups) {
        out << group.size() << ", ";
    }
    out << '\n';
    for (size_t i = 0; i < groups.size(); ++i) {
        out << "    ";
        for (auto field : kFields) {
            out << (groups[i].empty() ? "nullptr" : name + '_' + kResources[i] + field) << ", ";
        }
        out << '\n';
    }
    out << "};\n\n";
}

}  // namespace

void WriteHeader(const std::filesystem::path& output, std::string_view name,
                 const std::filesystem::path& directory, std::span<char*> flags) {
    Require(IsIdentifier(name) && flags.size() <= 8, "invalid permutation name or option count");
    std::ofstream out(output, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    EmitType(out);
    out << "union " << name << "_PermutationKey {\n    uint32_t index;\n    struct {\n";
    for (const auto* flag : flags) {
        Require(IsIdentifier(flag), "invalid permutation option name");
        out << "        uint32_t " << flag << " : 1;\n";
    }
    out << "    };\n};\n\n";
    out << "static_assert(sizeof(" << name << "_PermutationKey) == 4);\n"
        << "inline bool " << name << "_CheckKey() {\n";
    size_t bit = 0;
    for (const auto* flag : flags) {
        out << "    { " << name << "_PermutationKey key{}; key.index = 0; key." << flag
            << " = 1; if (std::bit_cast<uint32_t>(key) != " << (1u << bit++) << ") return false; }\n";
    }
    out << "    return true;\n}\n\n";

    const size_t count = size_t{1} << flags.size();
    std::map<std::vector<uint32_t>, size_t> unique;
    std::vector<size_t> keys;
    for (size_t key = 0; key < count; ++key) {
        const auto file = directory / (std::to_string(key) + ".spv");
        try {
            auto words = ReadModule(file);
            const auto [it, inserted] = unique.try_emplace(std::move(words), unique.size());
            keys.push_back(it->second);
            if (inserted) {
                const std::string blob = std::string(name) + '_' + std::to_string(it->second);
                EmitBlob(out, blob, it->first, Reflect(it->first));
            }
        } catch (const std::exception& error) {
            throw std::runtime_error(file.string() + ": " + error.what());
        }
    }
    out << "static constexpr int32_t g_" << name << "_IndirectionTable[] = {\n    ";
    for (const auto key : keys) {
        out << key << ", ";
    }
    out << "\n};\nstatic const FfxLinuxPermutationInfo g_" << name << "_PermutationInfo[] = {\n";
    for (size_t index = 0; index < unique.size(); ++index) {
        out << "    " << name << '_' << index << "_info,\n";
    }
    out << "};\n";
    out.close();
}

#ifndef LARECOMP_FFX_TABLE_TEST
int main(int argc, char* argv[]) {
    try {
        Require(argc >= 5, "expected output, table name, SPIR-V directory and permutation options");
        WriteHeader(argv[1], argv[2], argv[3], {argv + 4, static_cast<size_t>(argc - 4)});
    } catch (const std::exception& error) {
        std::cerr << "FidelityFX shader tables: " << error.what() << '\n';
        return 1;
    }
}
#endif
