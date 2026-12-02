# The default DSP module: every stage of a chain, in one DLL.
#
# A chain in JSON names these stages; a separate plugin can register the same id to replace one of
# them, which is how a new decoder is tried without rebuilding this module.
nadir_add_plugin(dsp_stages WITH_DSP SOURCES dsp_stages.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.h"
    "${PROJECT_SOURCE_DIR}/app/decoder/bcjr.h")
target_include_directories(dsp_stages PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(dsp_stages PRIVATE nadir_dsp)
