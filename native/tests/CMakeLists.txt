add_executable(cybersnapper-core-tests TestCore.cpp)
target_link_libraries(cybersnapper-core-tests PRIVATE cybersnapper_core ${CYBERSNAPPER_SQLITE_TARGET})
add_test(NAME cybersnapper-core-tests COMMAND cybersnapper-core-tests)

if(CYBERSNAPPER_BUILD_GUI AND CYBERSNAPPER_BUILD_GUI_TESTS)
  add_executable(cybersnapper-gui-tests TestGui.cpp)
  target_link_libraries(cybersnapper-gui-tests PRIVATE cybersnapper_gui Nuski::agent)
  add_test(NAME cybersnapper-gui-tests COMMAND cybersnapper-gui-tests)
endif()

add_executable(cybersnapper-doc-fixture DocFixture.cpp)
target_link_libraries(cybersnapper-doc-fixture PRIVATE cybersnapper_core Nuski::gfx ${CYBERSNAPPER_SQLITE_TARGET})

add_test(NAME cybersnapper-cli-version COMMAND $<TARGET_FILE:cybersnapper_cli> --version)
set_tests_properties(cybersnapper-cli-version PROPERTIES
  PASS_REGULAR_EXPRESSION "cybersnapper-cli ${PROJECT_VERSION}"
  TIMEOUT 15
)
