# Signal processing and coding steps, addressed by name.
#
# The demods need the DSP library; the FEC plugin compiles the decoder source that holds the
# Viterbi and BCJR implementations, so an algorithm can be replaced without rebuilding the
# application -- drop in another plugin with the same id and it wins (registry: last one wins).

nadir_add_plugin(alg_demod WITH_DSP SOURCES alg_demod.cpp)

nadir_add_plugin(alg_fec SOURCES alg_fec.cpp
    "${PROJECT_SOURCE_DIR}/src/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/src/gk2adecoder.h"
    "${PROJECT_SOURCE_DIR}/src/bcjr.h")
target_include_directories(alg_fec PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(alg_fec PRIVATE nadir_dsp)
