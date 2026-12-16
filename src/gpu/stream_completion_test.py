"""Build the actual completion path with standalone probes for waits and notifications."""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
GUARD = """  if (sequence <= executed_sequence_.load(std::memory_order_relaxed)) {
    return;
  }
"""
WAIT_RETURN = """    return stop_.load(std::memory_order_acquire) ||
           executed_sequence_.load(std::memory_order_acquire) >= sequence;"""
NOTIFY = "  done_cv_.notify_all();"


def edit(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"expected one occurrence of {old!r}")
    return source.replace(old, new, 1)


def instrument(source):
    wait_begin = source.index("void CommandStream::WaitExecuted")
    wait_end = source.index("// --- consumer", wait_begin)
    wait = source[wait_begin:wait_end]
    wait = edit(wait, "    for (;;) {", "    completion_test::OnSpin();\n    for (;;) {")
    condition = wait[wait.index("  done_cv_.wait"):].split("    return ", 1)[1].split(";", 1)[0]
    wait = edit(wait, "    return " + condition + ";",
                "    return completion_test::OnPredicate(done_mutex_, done_cv_, sequence,\n"
                "                                        " + condition + ");")
    source = source[:wait_begin] + wait + source[wait_end:]
    mark = source.index("void CommandStream::MarkExecuted")
    source = source[:mark] + edit(source[mark:], NOTIFY, NOTIFY + "\n  completion_test::OnNotify();")
    return """#include "stream.h"
namespace completion_test {
void OnSpin();
bool OnPredicate(std::mutex&, std::condition_variable&, uint64_t, bool);
void OnNotify();
}
""" + source


def build(compiler, scratch, source, name):
    stream = scratch / (name + ".cpp")
    binary = scratch / (name + (".exe" if sys.platform == "win32" else ""))
    stream.write_text(instrument(source), encoding="utf-8")
    if sys.platform == "win32":
        command = [compiler, "/nologo", "/std:c++20", "/O2", "/EHsc", "/W4", "/WX",
                   f"/I{HERE}", f"/I{HERE.parent}", f"/I{scratch}", str(stream),
                   str(HERE / "stream_completion_test.cpp"), f"/Fe:{binary}", "kernel32.lib"]
    else:
        command = [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                   f"-I{HERE}", f"-I{HERE.parent}", f"-I{scratch}", str(stream),
                   str(HERE / "stream_completion_test.cpp"), "-o", str(binary)]
    subprocess.run(command, cwd=scratch, check=True, timeout=30)
    return binary


def run(binary, mode, failure=None):
    result = subprocess.run([binary, mode], capture_output=True, text=True, timeout=8, check=False)
    if failure is None:
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        print(result.stdout, end="")
    elif result.returncode != 1 or failure not in result.stderr:
        raise RuntimeError(f"{binary.stem}: expected {failure!r}, got {result}")
    else:
        print(f"CAUGHT {binary.stem}: {result.stderr.strip()}")


def mutations(source):
    yield "repeat-equal", edit(source, GUARD, GUARD.replace("<=", "<")), "check-cv", "one notification per waited record"
    yield "repeat-older", edit(source, GUARD, GUARD.replace("<=", "==")), "check-cv", "an older marker issues no notification"
    yield "future-sequence", edit(
        source, "executed_sequence_.store(sequence, std::memory_order_release);",
        "executed_sequence_.store(sequence + 1, std::memory_order_release);",
    ), "check-order", "spurious wake stays below the marker"
    yield "stop-state", edit(
        source, "stop_.store(true, std::memory_order_seq_cst);",
        "stop_.store(false, std::memory_order_seq_cst);",
    ), "check-order", "Stop releases a parked guest"
    yield "stop-predicate", edit(
        source, WAIT_RETURN, "    return executed_sequence_.load(std::memory_order_acquire) >= sequence;",
    ), "check-order", "Stop releases a parked guest"
    stop_begin = source.index("void CommandStream::Stop")
    stop_end = source.index("// --- producer", stop_begin)
    stop = edit(source[stop_begin:stop_end], NOTIFY, "")
    yield "stop-notify", source[:stop_begin] + stop + source[stop_end:], "check-order", "Stop releases a parked guest"
    yield "stop-spin", edit(
        source, "if (stopped() || executed_sequence_.load", "if (executed_sequence_.load",
    ), "check-spin", "Stop ends the active spin before parking"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default_compiler = "clang-cl" if sys.platform == "win32" else "clang++"
    parser.add_argument("--compiler", default=default_compiler,
                        help="clang-cl on Windows or clang++/g++ on Linux")
    parser.add_argument("--mutations", action="store_true")
    args = parser.parse_args()
    source = (HERE / "stream.cpp").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="stream-completion-") as directory:
        scratch = Path(directory)
        log = scratch / "rex" / "logging" / "log_category.h"
        log.parent.mkdir(parents=True)
        log.write_text("#pragma once\n#include <cstdlib>\n#define REXLOG_ERROR(...) std::abort()\n", encoding="utf-8")
        candidate = build(args.compiler, scratch, source, "candidate")
        control = build(args.compiler, scratch, edit(source, GUARD, ""), "control")
        run(candidate, "check-cv")
        run(candidate, "check-order")
        run(candidate, "check-spin")
        for binary, mode in ((control, "bench-control"), (candidate, "bench-candidate"),
                             (candidate, "bench-candidate"), (control, "bench-control")):
            run(binary, mode)
        if args.mutations:
            run(control, "check-cv", "one notification per waited record")
            for name, mutant, mode, failure in mutations(source):
                run(build(args.compiler, scratch, mutant, name), mode, failure)


if __name__ == "__main__":
    main()
