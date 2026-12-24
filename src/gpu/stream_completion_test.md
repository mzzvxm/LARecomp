# Command stream completion test

This test builds an instrumented copy of `stream.cpp` in a temporary folder and
checks how it waits for work to finish, the order results are published in, how it
stops, and that a notification is never sent twice. You need Python 3 and a C++20
compiler.

On Windows, run it from the repository root in a configured LLVM developer
shell:

```powershell
python src/gpu/stream_completion_test.py --compiler clang-cl --mutations
```

On Linux, use Clang or GCC:

```sh
python3 src/gpu/stream_completion_test.py --compiler clang++ --mutations
```

