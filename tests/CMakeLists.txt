# The engine is tested from the outside, through a real plugin. Probe is a VST3
# that writes what its host tells it into its output (see probe/Probe.cpp), and
# the tests render scenarios through it and check the audio sample by sample.

# Probe is built three times with the same name and plugin ID, the way builds
# of one plugin from different branches would be, to test loading them side by
# side. They differ in their sidechain input: stereo, none, and mono.
function(dawbox_add_probe target build_number)
    juce_add_plugin(${target}
        PRODUCT_NAME "Probe"
        COMPANY_NAME "dawbox"
        BUNDLE_ID "dev.dawbox.probe"
        PLUGIN_MANUFACTURER_CODE Dwbx
        PLUGIN_CODE Prob
        FORMATS VST3
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE)

    target_sources(${target} PRIVATE probe/Probe.cpp)

    target_compile_definitions(${target} PUBLIC
        PROBE_BUILD=${build_number}
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        DONT_SET_USING_JUCE_NAMESPACE=1)

    target_link_libraries(${target}
        PRIVATE
            juce::juce_audio_processors
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endfunction()

dawbox_add_probe(ProbeA 1)
dawbox_add_probe(ProbeB 2)
dawbox_add_probe(ProbeC 3)

add_executable(dawbox_tests EngineTests.cpp)
target_link_libraries(dawbox_tests PRIVATE dawbox_engine)
add_dependencies(dawbox_tests ProbeA_VST3 ProbeB_VST3 ProbeC_VST3)

if(APPLE)
    target_compile_definitions(dawbox_tests PRIVATE
        DAWBOX_PROBE_A="$<TARGET_BUNDLE_DIR:ProbeA_VST3>"
        DAWBOX_PROBE_B="$<TARGET_BUNDLE_DIR:ProbeB_VST3>"
        DAWBOX_PROBE_C="$<TARGET_BUNDLE_DIR:ProbeC_VST3>")
else()
    # Off the Mac a .vst3 is a plain folder that CMake does not know as a
    # bundle, so JUCE is asked where it put it.
    target_compile_definitions(dawbox_tests PRIVATE
        DAWBOX_PROBE_A="$<GENEX_EVAL:$<TARGET_PROPERTY:ProbeA_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>"
        DAWBOX_PROBE_B="$<GENEX_EVAL:$<TARGET_PROPERTY:ProbeB_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>"
        DAWBOX_PROBE_C="$<GENEX_EVAL:$<TARGET_PROPERTY:ProbeC_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>")
endif()

add_test(NAME engine COMMAND dawbox_tests)
