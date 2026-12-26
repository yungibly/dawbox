# The engine is tested from the outside, through a real plugin. Probe is a VST3
# that writes what its host tells it into its output (see probe/Probe.cpp), and
# the tests render scenarios through it and check the audio sample by sample.

# Probe is built three times with the same name and plugin ID, the way builds
# of one plugin from different branches would be, to test loading them side by
# side. They differ in their sidechain input: stereo, none, and mono. ProbeSynth
# is a plugin of its own from the same source: an instrument.
# Only Probe.cpp and the VST3 wrappers differ between probes. Compile the
# large, identical JUCE modules once, with the same visibility as a plugin.
add_library(probe_juce STATIC)
set_target_properties(probe_juce PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_link_libraries(probe_juce PRIVATE juce::juce_audio_processors juce::juce_recommended_config_flags)
target_compile_definitions(probe_juce
    PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 DONT_SET_USING_JUCE_NAMESPACE=1
    INTERFACE $<TARGET_PROPERTY:probe_juce,COMPILE_DEFINITIONS>)
target_include_directories(probe_juce INTERFACE $<TARGET_PROPERTY:probe_juce,INCLUDE_DIRECTORIES>)

function(dawbox_add_probe target build_number name code is_instrument)
    string(TOLOWER "${name}" bundle_name)

    juce_add_plugin(${target}
        PRODUCT_NAME "${name}"
        COMPANY_NAME "dawbox"
        BUNDLE_ID "dev.dawbox.${bundle_name}"
        PLUGIN_MANUFACTURER_CODE Dwbx
        PLUGIN_CODE ${code}
        FORMATS VST3
        IS_SYNTH ${is_instrument}
        NEEDS_MIDI_INPUT ${is_instrument}
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE)

    # JUCE's default shared-code dependency pulls juce_audio_processors
    # sources into every plugin. Substitute our common archive. The VST3
    # target still builds its own format wrapper and manifest.
    get_target_property(deps ${target} LINK_LIBRARIES)
    list(REMOVE_ITEM deps juce::juce_audio_plugin_client)
    set_property(TARGET ${target} PROPERTY LINK_LIBRARIES "${deps}")
    target_sources(${target} PRIVATE probe/Probe.cpp)

    target_compile_definitions(${target} PUBLIC
        PROBE_BUILD=${build_number})

    target_link_libraries(${target}
        PRIVATE
            probe_juce
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endfunction()

dawbox_add_probe(ProbeA 1 Probe Prob FALSE)
dawbox_add_probe(ProbeB 2 Probe Prob FALSE)
dawbox_add_probe(ProbeC 3 Probe Prob FALSE)
dawbox_add_probe(ProbeSynth 4 ProbeSynth Prbs TRUE)

add_executable(dawbox_tests EngineTests.cpp)
target_link_libraries(dawbox_tests PRIVATE dawbox_engine)
add_dependencies(dawbox_tests ProbeA_VST3 ProbeB_VST3 ProbeC_VST3 ProbeSynth_VST3)

# Reuse the exact same bundle locations for C++ and CLI integration tests.
function(probe_path out target)
    if(APPLE)
        set(${out} "$<TARGET_BUNDLE_DIR:${target}_VST3>" PARENT_SCOPE)
    else()
        set(${out} "$<GENEX_EVAL:$<TARGET_PROPERTY:${target}_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>" PARENT_SCOPE)
    endif()
endfunction()

probe_path(probe_a ProbeA)
probe_path(probe_b ProbeB)
probe_path(probe_c ProbeC)
probe_path(synth ProbeSynth)

target_compile_definitions(dawbox_tests PRIVATE
    DAWBOX_PROBE_A="${probe_a}"
    DAWBOX_PROBE_B="${probe_b}"
    DAWBOX_PROBE_C="${probe_c}"
    DAWBOX_PROBE_SYNTH="${synth}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME engine COMMAND dawbox_tests)
add_test(NAME cli COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/cli.py"
         "$<TARGET_FILE:dawbox>" "${probe_a}" "${synth}")
add_test(NAME library COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/library.py"
         "$<TARGET_FILE:dawbox>" "${probe_a}" "${probe_b}" "${synth}")

# The native self-tests never start the audio device. They require a real
# window server or xvfb-run on Linux, so they're opt-in for headless builds.
option(DAWBOX_TEST_WINDOW "Exercise the native web view, reload and editors" OFF)
if(DAWBOX_TEST_WINDOW)
    add_test(NAME window COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/window.py"
             "$<TARGET_FILE:dawbox>" "${probe_a}" "${synth}")
    set_tests_properties(window PROPERTIES TIMEOUT 150)
endif()
