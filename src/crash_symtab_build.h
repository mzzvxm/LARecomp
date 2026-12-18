#pragma once
// Makes larecomp.exe.sym (crash_symtab.h) from a linked, not yet stripped PE image: reads its COFF symbol table, keeps
// the names that are in code, and writes them sorted by address. Used by the build tool (crash_symtab_tool.cpp) and by
// the host test. Heap and standard containers are fine here: this never runs in a crashing process.

#include "crash_symtab.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string.h>
#include <string>
#include <vector>

namespace larecomp::crash::symtab {

struct Symbol {
  uint32_t rva = 0;
  std::string name;
  bool external = false;  // a global symbol wins over a local one that starts at the same address
};

struct Section {
  uint32_t rva = 0;
  uint32_t bytes = 0;  // the span of the section in memory
  bool code = false;
};

struct Extracted {
  std::vector<Symbol> symbols;
  std::vector<Section> sections;
  ImageId id;
  uint32_t image_size = 0;
  uint32_t symbols_in_table = 0;  // every entry of the COFF symbol table, for the report
};

namespace build_detail {

constexpr uint32_t kSectionCode = 0x00000020;     // IMAGE_SCN_CNT_CODE
constexpr uint32_t kSectionExecute = 0x20000000;  // IMAGE_SCN_MEM_EXECUTE

// The file image as a view: by RVA, through the section table.
struct FileView {
  const uint8_t* data = nullptr;
  size_t size = 0;
  uint32_t headers_bytes = 0;
  struct Map {
    uint32_t rva, bytes, file_offset;
  };
  std::vector<Map> maps;

  static const uint8_t* At(void* context, uint32_t rva, uint32_t bytes) {
    const auto* self = static_cast<const FileView*>(context);
    if (rva < self->headers_bytes) {
      if (static_cast<uint64_t>(rva) + bytes > self->size) return nullptr;
      return self->data + rva;
    }
    for (const Map& map : self->maps) {
      if (rva >= map.rva && static_cast<uint64_t>(rva) + bytes <= static_cast<uint64_t>(map.rva) + map.bytes) {
        const uint64_t offset = static_cast<uint64_t>(map.file_offset) + (rva - map.rva);
        if (offset + bytes > self->size) return nullptr;
        return self->data + offset;
      }
    }
    return nullptr;
  }
};

}  // namespace build_detail

// Reads the symbols of a PE32+ file. Empty on success when the file has no symbol table (the caller says so).
// `error` says why it could not read the file at all.
inline bool ExtractFromPe(const uint8_t* data, size_t size, Extracted* out, std::string* error) {
  using detail::Le16;
  using detail::Le32;
  if (size < 0x100 || data[0] != 'M' || data[1] != 'Z') {
    *error = "not a PE file";
    return false;
  }
  const uint32_t nt_offset = Le32(data + 0x3C);
  if (nt_offset > size || size - nt_offset < 24 + 112) {
    *error = "the PE header is outside the file";
    return false;
  }
  const uint8_t* nt = data + nt_offset;
  if (nt[0] != 'P' || nt[1] != 'E' || Le16(nt + 24) != 0x20B) {
    *error = "not a 64-bit PE image";
    return false;
  }
  const uint32_t section_count = Le16(nt + 6);
  const uint32_t symbol_table = Le32(nt + 12);
  const uint32_t symbol_count = Le32(nt + 16);
  const uint32_t optional_bytes = Le16(nt + 20);
  const uint32_t headers_bytes = Le32(nt + 24 + 60);
  const uint64_t sections_offset = static_cast<uint64_t>(nt_offset) + 24 + optional_bytes;
  if (sections_offset + static_cast<uint64_t>(section_count) * 40 > size) {
    *error = "the section table is outside the file";
    return false;
  }

  build_detail::FileView view;
  view.data = data;
  view.size = size;
  view.headers_bytes = headers_bytes;
  std::vector<uint8_t> section_is_code;  // by section number - 1
  for (uint32_t i = 0; i < section_count; ++i) {
    const uint8_t* header = data + sections_offset + static_cast<uint64_t>(i) * 40;
    const uint32_t virtual_size = Le32(header + 8);
    const uint32_t virtual_address = Le32(header + 12);
    const uint32_t raw_bytes = Le32(header + 16);
    const uint32_t raw_offset = Le32(header + 20);
    const uint32_t characteristics = Le32(header + 36);
    const bool code = (characteristics & (build_detail::kSectionCode | build_detail::kSectionExecute)) != 0;
    const uint32_t span = std::max(virtual_size, raw_bytes);
    section_is_code.push_back(code ? 1 : 0);
    out->sections.push_back({virtual_address, span, code});
    if (raw_bytes != 0) view.maps.push_back({virtual_address, raw_bytes, raw_offset});
  }

  ImageView image{&build_detail::FileView::At, &view};
  if (!ImageIdOf(image, &out->id, &out->image_size)) {
    *error = "cannot read the image's build id";
    return false;
  }

  out->symbols_in_table = symbol_count;
  if (symbol_table == 0 || symbol_count == 0) return true;
  const uint64_t table_end = static_cast<uint64_t>(symbol_table) + static_cast<uint64_t>(symbol_count) * 18;
  if (table_end + 4 > size) {
    *error = "the symbol table is outside the file";
    return false;
  }
  const uint8_t* strings = data + table_end;
  const uint32_t strings_bytes = Le32(strings);
  if (table_end + strings_bytes > size || strings_bytes < 4) {
    *error = "the string table is outside the file";
    return false;
  }
  for (uint32_t i = 0; i < symbol_count;) {
    const uint8_t* symbol = data + symbol_table + static_cast<uint64_t>(i) * 18;
    const uint8_t aux = symbol[17];
    const uint32_t step = 1 + aux;
    const uint32_t value = Le32(symbol + 8);
    const int16_t section = static_cast<int16_t>(Le16(symbol + 12));
    const uint8_t storage = symbol[16];
    i += step;
    if (section < 1 || static_cast<uint32_t>(section) > section_count) continue;  // absolute, undefined or debug
    if (!section_is_code[static_cast<size_t>(section) - 1]) continue;
    if (storage != 2 && storage != 3) continue;  // external or static
    std::string name;
    if (Le32(symbol) == 0) {  // long name: an offset into the string table
      const uint32_t at = Le32(symbol + 4);
      if (at < 4 || at >= strings_bytes) continue;
      const char* text = reinterpret_cast<const char*>(strings + at);
      const size_t room = strings_bytes - at;
      const size_t length = strnlen(text, room);
      if (length == room) continue;  // no NUL inside the table
      name.assign(text, length);
    } else {
      const char* text = reinterpret_cast<const char*>(symbol);
      name.assign(text, strnlen(text, 8));
    }
    if (name.empty() || name[0] == '.') continue;  // section names and assembler labels inside a function
    const Section& owner = out->sections[static_cast<size_t>(section) - 1];
    Symbol result;
    result.rva = owner.rva + value;
    result.name = std::move(name);
    result.external = storage == 2;
    out->symbols.push_back(std::move(result));
  }
  return true;
}

// Cuts a name to the length a report shows, at a character boundary.
inline std::string CutName(std::string name) {
  if (name.size() <= kMaxNameBytes) return name;
  size_t n = kMaxNameBytes - 3;
  while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
  name.resize(n);
  name += "...";
  return name;
}

// The file for `symbols` (already shaped: names demangled or not, cut). Sorted, one entry for each address, the
// sentinels that end each code section added.
inline std::vector<uint8_t> BuildFile(std::vector<Symbol> symbols, const std::vector<Section>& sections, const ImageId& id) {
  // The names of one address: the one that is not an import-style alias (a function and its __imp_ twin sit at one address), then
  // the global one. The first in this order is kept.
  const auto rank = [](const Symbol& symbol) {
    return (symbol.name.rfind("__imp_", 0) == 0 ? 2 : 0) + (symbol.external ? 0 : 1);
  };
  std::stable_sort(symbols.begin(), symbols.end(), [&rank](const Symbol& a, const Symbol& b) {
    if (a.rva != b.rva) return a.rva < b.rva;
    return rank(a) < rank(b);
  });
  std::vector<Symbol> kept;
  kept.reserve(symbols.size());
  for (Symbol& symbol : symbols) {
    if (!kept.empty() && kept.back().rva == symbol.rva) continue;
    kept.push_back(std::move(symbol));
  }
  std::string names;
  std::vector<Entry> entries;
  entries.reserve(kept.size() + sections.size());
  for (const Symbol& symbol : kept) {
    entries.push_back({symbol.rva, static_cast<uint32_t>(names.size())});
    names.append(symbol.name);
    names.push_back('\0');
  }
  for (const Section& section : sections) {
    if (!section.code) continue;
    const uint32_t end = section.rva + section.bytes;
    const auto after = std::lower_bound(entries.begin(), entries.end(), end,
                                        [](const Entry& entry, uint32_t value) { return entry.rva < value; });
    if (after != entries.end() && after->rva == end) continue;  // a symbol starts there
    entries.insert(after, {end, kNoName});
  }
  // A sentinel can fall before the first symbol of its section only when the section holds none: harmless.
  Header header{};
  std::memcpy(header.magic, kMagic, 8);
  header.version = kVersion;
  header.header_bytes = kHeaderBytes;
  std::memcpy(header.id, id.bytes, 16);
  header.count = static_cast<uint32_t>(entries.size());
  header.entries_offset = kHeaderBytes;
  header.names_offset = kHeaderBytes + header.count * static_cast<uint32_t>(sizeof(Entry));
  header.names_bytes = static_cast<uint32_t>(names.size());
  for (const Section& section : sections) {
    if (section.code) header.code_end = std::max(header.code_end, section.rva + section.bytes);
  }
  std::vector<uint8_t> file(header.names_offset + names.size());
  std::memcpy(file.data(), &header, sizeof(header));
  if (!entries.empty()) std::memcpy(file.data() + header.entries_offset, entries.data(), entries.size() * sizeof(Entry));
  if (!names.empty()) std::memcpy(file.data() + header.names_offset, names.data(), names.size());
  return file;
}

}  // namespace larecomp::crash::symtab
