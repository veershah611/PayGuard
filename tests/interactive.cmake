# Drive the menu with redirected input so the same test works on all CI platforms.
string(RANDOM LENGTH 10 id)
set(root "${CMAKE_CURRENT_BINARY_DIR}/interactive-${id}")
set(command "${PAYGUARD}" --data-dir "${SOURCE}/tests/data" --config "${SOURCE}/config/rules.json"
            --threads 2 --console-alerts 0)
file(MAKE_DIRECTORY "${root}")
file(WRITE "${root}/input.txt"
    "invalid\n1\nq\n1\nC1001\nM501\nbad\n250\nAhmedabad\n"
    "1\nC1002\nM501\n10\nMumbai\n1\nUNKNOWN\nM501\n10\nPune\n"
    "3\n1\n3\n2\n3\n3\n3\n4\n3\n5\n3\n6\n"
    "4\n5\n100\n10000\n42\n6\n2\n7\n8\n9\n2\nC1001\n0\n")
execute_process(COMMAND ${command} --interactive --output "${root}"
                INPUT_FILE "${root}/input.txt" RESULT_VARIABLE rc
                OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT rc EQUAL 0 OR stdout MATCHES "Error:|FAILED")
    message(FATAL_ERROR "Menu failed: ${rc} ${stderr}\n${stdout}")
endif()
foreach(expected "Invalid choice" "Returned to menu" "Enter a positive amount"
                 "5000.00 -> INR 4750.00" "CARD_BLOCKED" "UNKNOWN_CARD"
                 "90 / 100" "BATCH RESULTS  /  31 transactions" "Fraud recall"
                 "FRAUD ALERTS" "TRANSACTION HISTORY" "SYSTEM STATISTICS"
                 "Balance          INR 4750.00" "Session ended")
    string(FIND "${stdout}" "${expected}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "Missing menu output: ${expected}\n${stdout}")
    endif()
endforeach()
file(GLOB sessions "${root}/session-*")
file(READ "${sessions}/audit.log" audit)
foreach(expected "P1 | C1001 | 250.00 | APPROVE"
                 "FLAG | score=45 | VELOCITY" "FLAG | score=45 | GEO_IMPOSSIBLE"
                 "FLAG | score=40 | AMOUNT_ANOMALY" "FRAUD_SUSPECTED,BLOCKED_MERCHANT"
                 "FLAG | score=40 | ROUND_AMOUNT_BURST"
                 "DECLINE | score=90 | FRAUD_SUSPECTED,VELOCITY,GEO_IMPOSSIBLE")
    string(FIND "${audit}" "${expected}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "Missing decision: ${expected}\n${audit}")
    endif()
endforeach()
foreach(path sample-1/audit.log sample-1/alerts.csv data-1/labels.csv benchmark-1/metrics.txt)
    if(NOT EXISTS "${sessions}/${path}")
        message(FATAL_ERROR "Missing ${path}")
    endif()
endforeach()

# EOF mid-prompt should exit cleanly, with no file written for a cancelled payment.
file(WRITE "${root}/input.txt" "1\nC1001\nM501\n250\nAhmedabad\n8\n1\nC1001\n")
execute_process(COMMAND ${command} -i --no-audit --output "${root}/silent"
                INPUT_FILE "${root}/input.txt" RESULT_VARIABLE rc OUTPUT_VARIABLE stdout)
file(GLOB_RECURSE logs "${root}/silent/*.log")
if(NOT rc EQUAL 0 OR logs OR NOT stdout MATCHES "TRANSACTION HISTORY" OR NOT stdout MATCHES "Session ended")
    message(FATAL_ERROR "Unexpected result with --no-audit or EOF: ${stdout}")
endif()
