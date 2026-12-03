# One module per downlink. A plugin that a build has not ported yet simply does not exist, and the
# application falls back to the chain still compiled into the decoder.

nadir_add_plugin(pipe_ggak SOURCES pipe_ggak.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/ggak.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/ggak.h")
target_include_directories(pipe_ggak PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_ggak PRIVATE nadir_dsp nadir_core)

# FY-4B HRIT-II and FY-4C HRIT: one module, two engines (fy4hrit.cpp, fy4bhrit.cpp).
nadir_add_plugin(pipe_fy4 SOURCES pipe_fy4.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/fy4hrit.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/fy4hrit.h"
    "${PROJECT_SOURCE_DIR}/app/payload/fy4hrit_ldpc34.inc"
    "${PROJECT_SOURCE_DIR}/app/payload/fy4bhrit.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/fy4bhrit.h"
    "${PROJECT_SOURCE_DIR}/app/payload/dvbs2.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/dvbs2_ldpc89.inc")
target_include_directories(pipe_fy4 PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_fy4 PRIVATE nadir_core)

# GOES GVAR: the engine carries its decoder and image assembler in headers (gvardecoder.h,
# gvarimage.h), so only the engine source is compiled here.
nadir_add_plugin(pipe_gvar SOURCES pipe_gvar.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/gvarengine.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gvarengine.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gvardecoder.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gvardoc.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gvarimage.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gvar_fc_lut.inc")
target_include_directories(pipe_gvar PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_gvar PRIVATE nadir_dsp nadir_core)

# GOES Sensor Data: the imager reuses the shared map projection.
nadir_add_plugin(pipe_goes_sd SOURCES pipe_goes_sd.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/goessd.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/goessd.h"
    "${PROJECT_SOURCE_DIR}/app/products/geomap.cpp"
    "${PROJECT_SOURCE_DIR}/app/products/geomap.h"
    "${PROJECT_SOURCE_DIR}/app/support/passpredict.cpp"
    "${PROJECT_SOURCE_DIR}/app/support/passpredict.h")
target_include_directories(pipe_goes_sd PRIVATE ${NADIR_APP_INCLUDE_DIRS})
# The imager's geolocation tracks the spacecraft, so it needs the same SGP4 code as the Passes page.
target_link_libraries(pipe_goes_sd PRIVATE nadirstation_sgp4 nadir_dsp nadir_core)

# GK-2A HRIT: the demodulator/link decoder and the xRIT image chain, plus the link sources it
# needs (Viterbi, RS, CADU framing, DES for the encrypted LRIT keys).
nadir_add_plugin(pipe_gk2a_hrit SOURCES pipe_gk2a_hrit.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adatalink.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/des.cpp")
target_include_directories(pipe_gk2a_hrit PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_gk2a_hrit PRIVATE nadir_hrit nadir_dsp nadir_core)

# ELEKTRO-L LRIT and HRIT share the GK-2A link layer and the EUMETSAT wavelet/JPEG image layer.
nadir_add_plugin(pipe_elektro SOURCES pipe_elektro.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adatalink.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/des.cpp")
target_include_directories(pipe_elektro PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_elektro PRIVATE nadir_elektro nadir_dsp nadir_core)

# METEOR-M LRPT: the receiver carries its own Viterbi hypotheses; the VCID demux is the polar one.
nadir_add_plugin(pipe_meteor_lrpt SOURCES pipe_meteor_lrpt.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/meteorlrpt.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/meteorlrpt.h"
    "${PROJECT_SOURCE_DIR}/app/payload/polarhrpt.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/polarhrpt.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.h")
target_include_directories(pipe_meteor_lrpt PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_meteor_lrpt PRIVATE nadir_dsp nadir_core)

# Polar passes: MetOp AHRPT and METEOR HRPT share the imager and the instrument readers, and the
# pass manifest uses the same SGP4 tracker as the Passes page.
nadir_add_plugin(pipe_polar SOURCES pipe_polar.cpp
    "${PROJECT_SOURCE_DIR}/app/payload/polarhrpt.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/polarhrpt.h"
    "${PROJECT_SOURCE_DIR}/app/payload/polarinstruments.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/polarinstruments.h"
    "${PROJECT_SOURCE_DIR}/app/products/metopmaps.cpp"
    "${PROJECT_SOURCE_DIR}/app/products/ascatl2.cpp"
    "${PROJECT_SOURCE_DIR}/app/products/geomap.cpp"
    "${PROJECT_SOURCE_DIR}/app/support/passpredict.cpp"
    "${PROJECT_SOURCE_DIR}/app/support/passpredict.h"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adecoder.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/gk2adatalink.cpp"
    "${PROJECT_SOURCE_DIR}/app/payload/des.cpp")
target_include_directories(pipe_polar PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(pipe_polar PRIVATE nadir_hrit nadirstation_sgp4 nadir_dsp nadir_core)
