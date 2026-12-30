# Keep the caller's data and outputs untouched, including across repeated test runs.
set(root "${CMAKE_CURRENT_BINARY_DIR}/cli-test")
set(command "${PAYGUARD}" --data-dir "${SOURCE}/tests/data" --config "${SOURCE}/config/rules.json"
            --threads 2 --console-alerts 0)
file(MAKE_DIRECTORY "${root}")
file(WRITE "${root}/audit.log" "previous run\n")
foreach(run RANGE 1 2)
    execute_process(COMMAND ${command} --output "${root}" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "Run ${run} failed with ${rc}")
    endif()
    file(STRINGS "${root}/audit.log" lines)
    list(GET lines 0 first)
    list(LENGTH lines length)
    math(EXPR expected "1 + 31 * ${run}")
    if(NOT first STREQUAL "previous run" OR NOT length EQUAL expected)
        message(FATAL_ERROR "Run ${run} did not append exactly 31 decisions")
    endif()
endforeach()

file(READ "${root}/audit.log" before)
execute_process(COMMAND ${command} --output "${root}" --transactions "${root}/missing.csv"
                RESULT_VARIABLE rc)
file(READ "${root}/audit.log" after)
if(NOT rc EQUAL 2 OR NOT before STREQUAL after)
    message(FATAL_ERROR "A missing input must fail and preserve the audit log")
endif()

# A directory in place of an output file fails even when running as root.
foreach(name audit.log alerts.csv metrics.txt)
    set(out "${root}/blocked-${name}")
    file(MAKE_DIRECTORY "${out}/${name}")
    execute_process(COMMAND ${command} --output "${out}" RESULT_VARIABLE rc
                    OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    string(FIND "${stderr}" "${name}" position)
    if(NOT rc EQUAL 2 OR position EQUAL -1 OR stdout MATCHES "Wrote ")
        message(FATAL_ERROR "Expected a clear failure for ${name}, got ${rc}: ${stderr}")
    endif()
endforeach()
