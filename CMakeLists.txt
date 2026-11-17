cmake_minimum_required(VERSION 3.25)

# Must be set before project(). Matches the plugins this host exists to test.
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS version")

project(dawbox VERSION 0.1.0 LANGUAGES C CXX)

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

#===============================================================================
# The engine: everything that plays a scenario. A static library so the command
# line tool, the tests and (later) the window all run exactly the same code, and
# JUCE is compiled once for all of them.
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
    NEEDS_WEB_BROWSER TRUE
    NEEDS_CURL FALSE)

# The page is three small files, embedded as they are: no bundler, no build step.
juce_add_binary_data(dawbox_ui
    HEADER_NAME "UiData.h"
    NAMESPACE UiData
    SOURCES
        src/app/ui/index.html
        src/app/ui/style.css
        src/app/ui/app.js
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
        juce::juce_audio_utils
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

#===============================================================================
# Tests
#===============================================================================
include(CTest)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
