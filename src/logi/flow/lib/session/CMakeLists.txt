add_library(logi-flow-session STATIC
    SessionSettings.cpp
    GroupSettings.cpp
    FlowSession.cpp
    FlowSessionHandshake.cpp
    FlowSessionSettings.cpp
    FlowSessionInternal.hpp
    ClipboardSession.cpp)
add_library(LogiFlow::Session ALIAS logi-flow-session)
target_link_libraries(logi-flow-session PUBLIC LogiFlow::Protocol)
target_compile_features(logi-flow-session PUBLIC cxx_std_20)
set_target_properties(logi-flow-session PROPERTIES
    POSITION_INDEPENDENT_CODE ${LOGI_FLOW_POSITION_INDEPENDENT_CODE}
)
logi_flow_configure_target(logi-flow-session)

if(BUILD_TESTING)
    logi_flow_add_test(flow-session-engine-tests
        SOURCES ${PROJECT_SOURCE_DIR}/tests/FlowSessionTest.cpp
        LIBS LogiFlow::Session)
endif()
