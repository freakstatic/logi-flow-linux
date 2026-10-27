# This target deliberately lives outside src/logi/flow/lib and uses only the
# protocol target's public include/link interface. It is a build-tree consumer
# smoke test; tests/package-consumer separately validates the installed package.
add_executable(flow-protocol-consumer-smoke
    main.cpp
)

target_link_libraries(flow-protocol-consumer-smoke PRIVATE LogiFlow::Protocol)
target_compile_features(flow-protocol-consumer-smoke PRIVATE cxx_std_20)
target_compile_options(flow-protocol-consumer-smoke PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

add_test(NAME flow-protocol-consumer-smoke COMMAND flow-protocol-consumer-smoke)

add_executable(flow-session-peer-example ${PROJECT_SOURCE_DIR}/examples/SessionPeer.cpp)
target_link_libraries(flow-session-peer-example PRIVATE LogiFlow::Session)
target_compile_options(flow-session-peer-example PRIVATE -Wall -Wextra -Werror -pedantic-errors)
add_test(NAME flow-session-peer-example COMMAND flow-session-peer-example)
