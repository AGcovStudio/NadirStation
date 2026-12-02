# Tests.
#
# The probes under tools/ stay where they are: they are diagnostic programs an operator runs with a
# recording, not automated tests. What is registered here is what can be decided without a file, a
# device or a dish.

add_executable(plugin_smoke plugin_smoke.cpp)
target_link_libraries(plugin_smoke PRIVATE nadir_core)
add_dependencies(plugin_smoke sdr_pluto sdr_rtlsdr sdr_hackrf sdr_satdump sdr_file dsp_stages)

add_test(NAME plugins.load_and_instantiate COMMAND plugin_smoke)
# The plugins live beside the executable, which is where plugin_smoke looks for them.
set_tests_properties(plugins.load_and_instantiate PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "plugins")

# The Viterbi decoder carries its own round trip: encode a known message, decode it, compare. It
# needs no recording, so a broken decoder cannot be mistaken for a broken signal.
if(TARGET NadirStation_GK2ATest)
    add_test(NAME fec.viterbi_roundtrip COMMAND NadirStation_GK2ATest)
    set_tests_properties(fec.viterbi_roundtrip PROPERTIES LABELS "fec")
endif()

# The JSON chain: built from the stages the DSP module registers, run over a signal this test makes.
add_executable(stage_chain stage_chain.cpp)
target_link_libraries(stage_chain PRIVATE nadir_core)
add_dependencies(stage_chain dsp_stages nadir_pipelines)
add_test(NAME dsp.json_chain_bpsk COMMAND stage_chain)
set_tests_properties(dsp.json_chain_bpsk PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "dsp")
