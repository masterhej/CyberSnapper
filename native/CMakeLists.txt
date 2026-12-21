set(CYBERSNAPPER_CORE_SOURCES
  src/core/JsonUtil.cpp
  src/core/TimeUtil.cpp
  src/core/PlatformUtil.cpp
  src/core/AppSettings.cpp
  src/core/SqliteDb.cpp
  src/core/IpPolicy.cpp
  src/core/HttpsClient.cpp
  src/core/AsyncProcess.cpp
  src/core/Models.cpp
  src/core/Paths.cpp
  src/core/ProjectStore.cpp
  src/core/ContentRulesets.cpp
  src/core/SubscriptionRefresher.cpp
  src/core/Rpc.cpp
  src/core/JobManager.cpp
  src/core/BrowserManager.cpp
  src/core/Scheduler.cpp
  src/core/RestServer.cpp
  src/core/AgentService.cpp
)

add_library(cybersnapper_core STATIC ${CYBERSNAPPER_CORE_SOURCES})
target_include_directories(cybersnapper_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(cybersnapper_core
  PUBLIC Nuski::core
  PRIVATE Nuski::desktop ${CYBERSNAPPER_SQLITE_TARGET} CURL::libcurl
)
target_compile_definitions(cybersnapper_core PUBLIC
  CYBERSNAPPER_VERSION="${PROJECT_VERSION}"
  CYBERSNAPPER_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
)
if(APPLE)
  target_link_libraries(cybersnapper_core PRIVATE "-framework CoreFoundation")
elseif(WIN32)
  target_compile_definitions(cybersnapper_core PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(cybersnapper_core PRIVATE ws2_32 advapi32 shell32 bcrypt)
endif()

find_path(CPP_HTTPLIB_INCLUDE_DIR httplib.h)
if(NOT CPP_HTTPLIB_INCLUDE_DIR)
  include(FetchContent)
  FetchContent_Declare(
    cpp_httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.52.0
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(cpp_httplib)
  target_link_libraries(cybersnapper_core PRIVATE httplib::httplib)
else()
  target_include_directories(cybersnapper_core PRIVATE ${CPP_HTTPLIB_INCLUDE_DIR})
endif()

set(CYBERSNAPPER_LOGO_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/gui/LogoAsset.h")
add_custom_command(
  OUTPUT "${CYBERSNAPPER_LOGO_HEADER}"
  COMMAND ${CMAKE_COMMAND}
    "-DINPUT_FILE=${CMAKE_SOURCE_DIR}/assets/cybersnapper-512.png"
    "-DOUTPUT_FILE=${CYBERSNAPPER_LOGO_HEADER}"
    "-DSYMBOL_NAME=kLogoPng"
    -P "${CMAKE_SOURCE_DIR}/scripts/embed-binary-header.cmake"
  DEPENDS
    "${CMAKE_SOURCE_DIR}/assets/cybersnapper-512.png"
    "${CMAKE_SOURCE_DIR}/scripts/embed-binary-header.cmake"
  COMMENT "Generating embedded CyberSnapper logo header"
  VERBATIM
)
add_custom_target(cybersnapper_logo DEPENDS "${CYBERSNAPPER_LOGO_HEADER}")

set(CYBERSNAPPER_AGENT_SOURCES
  src/agent/main.cpp
  src/agent/PlatformTray.cpp
)
if(APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/agent/PlatformTrayMac.mm")
  list(APPEND CYBERSNAPPER_AGENT_SOURCES src/agent/PlatformTrayMac.mm)
endif()

add_executable(cybersnapper-agent ${CYBERSNAPPER_AGENT_SOURCES})
add_dependencies(cybersnapper-agent cybersnapper_logo)
target_include_directories(cybersnapper-agent PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(cybersnapper-agent PRIVATE cybersnapper_core Nuski::desktop Nuski::gfx)
if(WIN32)
  target_link_libraries(cybersnapper-agent PRIVATE user32 shell32 gdi32)
elseif(APPLE)
  target_link_libraries(cybersnapper-agent PRIVATE "-framework Cocoa")
endif()

add_executable(cybersnapper_cli src/cli/main.cpp)
target_link_libraries(cybersnapper_cli PRIVATE cybersnapper_core)
set_target_properties(cybersnapper_cli PROPERTIES OUTPUT_NAME cybersnapper-cli)

if(CYBERSNAPPER_BUILD_GUI)
  include(src/gui/gui.cmake)
endif()

if(APPLE)
  if(CYBERSNAPPER_BUILD_GUI)
    install(TARGETS CyberSnapper BUNDLE DESTINATION .)
  endif()
  install(TARGETS cybersnapper-agent cybersnapper_cli
    RUNTIME DESTINATION CyberSnapper.app/Contents/MacOS)
  set(CYBERSNAPPER_RUNTIME_DESTINATION CyberSnapper.app/Contents/Resources)
  set(CYBERSNAPPER_NODE_DESTINATION CyberSnapper.app/Contents/Resources/runtime)
else()
  set(_cybersnapper_install_targets cybersnapper-agent cybersnapper_cli)
  if(CYBERSNAPPER_BUILD_GUI)
    list(PREPEND _cybersnapper_install_targets CyberSnapper)
  endif()
  install(TARGETS ${_cybersnapper_install_targets} RUNTIME DESTINATION bin)
  if(WIN32)
    set(CYBERSNAPPER_RUNTIME_DESTINATION bin)
    set(CYBERSNAPPER_NODE_DESTINATION bin/runtime)
  else()
    set(CYBERSNAPPER_RUNTIME_DESTINATION share/cybersnapper)
    set(CYBERSNAPPER_NODE_DESTINATION lib/cybersnapper/runtime)
    install(FILES packaging/net.cyberbrand.CyberSnapper.desktop
      DESTINATION share/applications)
    # The AppImage catalog worker recognizes the legacy appdata.xml filename.
    install(FILES packaging/net.cyberbrand.CyberSnapper.metainfo.xml
      DESTINATION share/metainfo
      RENAME net.cyberbrand.CyberSnapper.appdata.xml)
    install(FILES ${CMAKE_SOURCE_DIR}/assets/cybersnapper-512.png
      DESTINATION share/pixmaps
      RENAME net.cyberbrand.CyberSnapper.png)
  endif()
endif()

install(DIRECTORY ${CMAKE_SOURCE_DIR}/worker/dist/
  DESTINATION ${CYBERSNAPPER_RUNTIME_DESTINATION}/worker OPTIONAL)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/node_modules/
  DESTINATION ${CYBERSNAPPER_RUNTIME_DESTINATION}/worker/node_modules OPTIONAL
  PATTERN ".cache" EXCLUDE)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/.playwright-browsers/
  DESTINATION ${CYBERSNAPPER_RUNTIME_DESTINATION}/browsers OPTIONAL
  USE_SOURCE_PERMISSIONS)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/.runtime/
  DESTINATION ${CYBERSNAPPER_NODE_DESTINATION} OPTIONAL USE_SOURCE_PERMISSIONS)
install(FILES ${CMAKE_SOURCE_DIR}/README.md ${CMAKE_SOURCE_DIR}/LICENSE DESTINATION .)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/LICENSES/ DESTINATION LICENSES OPTIONAL)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/docs/ DESTINATION docs)
