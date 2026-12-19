#include "rage_fatal_note.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Every allocation the process makes is counted, so a test can say that a call made none: the note is written and read inside
// a crash handler, where the heap may be locked by the thread that crashed.
namespace {
std::atomic<long> g_allocations{0};
}
void* operator new(std::size_t size) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* memory = std::malloc(size ? size : 1)) return memory;
  throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return operator new(size); }
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }

namespace {
int failures = 0;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", description);
    ++failures;
  }
}

// What the crash report would write for a note: empty when there is no line.
std::string Line(const larecomp::rage_fatal::Note& note, bool* truncated = nullptr) {
  char buffer[larecomp::rage_fatal::kLineBufferBytes];
  larecomp::crash::Text text(buffer, sizeof(buffer));
  const bool any = note.Append(text);
  if (truncated) *truncated = text.truncated();
  if (!any && text.size() != 0) return "<appended without saying so>";
  return std::string(text.data(), text.size());
}

constexpr std::string_view kAllocatorMessage = "sysMemMultiAllocator::Free(%p) - Not owned by any known heap?";

// Several threads call Record at once while another reads: exactly one of them is kept, whole, and every call is counted.
void RecordFromManyThreads() {
  using larecomp::rage_fatal::Note;
  constexpr int kWriters = 4;
  constexpr int kRounds = 300;
  int torn = 0;
  int wrong_count = 0;
  int empty_at_end = 0;
  for (int round = 0; round < kRounds; ++round) {
    auto note = std::make_unique<Note>();
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<bool> done{false};
    std::atomic<int> torn_lines{0};
    std::vector<std::thread> writers;
    for (int writer = 0; writer < kWriters; ++writer) {
      writers.emplace_back([&, writer] {
        ready.fetch_add(1);
        while (!go.load()) std::this_thread::yield();
        char format[32];
        std::snprintf(format, sizeof(format), "fatal number %d", writer);
        note->Record(format, "", "", "", 0x1000u + writer, 0x2000u + writer, 0x3000u + writer);
      });
    }
    // A reader that looks at the note while the writers race: a line, when there is one, belongs to one writer entirely.
    auto consistent = [&](const std::string& line) {
      for (int writer = 0; writer < kWriters; ++writer) {
        char expected[96];
        std::snprintf(expected, sizeof(expected), "Game fatal: fatal number %d | r4=0x%08X r5=0x%08X r6=0x%08X", writer,
                      0x1000u + writer, 0x2000u + writer, 0x3000u + writer);
        if (line.rfind(expected, 0) == 0) return true;
      }
      return false;
    };
    std::thread reader([&] {
      while (!done.load()) {
        const std::string line = Line(*note);
        if (!line.empty() && !consistent(line)) torn_lines.fetch_add(1);
      }
    });
    while (ready.load() < kWriters) std::this_thread::yield();
    go.store(true);
    for (auto& writer : writers) writer.join();
    done.store(true);
    reader.join();
    torn += torn_lines.load();
    const std::string final_line = Line(*note);
    if (final_line.empty()) ++empty_at_end;
    else if (!consistent(final_line)) ++torn;
    if (note->Count() != static_cast<uint32_t>(kWriters)) ++wrong_count;
  }
  Check(torn == 0, "a line read while several threads record is never a mix of two fatals");
  Check(empty_at_end == 0, "after the writers are done the note holds a fatal");
  Check(wrong_count == 0, "every call is counted, whichever one was kept");
}
}  // namespace

int main() {
  using larecomp::rage_fatal::DescribeUnownedPointer;
  using larecomp::rage_fatal::IsUnownedPointerMessage;
  using larecomp::rage_fatal::kMaxLineBytes;
  using larecomp::rage_fatal::kReadsAsNothing;
  using larecomp::rage_fatal::kReadsAsNull;
  using larecomp::rage_fatal::kReadsAsResource;
  using larecomp::rage_fatal::kReadsAsText;
  using larecomp::rage_fatal::Note;

  // The game never called its fatal routine: the crash block gets no line.
  {
    Note note;
    Check(Line(note).empty(), "a note nobody wrote says nothing");
    Check(note.Count() == 0, "a note nobody wrote counts nothing");
  }

  // The allocator was handed a pointer none of its heaps owns: the line says so and what the value looks like.
  {
    Note note;
    note.Record(kAllocatorMessage, "", "", "", 0x61234560u, 0, 0);
    Check(Line(note) ==
              "Game fatal: sysMemMultiAllocator::Free(%p) - Not owned by any known heap? | r4=0x61234560 r5=0x00000000 "
              "r6=0x00000000 | no heap of the game's allocator owns the pointer; it is in 0x50000000-0x6FFFFFFF, the range "
              "resource files are built for; the guest heap also uses that range, so the value alone does not say which "
              "it is",
          "the allocator's fatal is repeated with its pointer and what the value looks like");
    Check(note.Count() == 1, "one fatal, counted once");
  }
  {
    Note note;
    note.Record("sysMemMultiAllocator::Resize(%p) - Not owned by any known heap?", "", "", "", 0x00000120u, 0, 0);
    Check(Line(note).find("it looks like a null pointer plus an offset: it is in the first 64 KiB") != std::string::npos,
          "the allocator's resize fatal reads its pointer the same way");
  }

  // The first fatal is kept; later ones are counted and not allowed to replace it.
  {
    Note note;
    note.Record("first %s: %s", "alpha", "beta", "", 0x11111111u, 0x22222222u, 0x33333333u);
    note.Record("second fatal", "other", "", "", 1, 2, 3);
    const std::string line = Line(note);
    Check(line ==
              "Game fatal: first %s: %s | r4=0x11111111 r5=0x22222222 r6=0x33333333 | text arguments: 'alpha' 'beta' | 1 "
              "more fatal(s) were called after it",
          "the first fatal stays and the second is only counted");
    Check(note.Count() == 2, "both fatals counted");
  }

  // Only the allocator's message gets a reading of r4: for every other fatal r4 may be a string or a number.
  {
    Note note;
    note.Record("some other fatal - error %08x", "", "", "", 0x10, 0, 0);
    Check(Line(note).find("the pointer") == std::string::npos, "r4 of another fatal is not read as a pointer");
  }
  {
    Note note;
    note.Record("sysMemMultiAllocator::Free(%p) - a different reason", "", "", "", 0x10, 0, 0);
    Check(Line(note).find("the pointer") == std::string::npos, "the allocator's other messages are not read as unowned pointers");
  }

  // A message that could not be read says so, with the registers.
  {
    Note note;
    note.Record("", "", "", "", 0xDEADBEEFu, 0, 0);
    Check(Line(note) == "Game fatal: <unreadable> | r4=0xDEADBEEF r5=0x00000000 r6=0x00000000", "an unreadable format is named as such");
  }

  // Text from guest memory is never trusted: non-printable bytes become '?', long text is cut, nothing runs past the buffers.
  {
    Note note;
    const std::string format = std::string("odd\x01\x7f\xff text ") + std::string(400, 'x');
    note.Record(format, std::string(300, 'a'), "", "tail", 0, 0, 0);
    bool truncated = false;
    const std::string line = Line(note, &truncated);
    Check(!truncated, "a cut message still fits the report's line");
    Check(line.rfind("Game fatal: odd??? text xxx", 0) == 0, "non-printable bytes are replaced");
    Check(line.find('\x01') == std::string::npos && line.find('\xff') == std::string::npos, "no raw control byte reaches the report");
    Check(line.find("'tail'") != std::string::npos, "a later text argument survives a long earlier one");
  }

  // The longest line: every text at its limit, the allocator's message, a count of later fatals. It is the size the buffers
  // are checked against at compile time (kMaxLineBytes), so the arithmetic is compared with what Append really writes.
  {
    Note note;
    std::string format(kAllocatorMessage);
    format.append(500, 'z');
    note.Record(format, std::string(200, 'a'), std::string(200, 'b'), std::string(200, 'c'), 0x61234560u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    for (int i = 0; i < 70000; ++i) note.Record("more", "", "", "", 0, 0, 0);
    bool truncated = false;
    const std::string line = Line(note, &truncated);
    Check(!truncated, "the longest line fits the report's buffer");
    Check(line.size() <= kMaxLineBytes, "no line is longer than the size the buffers were checked against");
    Check(line.size() + 10 > kMaxLineBytes, "the size the buffers were checked against is about the longest line, not far above it");
  }

  // A report cut by a full buffer says it was cut, and does not write past it.
  {
    Note note;
    note.Record(kAllocatorMessage, "", "", "", 0, 0, 0);
    char small[40];
    larecomp::crash::Text text(small, sizeof(small));
    Check(note.Append(text) && text.truncated() && text.size() == sizeof(small), "a small buffer is filled and flagged, not overrun");
  }

  // Writing and reading the note make no allocation: they run inside a crash handler.
  {
    Note note;
    char buffer[larecomp::rage_fatal::kLineBufferBytes];
    larecomp::crash::Text text(buffer, sizeof(buffer));
    const long before = g_allocations.load();
    note.Record(kAllocatorMessage, "alpha", "beta", "gamma", 0x61234560u, 1, 2);
    note.Record("a second one", "", "", "", 0, 0, 0);
    const bool any = note.Append(text);
    const long after = g_allocations.load();
    Check(any && text.size() > 0, "the allocation check wrote a line");
    Check(after == before, "recording and appending allocate nothing");
  }

  RecordFromManyThreads();

  Check(IsUnownedPointerMessage(kAllocatorMessage), "the allocator's message is recognised");
  Check(IsUnownedPointerMessage("sysMemMultiAllocator::Resize(%p) - Not owned by any known heap?"), "so is its resize message");
  Check(!IsUnownedPointerMessage("sysMemMultiAllocator::Alloc(%d)"), "another allocator message is not");
  Check(!IsUnownedPointerMessage("sysMemMultiAllocator::Free(%p) - a different reason"), "nor is another reason for the same call");
  Check(!IsUnownedPointerMessage("Not owned by any known heap"), "nor is the reason alone");
  Check(!IsUnownedPointerMessage(""), "an empty format is not");

  const auto is = [](uint32_t pointer, std::string_view reading) { return DescribeUnownedPointer(pointer) == reading; };
  Check(is(0, kReadsAsNull), "null");
  Check(is(0x10, kReadsAsNull), "null plus an offset");
  Check(is(0xFFFF, kReadsAsNull), "the last byte of the first 64 KiB");
  Check(is(0x10000, kReadsAsNothing), "just past the first 64 KiB is an ordinary address");
  Check(is(0x50000000u, kReadsAsResource), "a virtual built-for address");
  Check(is(0x6FFFFFFFu, kReadsAsResource), "a physical built-for address");
  Check(is(0x70000000u, kReadsAsNothing), "past the built-for range");
  Check(is(0x4FFFFFFFu, kReadsAsNothing), "before the built-for range");
  Check(is(0x6C6F6164u, kReadsAsResource), "the built-for range wins over text that lies in it");
  Check(is(0x41424344u, kReadsAsText), "four printable bytes");
  Check(is(0x30005000u, kReadsAsNothing), "an address no reading says more about");

#if defined(_WIN32)
  // Windows: the routine ends on its own breakpoint, and the hook leaves it to it. The end the hook makes elsewhere is nothing
  // here (the crash_report_trap_test, Linux only, shows what it does there).
  {
    larecomp::rage_fatal::EndHere();
    { larecomp::rage_fatal::EndAtScopeExit end_here; }
    Check(true, "ending the hook on Windows does not trap");
  }
#endif

  // The report reads the process-wide note: it starts empty and can be written once.
  {
    char buffer[64];
    larecomp::crash::Text text(buffer, sizeof(buffer));
    Check(!larecomp::rage_fatal::latest.Append(text) && text.size() == 0, "the process-wide note starts empty");
  }

  if (!failures) std::puts("rage_fatal_note_test: PASS");
  return failures ? 1 : 0;
}
