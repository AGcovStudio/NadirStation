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

# The stages that turn bits into packets, and the decimator that makes a sample rate fit: where a
# chain stops being a signal. The properties are the ones a chain relies on -- a partial byte is
# carried, frames are cut from the marker wherever it falls, a frame that fails its CRC does not go
# on -- rather than a golden output.
add_executable(framing framing.cpp)
target_link_libraries(framing PRIVATE nadir_core)
add_dependencies(framing dsp_stages)
add_test(NAME dsp.framing COMMAND framing)
set_tests_properties(dsp.framing PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "dsp")

# The receive panel is built from the plugins' own declarations. This is the check that a new SDR
# needs no host change: the list order, the rows and the values all have to follow the registry.
add_executable(receiver_panel receiver_panel.cpp
    "${PROJECT_SOURCE_DIR}/app/ui/receiveroptions.cpp")
target_include_directories(receiver_panel PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(receiver_panel PRIVATE nadir_core Qt6::Widgets)
add_dependencies(receiver_panel sdr_pluto sdr_rtlsdr sdr_hackrf sdr_satdump sdr_file)
add_test(NAME ui.receiver_panel COMMAND receiver_panel)
set_tests_properties(ui.receiver_panel PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "ui")

# The stages that turn a signal into bits, one at a time: what each of them exists to do, checked on
# a signal the test builds. A stage that is declared but does not work is caught here rather than in
# a chain three stages later.
add_executable(stages stages.cpp)
target_link_libraries(stages PRIVATE nadir_core)
add_dependencies(stages dsp_stages)
add_test(NAME dsp.individual_stages COMMAND stages)
set_tests_properties(dsp.individual_stages PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "dsp")

# The output stages and every chain in pipelines/. The plugins are built into the same folder, so a
# stage that fails to register is caught here rather than by an operator.
add_executable(outputs outputs.cpp)
target_link_libraries(outputs PRIVATE nadir_core Qt6::Gui)
add_dependencies(outputs dsp_stages out_files out_iq out_xrit nadir_pipelines)
add_test(NAME outputs.stages_and_chains COMMAND outputs)
set_tests_properties(outputs.stages_and_chains PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    LABELS "outputs;i18n")

# The language files as the source of truth: every tr_()/NADIR_TEXT() literal has an entry, and
# every language file covers it. A new button with no translation fails here rather than being
# noticed by an operator reading a half-Chinese page.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME i18n.coverage
        COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/tools/extract_strings.py" --check)
    set_tests_properties(i18n.coverage PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        LABELS "i18n")
endif()
