add_executable(flow-session-compatibility-tests SessionCompatibilityTest.cpp)
target_link_libraries(flow-session-compatibility-tests PRIVATE LogiFlow::Protocol)
target_compile_features(flow-session-compatibility-tests PRIVATE cxx_std_20)
target_compile_options(flow-session-compatibility-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_dependencies(flow-session-compatibility-tests logi-flow-session-test-peer)

foreach(scenario inbound inbound-peer-removal outbound outbound-local-removal outbound-vacant-slot fresh post-remove
                  persistence-failure connect-fixed-peer startup-reconnect startup-no-reconnect startup-remove-guard startup-no-peer
                  readiness-ordering fresh-vacant-local-row device-settings-history device-settings-offline-unpair)
    add_test(NAME flow-session-${scenario}
        COMMAND flow-session-compatibility-tests $<TARGET_FILE:logi-flow-session-test-peer> ${scenario})
    set_tests_properties(flow-session-${scenario} PROPERTIES
        LABELS "session-compatibility" TIMEOUT 60 RESOURCE_LOCK flow-session-loopback)
endforeach()

add_test(NAME flow-session-fresh-settings-continuation
    COMMAND flow-session-compatibility-tests $<TARGET_FILE:logi-flow-session-test-peer> fresh-settings-continuation)
set_tests_properties(flow-session-fresh-settings-continuation PROPERTIES
    LABELS "session-compatibility;pairing-policy" TIMEOUT 90 RESOURCE_LOCK flow-session-loopback)

foreach(scenario input-safety keyboard-identity-refresh hid-control-inbound hid-control-outbound
                 scan-inbound scan-outbound scan-transition)
    add_test(NAME flow-session-${scenario}
        COMMAND flow-session-compatibility-tests $<TARGET_FILE:logi-flow-session-test-peer> ${scenario})
    set_tests_properties(flow-session-${scenario} PROPERTIES
        LABELS "session-compatibility;safety" TIMEOUT 60 RESOURCE_LOCK flow-session-loopback)
endforeach()

set(failure_scenarios failure-inbound-persistence failure-outbound-saved-persistence
    failure-inbound-confirmed-persistence failure-outbound-confirmed-persistence failure-outbound-mirror-persistence
    failure-inbound-confirmed-settings)
foreach(direction inbound outbound)
    foreach(failure writes settings disconnect retry ack-cancels reverse-cancels remove-cancels)
        list(APPEND failure_scenarios failure-${direction}-${failure})
    endforeach()
endforeach()
foreach(scenario IN LISTS failure_scenarios)
    add_test(NAME flow-session-${scenario}
        COMMAND flow-session-compatibility-tests $<TARGET_FILE:logi-flow-session-test-peer> ${scenario})
    set_tests_properties(flow-session-${scenario} PROPERTIES
        LABELS "session-compatibility;failure-path" TIMEOUT 60 RESOURCE_LOCK flow-session-loopback)
endforeach()
