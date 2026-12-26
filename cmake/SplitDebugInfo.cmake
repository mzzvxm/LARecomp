# Takes the debug information out of an executable into <file>.debug beside it, after the link:
#   cmake -DOBJCOPY=<llvm-objcopy> -DEXE=<file> -P SplitDebugInfo.cmake
# A virus scanner or the search indexer can hold a file that was only just linked, and objcopy then fails with "Permission denied". So
# the stripped copy is written beside the executable and swapped in, and every step is tried again for about half a minute.

if(NOT OBJCOPY OR NOT EXE)
    message(FATAL_ERROR "SplitDebugInfo.cmake needs -DOBJCOPY=<objcopy> and -DEXE=<executable>.")
endif()

set(_stripped "${EXE}.stripped")

# Runs the command until it succeeds. _file is what the error names when it never does.
function(run_patiently _file)
    set(_output "")
    foreach(_wait 1 1 2 2 4 4 8 8 0)
        execute_process(COMMAND ${ARGN} RESULT_VARIABLE _result OUTPUT_VARIABLE _output ERROR_VARIABLE _output)
        if(_result STREQUAL "0")
            return()
        endif()
        if(_wait)
            message(STATUS "${_file} is busy, trying again in ${_wait} s")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${_wait})
        endif()
    endforeach()
    file(REMOVE "${_stripped}")
    string(STRIP "${_output}" _output)
    message(NOTICE "error: Could not write ${_file}. Another program may be holding it, often a virus scanner. Wait a minute and build again. (${_output})")
    message(FATAL_ERROR "The debug information could not be split off.")
endfunction()

run_patiently("${EXE}.debug" "${OBJCOPY}" --only-keep-debug "${EXE}" "${EXE}.debug")
run_patiently("${_stripped}" "${OBJCOPY}" --strip-all "--add-gnu-debuglink=${EXE}.debug" "${EXE}" "${_stripped}")
run_patiently("${EXE}" "${CMAKE_COMMAND}" -E rename "${_stripped}" "${EXE}")
