# The default DSP module: every stage of a chain, in one DLL.
#
# The stages are grouped by what they do -- filters, timing, carrier, mapping, FEC, the composite
# demodulators -- one file per group, and DspPlugin.cpp only concatenates their registration tables.
# A chain in JSON names these stages; a separate plugin can register the same id to replace one of
# them, which is how a new decoder is tried without rebuilding this module.
set(NADIR_DSP_STAGES
    DspPlugin.cpp
    StageCommon.h
    StageRegistry.h
    stages/Carrier.cpp
    stages/Demod.cpp
    stages/Fec.cpp
    stages/Framing.cpp
    stages/Filters.cpp
    stages/Mapping.cpp
    stages/Timing.cpp)

nadir_add_plugin(dsp_stages WITH_DSP SOURCES ${NADIR_DSP_STAGES}
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.h"
    "${PROJECT_SOURCE_DIR}/app/decoder/bcjr.h")
target_include_directories(dsp_stages PRIVATE ${NADIR_APP_INCLUDE_DIRS} "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dsp_stages PRIVATE nadir_dsp)
