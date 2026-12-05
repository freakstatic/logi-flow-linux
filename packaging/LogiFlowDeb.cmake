install(TARGETS logi-flow-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT CLI)
install(FILES "${PROJECT_SOURCE_DIR}/docs/third-party-notices.md"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/logi-flow COMPONENT CLI)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/logi-flow COMPONENT CLI)

if(LOGI_FLOW_BUILD_UI)
    install(TARGETS logi-flow-ui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Desktop)
    install(FILES "${PROJECT_SOURCE_DIR}/assets/logi-flow-ui.desktop"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT Desktop)
    install(FILES "${PROJECT_SOURCE_DIR}/assets/icons/logi-flow.svg"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
        RENAME logi-flow-ui.svg COMPONENT Desktop)
endif()

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_PACKAGE_CONTACT "LogiFlow maintainers <https://github.com/freakstatic/logi-flow-linux/issues>")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Ricardo Maltez <freakstatic@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/freakstatic/logi-flow-linux")
set(CPACK_DEBIAN_PACKAGE_SECTION utils)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_STRIP_FILES ON)
include(CPack)
