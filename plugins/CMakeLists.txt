# Plugin targets. Each one is a shared module the application loads at run time; none of them links
# the application itself, only the SDK headers (and, for the DSP-backed ones, nadir_dsp).

# nadir_add_plugin(<target> SOURCES... [WITH_DSP])
#   MODULE on purpose: a plugin is loaded, never linked against.
function(nadir_add_plugin target)
    cmake_parse_arguments(PARSE "WITH_DSP" "" "SOURCES" ${ARGN})
    add_library(${target} MODULE ${PARSE_SOURCES})
    target_link_libraries(${target} PRIVATE nadir_sdk Qt6::Core Qt6::Gui Qt6::Widgets)
    if(PARSE_WITH_DSP)
        target_link_libraries(${target} PRIVATE nadir_dsp)
    endif()
    set_target_properties(${target} PROPERTIES
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${NADIRSTATION_PLUGIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${NADIRSTATION_PLUGIN_DIR}")
endfunction()

add_subdirectory(sdr)
add_subdirectory(dsp)
add_subdirectory(pipelines)
add_subdirectory(outputs)
