add_executable(flow-protocol-consumer-smoke
    main.cpp
)

target_link_libraries(flow-protocol-consumer-smoke PRIVATE LogiFlow::Protocol)
target_compile_features(flow-protocol-consumer-smoke PRIVATE cxx_std_20)
logi_flow_configure_target(flow-protocol-consumer-smoke)

add_test(NAME flow-protocol-consumer-smoke COMMAND flow-protocol-consumer-smoke)

add_executable(flow-session-peer-example ${PROJECT_SOURCE_DIR}/examples/SessionPeer.cpp)
target_link_libraries(flow-session-peer-example PRIVATE LogiFlow::Session)
target_compile_options(flow-session-peer-example PRIVATE -Wall -Wextra -Werror -pedantic-errors)
logi_flow_configure_target(flow-session-peer-example NO_DEFAULT_WARNINGS)
add_test(NAME flow-session-peer-example COMMAND flow-session-peer-example)

add_executable(flow-protocol-domain-tests domain/Main.cpp domain/Settings.cpp domain/Discovery.cpp
    domain/Device.cpp domain/Identity.cpp domain/LegacyContext.cpp)
target_link_libraries(flow-protocol-domain-tests PRIVATE LogiFlow::Protocol)
target_compile_options(flow-protocol-domain-tests PRIVATE -Wall -Wextra -Werror -pedantic-errors)
logi_flow_configure_target(flow-protocol-domain-tests NO_DEFAULT_WARNINGS)
add_test(NAME flow-protocol-domain-tests COMMAND flow-protocol-domain-tests)
