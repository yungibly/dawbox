# The engine is tested from the outside, through a real plugin. Probe is a VST3
# that writes what its host tells it into its output (see probe/Probe.cpp), and
# the tests render scenarios through it and check the audio sample by sample.

# Probe is built twice with the same name and plugin ID, the way two builds of
# one plugin from two branches would be, to test loading both side by side.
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

add_executable(dawbox_tests EngineTests.cpp)
target_link_libraries(dawbox_tests PRIVATE dawbox_engine)
add_dependencies(dawbox_tests ProbeA_VST3 ProbeB_VST3)

target_compile_definitions(dawbox_tests PRIVATE
    DAWBOX_PROBE_A="$<TARGET_BUNDLE_DIR:ProbeA_VST3>"
    DAWBOX_PROBE_B="$<TARGET_BUNDLE_DIR:ProbeB_VST3>")

add_test(NAME engine COMMAND dawbox_tests)
