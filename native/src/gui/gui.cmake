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

set(CYBERSNAPPER_GUI_LIB_SOURCES
  src/gui/Theme.cpp
  src/gui/AgentClient.cpp
  src/gui/AppState.cpp
  src/gui/AppWindow.cpp
  src/gui/widgets/ImageCanvas.cpp
  src/gui/widgets/OverlayCanvas.cpp
  src/gui/views/DashboardView.cpp
  src/gui/views/CaptureView.cpp
  src/gui/views/ReviewView.cpp
  src/gui/views/HistoryView.cpp
  src/gui/views/TargetsView.cpp
  src/gui/views/SchedulesView.cpp
  src/gui/views/SettingsView.cpp
  src/gui/views/HelpView.cpp
  src/gui/dialogs/ContentBlockingDialog.cpp
  src/gui/dialogs/ProfileManagerDialog.cpp
  src/gui/dialogs/ScheduleEditorDialog.cpp
  src/gui/dialogs/AuxDialogs.cpp
  "${CYBERSNAPPER_LOGO_HEADER}"
)

add_library(cybersnapper_gui STATIC ${CYBERSNAPPER_GUI_LIB_SOURCES})
target_include_directories(cybersnapper_gui
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)
target_link_libraries(cybersnapper_gui
  PUBLIC
    cybersnapper_core
    Nuski::ui
    Nuski::window
    Nuski::gpu
    Nuski::canvas
    Nuski::agent
)

add_executable(CyberSnapper src/gui/main.cpp)
if(WIN32)
  target_sources(CyberSnapper PRIVATE resources/cybersnapper.rc)
endif()
target_link_libraries(CyberSnapper PRIVATE cybersnapper_gui)

set(CYBERSNAPPER_MACOS_ICON "" CACHE FILEPATH "Generated CyberSnapper .icns file")
if(APPLE AND CYBERSNAPPER_MACOS_ICON)
  get_filename_component(CYBERSNAPPER_MACOS_ICON_NAME "${CYBERSNAPPER_MACOS_ICON}" NAME)
  set_source_files_properties("${CYBERSNAPPER_MACOS_ICON}" PROPERTIES
    MACOSX_PACKAGE_LOCATION "Resources")
  target_sources(CyberSnapper PRIVATE "${CYBERSNAPPER_MACOS_ICON}")
  set_target_properties(CyberSnapper PROPERTIES
    MACOSX_BUNDLE_ICON_FILE "${CYBERSNAPPER_MACOS_ICON_NAME}")
endif()

set_target_properties(CyberSnapper PROPERTIES
  WIN32_EXECUTABLE TRUE
  MACOSX_BUNDLE TRUE
  MACOSX_BUNDLE_GUI_IDENTIFIER net.cyberbrand.CyberSnapper
  MACOSX_BUNDLE_BUNDLE_NAME CyberSnapper
  MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
  MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
)
