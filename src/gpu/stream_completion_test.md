# Command stream completion test

The standalone fixture instruments `stream.cpp` in a temporary directory and
checks completion waits, publication order, stop behavior, and the guard that
prevents repeat notifications. It needs Python 3 and a C++20 compiler.

On Windows, run it from the repository root in a configured LLVM developer
shell:

```powershell
python src/gpu/stream_completion_test.py --compiler clang-cl --mutations
```

On Linux, run the same fixture with Clang or GCC:

```sh
python3 src/gpu/stream_completion_test.py --compiler clang++ --mutations
```

The Linux compile uses `-pthread`; no Windows SDK or `kernel32.lib` is needed.
