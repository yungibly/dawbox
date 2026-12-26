cmake_minimum_required(VERSION 3.25)

# Must be set before project(). Matches the plugins this host exists to test.
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS version")

# On Linux, build with clang unless told otherwise: it is what the Mac builds
# with, so warnings and behaviour match as closely as they can.
if(CMAKE_HOST_UNIX AND NOT CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    set(CMAKE_C_COMPILER clang)
    set(CMAKE_CXX_COMPILER clang++)
endif()

project(dawbox VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The dawbox executable lands at build/<preset>/dawbox, where other repos'
# scripts can find it without knowing how this one is laid out.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

#===============================================================================
# Third-party code: a pinned git submodule, never fetched at configure time.
#===============================================================================
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/external/JUCE/CMakeLists.txt")
    message(FATAL_ERROR "external/JUCE is missing. Run: git submodule update --init --depth 1")
endif()

add_subdirectory(external/JUCE EXCLUDE_FROM_ALL)
include(cmake/PrivateWebView.cmake)

#===============================================================================
# The engine: everything that plays a scenario. A static library so the command
# line tool and the tests run exactly the same code, and JUCE is compiled once
# for both.
#===============================================================================
set(DAWBOX_ENGINE_SOURCES
    src/engine/AudioFile.cpp
    src/engine/Controller.cpp
    src/engine/Engine.cpp
    src/engine/PluginFolder.cpp
    src/engine/PluginLoader.cpp
    src/engine/Scenario.cpp
    src/engine/Session.cpp)

add_library(dawbox_engine STATIC ${DAWBOX_ENGINE_SOURCES})

target_include_directories(dawbox_engine PUBLIC "${CMAKE_SOURCE_DIR}/src")

# JUCE's modules are linked PRIVATE so their sources are compiled into this
# library and nowhere else. Whatever links the engine still needs JUCE's headers
# and settings, which the two INTERFACE lines below pass on.
target_link_libraries(dawbox_engine
    PRIVATE
        juce::juce_audio_formats
        juce::juce_audio_processors_headless
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

target_compile_definitions(dawbox_engine
    PUBLIC
        JUCE_STANDALONE_APPLICATION=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        # VST3 only. An Audio Unit can't be loaded from a chosen file: macOS
        # hands back whichever copy is registered system-wide, which defeats
        # the point of a private plugin folder.
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_AU=0
        DONT_SET_USING_JUCE_NAMESPACE=1
    INTERFACE
        $<TARGET_PROPERTY:dawbox_engine,COMPILE_DEFINITIONS>)

target_include_directories(dawbox_engine
    INTERFACE
        $<TARGET_PROPERTY:dawbox_engine,INCLUDE_DIRECTORIES>)

#===============================================================================
# The command line tool
#===============================================================================
add_executable(dawbox src/cli/Main.cpp)
target_link_libraries(dawbox PRIVATE dawbox_engine)
target_compile_definitions(dawbox PRIVATE DAWBOX_VERSION="${PROJECT_VERSION}")

#===============================================================================
# The window
#
# The app needs JUCE with its GUI parts: a web view for the page, and plugin
# hosting that can open a plugin's editor. Those can't be mixed with the
# engine library above, which is JUCE without them, so the app compiles the
# engine's sources itself, against its own JUCE. The code is the same.
#===============================================================================
juce_add_gui_app(dawbox_app
    PRODUCT_NAME "dawbox"
    COMPANY_NAME "dawbox"
    BUNDLE_ID "dev.dawbox.app"
    # The whole path: with a relative one JUCE only warns, and there is no icon.
    ICON_COMPOSER_BUNDLE "${CMAKE_SOURCE_DIR}/src/app/icon/AppIcon.icon"
    NEEDS_WEB_BROWSER TRUE
    NEEDS_CURL FALSE)

# The built app goes in a folder Spotlight skips (any folder whose name ends in
# .noindex), so searching for dawbox finds the installed app and not the build
# copies as well.
set_target_properties(dawbox_app PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/app.noindex")

# The icon is put in the app when the app is linked, so a changed icon has to
# link it again.
file(GLOB_RECURSE DAWBOX_ICON_FILES "${CMAKE_SOURCE_DIR}/src/app/icon/AppIcon.icon/*")
set_property(TARGET dawbox_app APPEND PROPERTY LINK_DEPENDS ${DAWBOX_ICON_FILES})

# The page is a few small files, embedded as they are: no bundler, no build step.
juce_add_binary_data(dawbox_ui
    HEADER_NAME "UiData.h"
    NAMESPACE UiData
    SOURCES
        src/app/ui/index.html
        src/app/ui/style.css
        src/app/ui/app.js
        src/app/ui/notes.js
        src/app/ui/mock.js)

target_sources(dawbox_app PRIVATE src/app/Main.cpp ${DAWBOX_ENGINE_SOURCES})
target_include_directories(dawbox_app PRIVATE "${CMAKE_SOURCE_DIR}/src")

target_compile_definitions(dawbox_app PRIVATE
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_AU=0
    DONT_SET_USING_JUCE_NAMESPACE=1
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:dawbox_app,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:dawbox_app,JUCE_VERSION>")

target_link_libraries(dawbox_app
    PRIVATE
        dawbox_ui
        juce::juce_audio_formats
        juce::juce_audio_devices
        juce::juce_audio_processors
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# `cmake --build --preset release --target install-app` puts the app in
# /Applications, where the user opens it from like any other. The copy is made
# beside the old one and swapped in, so a dawbox that is running carries on as
# it was until it is next opened. Release only: the debug build is not one to
# listen with.
#
# The build signs only the program inside the app. The installed copy is
# signed again as a whole app (still for this Mac only), which is what macOS
# expects of something in /Applications.
#
# The copy is dated now. ditto keeps the date of the app's folder, which is from
# when the build folder was first made, however often it is built since. To macOS
# that can be the app it knew already, and it goes on showing that one's icon.
#
# Mac only: /Applications, ditto and codesign are all the Mac's.
if(APPLE AND CMAKE_BUILD_TYPE STREQUAL "Release")
    set(DAWBOX_INSTALLED_APP "/Applications/dawbox.app")
    set(DAWBOX_INSTALLING_APP "/Applications/.dawbox-installing.app")

    add_custom_target(install-app
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${DAWBOX_INSTALLING_APP}"
        COMMAND ditto "$<TARGET_BUNDLE_DIR:dawbox_app>" "${DAWBOX_INSTALLING_APP}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${DAWBOX_INSTALLING_APP}/Contents/Helpers"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:dawbox>" "${DAWBOX_INSTALLING_APP}/Contents/Helpers/dawbox"
        COMMAND codesign --force --sign - "${DAWBOX_INSTALLING_APP}/Contents/Helpers/dawbox"
        COMMAND codesign --force --sign - "${DAWBOX_INSTALLING_APP}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${DAWBOX_INSTALLING_APP}"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${DAWBOX_INSTALLED_APP}"
        COMMAND "${CMAKE_COMMAND}" -E rename "${DAWBOX_INSTALLING_APP}" "${DAWBOX_INSTALLED_APP}"
        COMMENT "Putting dawbox.app in /Applications"
        VERBATIM)

    add_dependencies(install-app dawbox_app dawbox)
endif()

#===============================================================================
# Tests
#===============================================================================
include(CTest)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
