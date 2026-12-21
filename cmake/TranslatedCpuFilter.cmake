# Native translated code does not use privileged instructions or instructions that need
# additional OS/thread setup beyond the CPUID and XCR0 checks in the startup guard.
# Keep this list parseable by the launcher when computing its build key.
set(LARECOMP_NATIVE_EXCLUDED_FEATURES
    xsaves      # XSAVES/XRSTORS require supervisor privilege.
    shstk       # Shadow-stack instructions need per-thread OS enablement.
    uintr       # User interrupts need OS-enabled state and a per-thread target table.
    enqcmd      # ENQCMD needs a per-thread PASID set up by the OS.
    sgx         # Enclave instructions require OS-provisioned enclave state.
    kl          # Key Locker needs OS-enabled CR4.KL and a wrapping key.
    widekl      # Wide Key Locker has the same OS prerequisites.
    pconfig     # PCONFIG is privileged system configuration.
    invpcid     # INVPCID is privileged.
    wbnoinvd    # WBNOINVD is privileged.
    hreset      # HRESET is privileged.
    rdpru       # CR4.TSD can disable RDPRU in user mode.
    usermsr     # USERMSR requires OS configuration of accessible registers.
    waitpkg     # UMWAIT and TPAUSE can be disabled in user mode by the OS.
    lwp         # Lightweight profiling requires OS-managed extended state.
    fsgsbase    # Clang's probe does not check that the OS enabled FSGSBASE.
    ptwrite     # Clang's probe can disagree with the Processor Trace parent bit.
    amx-tile    # Tile data needs OS permission and dynamically allocated thread state.
    amx-int8    # Each AMX operation uses the same tile state.
    amx-bf16
    amx-fp16
    amx-fp8
    amx-complex
    amx-avx512
    amx-movrs
)
