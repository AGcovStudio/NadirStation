cmake_minimum_required(VERSION 3.21)
project(NadirStation VERSION 2.2.0 LANGUAGES C CXX)

if(UNIX AND NOT APPLE)
    include(GNUInstallDirs)

    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()

# MinGW Makefiles are single-configuration generators; `cmake --build --config
# Release` does not change their compile flags. Default an unset build type to
# Release so a normal Windows build does not run the per-sample DSP unoptimized.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Where the program expects its data beside it: plugins/, lang/, pipelines/, resources/. On Linux
# that is bin/ (the executable's own folder); on Windows the executable sits at the build root, so
# the folders go there. One variable, so the two layouts cannot drift apart.
if(WIN32)
    set(NADIR_RUNTIME_DIR "${CMAKE_BINARY_DIR}")
else()
    set(NADIR_RUNTIME_DIR "${CMAKE_BINARY_DIR}/bin")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NADIRSTATION_BUILD_PLUTO "Build with libiio/PlutoSDR support" ON)
set(NADIRSTATION_DEFAULT_PLUTO_IP "192.168.2.1" CACHE STRING "Default PlutoSDR network address")
include(CTest)

# The bundled OpenJPEG sets a legacy LIBRARY_OUTPUT_PATH cache entry. Keep archives
# in this build tree even if that entry points at /bin.
if(NOT DEFINED CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)
qt_standard_project_setup()

# ---- Plugin architecture -------------------------------------------------------
# sdk: the headers a plugin builds against. Nothing here links Qt beyond Core/Gui/Widgets.
add_library(nadir_sdk INTERFACE)
target_include_directories(nadir_sdk INTERFACE "${PROJECT_SOURCE_DIR}/sdk/include")

# Where every plugin lands, next to the executable's plugins/ folder.
set(NADIRSTATION_PLUGIN_DIR "${NADIR_RUNTIME_DIR}/plugins" CACHE PATH "Plugin output directory")


# libiio is only needed by the PlutoSDR input, which is a plugin now. Called for the plugin and,
# for the live probe tool, for the executable as well.
function(nadir_enable_libiio target)
    if(NOT NADIRSTATION_BUILD_PLUTO)
        return()
    endif()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(PLUTO_IIO QUIET IMPORTED_TARGET libiio)
    endif()
    if(TARGET PkgConfig::PLUTO_IIO)
        target_link_libraries(${target} PRIVATE PkgConfig::PLUTO_IIO)
        target_compile_definitions(${target} PRIVATE NADIRSTATION_HAS_LIBIIO=1)
        return()
    endif()
    # Windows / manual installation route: cmake -DLIBIIO_ROOT=C:/path/to/libiio
    set(LIBIIO_ROOT "" CACHE PATH "Root of libiio installation")
    set(_LIBIIO_HINTS
        ${LIBIIO_ROOT}
        ${LIBIIO_ROOT}/include
        "$ENV{ProgramFiles}/libiio"
        "$ENV{ProgramFiles}/libiio-0.26.ga0eca0d2"
        "$ENV{ProgramFiles}/Analog Devices/libiio"
        C:/libiio
        C:/libiio/Windows-MinGW-W64)
    find_path(LIBIIO_INCLUDE_DIR iio.h HINTS ${_LIBIIO_HINTS} PATH_SUFFIXES include)
    find_library(LIBIIO_LIBRARY NAMES iio libiio HINTS ${_LIBIIO_HINTS} PATH_SUFFIXES lib lib64 Windows-MinGW-W64)
    if(LIBIIO_INCLUDE_DIR AND LIBIIO_LIBRARY)
        message(STATUS "libiio found for ${target}: include=${LIBIIO_INCLUDE_DIR}; library=${LIBIIO_LIBRARY}")
        target_include_directories(${target} PRIVATE ${LIBIIO_INCLUDE_DIR})
        target_link_libraries(${target} PRIVATE ${LIBIIO_LIBRARY})
        target_compile_definitions(${target} PRIVATE NADIRSTATION_HAS_LIBIIO=1)
    else()
        message(STATUS "libiio not found; ${target} builds without PlutoSDR support.")
    endif()
endfunction()

# The application's own sources, grouped by subsystem. The folders are also include paths, so a
# file says #include "gk2adecoder.h" and does not have to know which folder it lives in -- moving a
# file between subsystems does not rewrite every include that mentions it.
set(NADIR_APP_INCLUDE_DIRS
    "${PROJECT_SOURCE_DIR}/app"
    "${PROJECT_SOURCE_DIR}/app/ui"
    "${PROJECT_SOURCE_DIR}/app/decoder"
    "${PROJECT_SOURCE_DIR}/app/payload"
    "${PROJECT_SOURCE_DIR}/app/payload/svissr"
    "${PROJECT_SOURCE_DIR}/app/products"
    "${PROJECT_SOURCE_DIR}/app/support")

add_subdirectory(core)
add_subdirectory(plugins)

# The language files are data, not code: copied beside the executable so editing a JSON file is
# enough to change the wording (docs/LANGUAGES.md).
add_custom_target(nadir_lang ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/lang" "${NADIR_RUNTIME_DIR}/lang"
    COMMENT "Copying language files")

# One warning set for every target. Applying it only to NadirStation made
# "builds without warnings" a vacuous claim for the command-line tools, which is
# exactly where the binary header encoding lives.
if(MSVC)
    set(NADIRSTATION_WARNING_FLAGS /W4 /permissive-)
else()
    set(NADIRSTATION_WARNING_FLAGS -Wall -Wextra -Wpedantic)
endif()

set(SGP4_DIR "${PROJECT_SOURCE_DIR}/third_party/sgp4-source/libsgp4")
add_library(nadirstation_sgp4 STATIC
    ${SGP4_DIR}/CoordGeodetic.cpp ${SGP4_DIR}/CoordTopocentric.cpp
    ${SGP4_DIR}/DateTime.cpp ${SGP4_DIR}/DecayedException.cpp ${SGP4_DIR}/Eci.cpp
    ${SGP4_DIR}/Globals.cpp ${SGP4_DIR}/Observer.cpp ${SGP4_DIR}/OrbitalElements.cpp
    ${SGP4_DIR}/SatelliteException.cpp ${SGP4_DIR}/SGP4.cpp ${SGP4_DIR}/SolarPosition.cpp
    ${SGP4_DIR}/TimeSpan.cpp ${SGP4_DIR}/Tle.cpp ${SGP4_DIR}/TleException.cpp
    ${SGP4_DIR}/Util.cpp ${SGP4_DIR}/Vector.cpp)
target_include_directories(nadirstation_sgp4 PUBLIC ${SGP4_DIR})
# Linked into pipeline plugins as well as the executable; a shared module needs PIC.
set_target_properties(nadirstation_sgp4 PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Third-party code: left as-is, it does not build clean under -Wextra.

set(SOURCES
    app/main.cpp
    app/mainwindow.cpp
    app/mainwindow_shell.cpp
    app/mainwindow_live.cpp
    app/mainwindow_images.cpp
    app/mainwindow_add.cpp
    app/mainwindow_settings.cpp
    app/ui/fy4page.cpp app/ui/fy4page.h
    app/ui/receiveroptions.cpp app/ui/receiveroptions.h
    app/ui/spectrumwidget.cpp
    app/ui/constellationwidget.cpp
    app/ui/imageview.cpp
    app/ui/systemmonitorpage.cpp
    app/ui/decoderpage.cpp
    app/ui/telemetrypage.cpp
    app/ui/gvartelemetrywidget.cpp
    app/decoder/nadirstationdecoder.cpp
    app/payload/svissr/SvissrLink.cpp
    app/payload/svissr/SvissrReceiver.cpp
    app/products/calibration2.cpp
    app/decoder/nadirstationhost.cpp
    app/products/imageproducts.cpp
    app/products/PictureCycle.cpp
    app/products/Gk2aLritCycle.cpp
    app/payload/gk2alink.cpp
    app/products/mcircolour.cpp
    app/payload/lritadd.cpp
    app/payload/des.cpp
    app/payload/des.h
    app/products/gk2aproducts.cpp
    app/products/gk2aproducts.h
    app/products/orbit.cpp
    app/payload/gk2adecoder.cpp
    app/payload/gk2adatalink.cpp
    app/payload/ggak.cpp
    app/ui/ggakpage.cpp
    app/support/globecore.cpp
    app/ui/globeview.cpp
    app/support/passpredict.cpp
    app/ui/passpage.cpp
    app/support/swcore.cpp
    app/ui/spaceweatherpage.cpp
    app/support/nowcast.cpp
)

set(HEADERS
    app/mainwindow.h
    app/mainwindow_common.h
    app/ui/uikit.h
    app/ui/uitheme.h
    app/ui/snrtrend.h
    app/ui/loadingsplash.h
    app/ui/busyoverlay.h
    app/ui/spectrumwidget.h
    app/ui/constellationwidget.h
    app/ui/imageview.h
    app/ui/systemmonitorpage.h
    app/ui/decoderpage.h
    app/ui/telemetrypage.h
    app/ui/gvartelemetrywidget.h
    app/payload/gvardoc.h
    app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.h
    app/payload/svissr/SvissrReceiver.h
    app/products/Calibration2.h
    app/products/imageproducts.h
    app/products/PictureCycle.h
    app/products/Gk2aLritCycle.h
    app/payload/gk2alink.h
    app/products/mcircolour.h
    app/payload/lritadd.h
    app/products/orbit.h
    app/decoder/dsp.h
    app/payload/gk2adecoder.h
    app/payload/gk2adatalink.h
    app/payload/ggak.h
    app/ui/ggakpage.h
    app/decoder/iqrecorder.h
    app/support/globecore.h
    app/ui/globeview.h
    app/support/passpredict.h
    app/ui/passpage.h
    app/support/swcore.h
    app/ui/spaceweatherpage.h
    app/support/nowcast.h
)

add_executable(NadirStation ${SOURCES} ${HEADERS})
target_include_directories(NadirStation PRIVATE ${NADIR_APP_INCLUDE_DIRS})
# The JSON chains are data too: copied beside the executable so a new chain is a file, not a build.
add_custom_target(nadir_pipelines ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/pipelines" "${NADIR_RUNTIME_DIR}/pipelines"
    COMMENT "Copying JSON pipeline chains")
add_dependencies(NadirStation nadir_lang nadir_pipelines)

# Pass prediction on the command line (no Qt): the same code as the Passes page, for checking
# against Orbitron.  NadirStation_PassPredict <tle file> <lat> <lon> [alt_m] [days] [min_peak_deg]
add_executable(NadirStation_PassPredict tools/pass_predict.cpp app/support/passpredict.cpp app/support/passpredict.h)
target_include_directories(NadirStation_PassPredict PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_PassPredict PRIVATE nadirstation_sgp4)
# Application icon (resources/icon/nadirstation.ico) as the executable's IDI_ICON1 resource.
if(WIN32)
    enable_language(RC)
    target_sources(NadirStation PRIVATE resources/icon/nadirstation.rc)
endif()


# GK-2A LRIT demodulation and framing, with a self test for the Viterbi decoder so a failure can
# be attributed to the decoder or to the recording rather than guessed at.
add_executable(NadirStation_GK2ADemod tools/gk2a_demod.cpp app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    )
target_link_libraries(NadirStation_GK2ADemod PRIVATE nadir_dsp)
target_include_directories(NadirStation_GK2ADemod PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2ATest tools/gk2a_test.cpp app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_GK2ATest PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2ADiag tools/gk2a_diag.cpp app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_GK2ADiag PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2ATrace tools/gk2a_trace.cpp app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_GK2ATrace PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2AE2E tools/gk2a_e2e.cpp app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_GK2AE2E PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2ADatalink tools/gk2a_datalink_test.cpp app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_GK2ADatalink PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2AStream tools/gk2a_stream.cpp  app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h app/payload/des.cpp app/payload/des.h app/payload/lritadd.cpp app/payload/lritadd.h)
# Qt6::Gui is needed for QImage, which decodes the JPEG the payload carries.
target_link_libraries(NadirStation_GK2AStream PRIVATE Qt6::Core Qt6::Gui nadir_dsp)
target_compile_definitions(NadirStation_GK2AStream PRIVATE NADIRSTATION_QT_PLUGIN_DIR="/../../../plugins")
target_include_directories(NadirStation_GK2AStream PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2AMcir tools/gk2a_products_export.cpp
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h app/payload/gk2adatalink.h
)
target_include_directories(NadirStation_GK2AMcir PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_GK2AMcir PRIVATE Qt6::Core Qt6::Gui)
target_compile_definitions(NadirStation_GK2AMcir PRIVATE NADIRSTATION_QT_PLUGIN_DIR="/../../../plugins")
add_custom_command(TARGET NadirStation_GK2AMcir POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation_GK2AMcir>/resources"
    COMMENT "Copying resources for GK-2A products")

add_executable(NadirStation_DecodeProbe
    tools/decode_probe.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/payload/des.cpp app/payload/des.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_DecodeProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_DecodeProbe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets nadirstation_sgp4 nadir_dsp nadir_core)

# Decoding threshold of any link: adds calibrated noise to a recording and counts what each stage passes.
add_executable(NadirStation_ThresholdProbe
    tools/threshold_probe.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/payload/des.cpp app/payload/des.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_ThresholdProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_ThresholdProbe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets nadirstation_sgp4 nadir_dsp nadir_core)

add_executable(NadirStation_Fy2SnrSweep
    tools/fy2_snr_sweep.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/payload/des.cpp app/payload/des.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_Fy2SnrSweep PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_Fy2SnrSweep PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets nadirstation_sgp4 nadir_dsp nadir_core)

add_executable(NadirStation_SnrProbe tools/snr_probe.cpp )
target_include_directories(NadirStation_SnrProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_SnrProbe PRIVATE Qt6::Core nadir_dsp)

add_executable(NadirStation_Decrypt tools/decrypt_lrit.cpp app/payload/des.cpp app/payload/des.h app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_include_directories(NadirStation_Decrypt PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_Decrypt PRIVATE Qt6::Core)

add_executable(NadirStation_GK2ASplit tools/gk2a_split_test.cpp  app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_link_libraries(NadirStation_GK2ASplit PRIVATE nadir_dsp)
target_include_directories(NadirStation_GK2ASplit PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_GK2APolarity tools/gk2a_polarity.cpp  app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h)
target_link_libraries(NadirStation_GK2APolarity PRIVATE nadir_dsp)
target_include_directories(NadirStation_GK2APolarity PRIVATE ${NADIR_APP_INCLUDE_DIRS})

# Low-SNR test benches (2026-11-01), no Qt: synthetic GK-2A LRIT link with known frames, a
# recording runner that can add noise to a real capture, and the same for HRIT (QPSK 3 Mbaud).
add_executable(NadirStation_GK2ASim tools/gk2a_sim.cpp  app/payload/gk2adecoder.h)
target_link_libraries(NadirStation_GK2ASim PRIVATE nadir_dsp)
target_include_directories(NadirStation_GK2ASim PRIVATE ${NADIR_APP_INCLUDE_DIRS})
add_executable(NadirStation_GK2AFileAB tools/gk2a_file_ab.cpp  app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h)
target_link_libraries(NadirStation_GK2AFileAB PRIVATE nadir_dsp)
target_include_directories(NadirStation_GK2AFileAB PRIVATE ${NADIR_APP_INCLUDE_DIRS})
add_executable(NadirStation_HritSim tools/gk2a_hrit_sim.cpp  app/payload/gk2adecoder.h)
target_link_libraries(NadirStation_HritSim PRIVATE nadir_dsp)
target_include_directories(NadirStation_HritSim PRIVATE ${NADIR_APP_INCLUDE_DIRS})
add_executable(NadirStation_HritFile tools/gk2a_hrit_file.cpp  app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h)
target_link_libraries(NadirStation_HritFile PRIVATE nadir_dsp)
target_include_directories(NadirStation_HritFile PRIVATE ${NADIR_APP_INCLUDE_DIRS})

# Offline RRC/PLL comparison helper. It only depends on the shared DSP code,
# so it can process an IQ WAV without opening the GUI or Pluto device.
add_executable(NadirStation_DemodSweep tools/demod_sweep.cpp )
target_link_libraries(NadirStation_DemodSweep PRIVATE nadir_dsp)
target_include_directories(NadirStation_DemodSweep PRIVATE ${NADIR_APP_INCLUDE_DIRS})

add_executable(NadirStation_ProductPreview tools/product_preview.cpp app/products/imageproducts.cpp app/products/imageproducts.h app/products/orbit.cpp app/products/orbit.h)
target_link_libraries(NadirStation_ProductPreview PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4)

add_executable(NadirStation_MCIRColour tools/mcir_colour_preview.cpp app/products/imageproducts.cpp app/products/imageproducts.h app/products/mcircolour.cpp app/products/mcircolour.h app/products/orbit.cpp app/products/orbit.h)

add_executable(NadirStation_AddProbe tools/add_probe.cpp app/payload/lritadd.cpp app/payload/lritadd.h)
target_include_directories(NadirStation_AddProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_AddProbe PRIVATE Qt6::Core)
target_include_directories(NadirStation_MCIRColour PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_MCIRColour PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4)
target_include_directories(NadirStation_ProductPreview PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_ProductPreview PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4)
add_custom_command(TARGET NadirStation_ProductPreview POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation_ProductPreview>/resources"
            COMMENT "Copying FY-2 lookup tables for product preview")

add_executable(NadirStation_DerivedProduct tools/derived_product_preview.cpp app/products/imageproducts.cpp app/products/imageproducts.h app/products/orbit.cpp app/products/orbit.h)
target_include_directories(NadirStation_DerivedProduct PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_DerivedProduct PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4)
target_compile_options(NadirStation_DerivedProduct PRIVATE ${NADIRSTATION_WARNING_FLAGS})

add_executable(NadirStation_RegionalProducts tools/regional_product_preview.cpp app/products/imageproducts.cpp app/products/imageproducts.h app/products/orbit.cpp app/products/orbit.h)
target_include_directories(NadirStation_RegionalProducts PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_RegionalProducts PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4)
target_compile_options(NadirStation_RegionalProducts PRIVATE ${NADIRSTATION_WARNING_FLAGS})
add_custom_command(TARGET NadirStation_RegionalProducts POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation_RegionalProducts>/resources"
    COMMENT "Copying FY-2 resources for regional products")

# The L1B export shares the receiver's calibration-block verdict, so it links the
# decoder rather than keeping a second copy of the rules.
add_executable(NadirStation_L1BExport
    tools/l1b_export.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    # nadirstationdecoder.cpp now carries the GK-2A LRIT chain, so these come with it. A target that
    # compiles the decoder needs them the same way it needs dsp.cpp.
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/payload/des.cpp app/payload/des.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_L1BExport PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_L1BExport PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4 nadir_dsp nadir_core)
if(WIN32)
    target_link_libraries(NadirStation_L1BExport PRIVATE dbghelp)
endif()
target_compile_options(NadirStation_L1BExport PRIVATE ${NADIRSTATION_WARNING_FLAGS})

# Judges a Calibration-2 block with the same rules the station uses, so the
# accept/reject decision can be audited outside the receive path. Needed because
# a damaged block was found to pass the original range-count test.
add_executable(NadirStation_CalibrationCheck
    tools/calibration_check.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    # nadirstationdecoder.cpp now carries the GK-2A LRIT chain, so these come with it. A target that
    # compiles the decoder needs them the same way it needs dsp.cpp.
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    app/payload/des.cpp app/payload/des.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_CalibrationCheck PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(NadirStation_CalibrationCheck PRIVATE Qt6::Core Qt6::Gui nadirstation_sgp4 nadir_dsp nadir_core)
if(WIN32)
    # runtime_logger.cpp installs a crash handler that calls MiniDumpWriteDump.
    target_link_libraries(NadirStation_CalibrationCheck PRIVATE dbghelp)
endif()
target_compile_options(NadirStation_CalibrationCheck PRIVATE ${NADIRSTATION_WARNING_FLAGS})
add_custom_command(TARGET NadirStation_CalibrationCheck POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation_CalibrationCheck>/resources"
    COMMENT "Copying FY-2 lookup tables for the calibration checker")
add_custom_command(TARGET NadirStation_L1BExport POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation_L1BExport>/resources"
    COMMENT "Copying FY-2 resources for the L1B export tool")

add_custom_command(TARGET NadirStation POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:NadirStation>/resources"
    COMMENT "Copying bundled FY-2 S-VISSR lookup tables")

target_include_directories(NadirStation PRIVATE ${NADIR_APP_INCLUDE_DIRS})

target_link_libraries(NadirStation PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network nadirstation_sgp4
    nadir_core nadir_dsp)
if(WIN32)
    target_link_libraries(NadirStation PRIVATE dbghelp psapi)
endif()

target_compile_definitions(NadirStation PRIVATE
    NADIRSTATION_DEFAULT_PLUTO_IP="${NADIRSTATION_DEFAULT_PLUTO_IP}"
    NADIRSTATION_VERSION="${PROJECT_VERSION}"
)

nadir_enable_libiio(NadirStation)

# Automated tests (ctest). The diagnostic probes stay under tools/.
add_subdirectory(tests)

# Live measurement harness: connects to the receiver and feeds the decoder the way the
# application does, so the rates at which it locks can be measured rather than argued.
add_executable(NadirStation_LiveProbe
    tools/live_probe.cpp
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    plugins/sdr/drivers/plutoreceiver.cpp plugins/sdr/drivers/plutoreceiver.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    app/payload/des.cpp app/payload/des.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_LiveProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS} "${PROJECT_SOURCE_DIR}/core/include" "${PROJECT_SOURCE_DIR}/plugins/sdr/drivers")
target_link_libraries(NadirStation_LiveProbe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets nadirstation_sgp4 nadir_dsp nadir_core)
if(TARGET PkgConfig::PLUTO_IIO)
    target_link_libraries(NadirStation_LiveProbe PRIVATE PkgConfig::PLUTO_IIO)
    target_compile_definitions(NadirStation_LiveProbe PRIVATE NADIRSTATION_HAS_LIBIIO=1)
elseif(NADIRSTATION_BUILD_PLUTO AND LIBIIO_INCLUDE_DIR AND LIBIIO_LIBRARY)
    target_include_directories(NadirStation_LiveProbe PRIVATE ${LIBIIO_INCLUDE_DIR})
    target_link_libraries(NadirStation_LiveProbe PRIVATE ${LIBIIO_LIBRARY})
    target_compile_definitions(NadirStation_LiveProbe PRIVATE NADIRSTATION_HAS_LIBIIO=1)
endif()

# Runs the application's GGAK decoder on the PlutoSDR or a recorded .cs16 file, without the GUI.
add_executable(NadirStation_GgakProbe
    tools/ggak_probe.cpp
    plugins/sdr/drivers/wavreceiver.cpp plugins/sdr/drivers/wavreceiver.h
    app/decoder/nadirstationdecoder.cpp app/decoder/nadirstationdecoder.h
    app/payload/svissr/SvissrLink.cpp app/payload/svissr/SvissrLink.h app/payload/svissr/SvissrReceiver.cpp app/payload/svissr/SvissrReceiver.h app/products/calibration2.cpp app/products/PictureCycle.cpp app/products/PictureCycle.h app/products/Gk2aLritCycle.cpp app/products/Gk2aLritCycle.h app/payload/gk2alink.cpp app/payload/gk2alink.h app/payload/des.cpp
    app/payload/ggak.cpp app/payload/ggak.h
    plugins/sdr/drivers/plutoreceiver.cpp plugins/sdr/drivers/plutoreceiver.h
    app/products/imageproducts.cpp app/products/imageproducts.h
    app/products/orbit.cpp app/products/orbit.h

    app/payload/lritadd.cpp app/payload/lritadd.h
    app/payload/gk2adecoder.cpp app/payload/gk2adecoder.h
    app/payload/gk2adatalink.cpp app/payload/gk2adatalink.h
    app/products/gk2aproducts.cpp app/products/gk2aproducts.h
    app/payload/des.cpp app/payload/des.h
    ${PROJECT_SOURCE_DIR}/app/decoder/nadirstationhost.cpp
)
target_include_directories(NadirStation_GgakProbe PRIVATE ${NADIR_APP_INCLUDE_DIRS} "${PROJECT_SOURCE_DIR}/core/include" "${PROJECT_SOURCE_DIR}/plugins/sdr/drivers")
target_link_libraries(NadirStation_GgakProbe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets nadirstation_sgp4 nadir_dsp nadir_core)
if(TARGET PkgConfig::PLUTO_IIO)
    target_link_libraries(NadirStation_GgakProbe PRIVATE PkgConfig::PLUTO_IIO)
    target_compile_definitions(NadirStation_GgakProbe PRIVATE NADIRSTATION_HAS_LIBIIO=1)
elseif(NADIRSTATION_BUILD_PLUTO AND LIBIIO_INCLUDE_DIR AND LIBIIO_LIBRARY)
    target_include_directories(NadirStation_GgakProbe PRIVATE ${LIBIIO_INCLUDE_DIR})
    target_link_libraries(NadirStation_GgakProbe PRIVATE ${LIBIIO_LIBRARY})
    target_compile_definitions(NadirStation_GgakProbe PRIVATE NADIRSTATION_HAS_LIBIIO=1)
endif()

# Records IQ from the PlutoSDR through the application's PlutoReceiver (for offline analysis).
add_executable(NadirStation_PlutoCapture tools/pluto_capture.cpp plugins/sdr/drivers/plutoreceiver.cpp plugins/sdr/drivers/plutoreceiver.h )
target_include_directories(NadirStation_PlutoCapture PRIVATE ${NADIR_APP_INCLUDE_DIRS} "${PROJECT_SOURCE_DIR}/core/include" "${PROJECT_SOURCE_DIR}/plugins/sdr/drivers")
target_link_libraries(NadirStation_PlutoCapture PRIVATE Qt6::Core nadir_dsp nadir_core)
if(TARGET PkgConfig::PLUTO_IIO)
    target_link_libraries(NadirStation_PlutoCapture PRIVATE PkgConfig::PLUTO_IIO)
    target_compile_definitions(NadirStation_PlutoCapture PRIVATE NADIRSTATION_HAS_LIBIIO=1)
elseif(NADIRSTATION_BUILD_PLUTO AND LIBIIO_INCLUDE_DIR AND LIBIIO_LIBRARY)
    target_include_directories(NadirStation_PlutoCapture PRIVATE ${LIBIIO_INCLUDE_DIR})
    target_link_libraries(NadirStation_PlutoCapture PRIVATE ${LIBIIO_LIBRARY})
    target_compile_definitions(NadirStation_PlutoCapture PRIVATE NADIRSTATION_HAS_LIBIIO=1)
endif()

foreach(pluto_probe IN ITEMS NadirStation_LiveProbe NadirStation_GgakProbe NadirStation_PlutoCapture)
    target_compile_definitions(${pluto_probe} PRIVATE NADIRSTATION_DEFAULT_PLUTO_IP="${NADIRSTATION_DEFAULT_PLUTO_IP}")
endforeach()

if(WIN32)
    foreach(probe IN ITEMS NadirStation_GK2AMcir NadirStation_DecodeProbe NadirStation_ThresholdProbe NadirStation_Fy2SnrSweep NadirStation_LiveProbe NadirStation_GgakProbe)
        target_link_libraries(${probe} PRIVATE dbghelp)
    endforeach()
endif()

target_compile_options(NadirStation PRIVATE ${NADIRSTATION_WARNING_FLAGS})

set_target_properties(NadirStation PROPERTIES
    OUTPUT_NAME NADIR_Station   # product name since 1.1.0; the CMake target keeps its old name
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
)

if(UNIX AND NOT APPLE)
    set(NADIR_PRIVATE_DIR "${CMAKE_INSTALL_LIBDIR}/nadirstation")
    file(RELATIVE_PATH NADIR_PRIVATE_FROM_BIN "${CMAKE_INSTALL_FULL_BINDIR}"
        "${CMAKE_INSTALL_FULL_LIBDIR}/nadirstation")
    configure_file(installer/launch-linux.sh.in launch-linux.sh @ONLY)
    install(TARGETS NadirStation NadirStation_RegionalProducts RUNTIME DESTINATION "${NADIR_PRIVATE_DIR}")
    install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/launch-linux.sh"
        DESTINATION "${CMAKE_INSTALL_BINDIR}" RENAME NADIR_Station)
    foreach(asset IN ITEMS
        brand/nadir_station_wordmark_ui@2x.png fy2/svissr/lut.png
        icon/nadirstation_icon_256.png maps/landmask.jpg maps/ne_10m_admin_0_countries_chn.geojson
        maps/world_relief.jpg models/nowcast_v1.txt orbits/fy2.tle orbits/fy2_calibration2_backup.bin
        orbits/fy2_olr_calibration.json orbits/fy2_tle_metadata.json orbits/nadirstation_scan_calibration.json)
        get_filename_component(asset_dir "${asset}" DIRECTORY)
        install(FILES "resources/${asset}" DESTINATION "${NADIR_PRIVATE_DIR}/resources/${asset_dir}")
    endforeach()
    install(FILES installer/org.agcov.NadirStation.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES resources/icon/nadirstation_icon_256.png
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps" RENAME org.agcov.NadirStation.png)
    install(FILES LICENSE README.md THIRD_PARTY_NOTICES.md DESTINATION "${CMAKE_INSTALL_DATADIR}/doc/nadirstation")
    set(CPACK_GENERATOR DEB)
    set(CPACK_PACKAGE_NAME nadirstation)
    set(CPACK_PACKAGE_CONTACT "AGcovStudio <AGcovStudio@users.noreply.github.com>")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Meteorological satellite reception and processing station")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SECTION hamradio)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "qt6-qpa-plugins")
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "librtlsdr0, libhackrf0")
else()
    install(TARGETS NadirStation RUNTIME DESTINATION bin BUNDLE DESTINATION .)
    install(TARGETS NadirStation_RegionalProducts RUNTIME DESTINATION bin)
endif()

# HRIT image libraries are pinned, bundled source, with their upstream licenses retained.
# Static linking keeps the deployed receiver independent of the SatDump installation.
function(nadir_add_openjpeg)
    set(OPENJPEG_NAMESPACE NADIR_OPENJPEG)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(BUILD_CODEC OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF)
    add_subdirectory(third_party/openjpeg-2.5.3 EXCLUDE_FROM_ALL)
endfunction()
nadir_add_openjpeg()
include(ExternalProject)
set(HRIT_JPEG_BINARY "${CMAKE_BINARY_DIR}/hrit-jpeg")
ExternalProject_Add(nadir_jpeg_build
    SOURCE_DIR "${CMAKE_SOURCE_DIR}/third_party/libjpeg-turbo-3.1.2"
    BINARY_DIR "${HRIT_JPEG_BINARY}"
    CMAKE_GENERATOR "${CMAKE_GENERATOR}"
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
        -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM} -DENABLE_SHARED=OFF -DENABLE_STATIC=ON
        -DWITH_SIMD=OFF -DWITH_TURBOJPEG=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target turbojpeg-static --parallel 4
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS "${HRIT_JPEG_BINARY}/${CMAKE_STATIC_LIBRARY_PREFIX}turbojpeg${CMAKE_STATIC_LIBRARY_SUFFIX}")
add_library(nadir_turbojpeg STATIC IMPORTED)
set_target_properties(nadir_turbojpeg PROPERTIES
    IMPORTED_LOCATION "${HRIT_JPEG_BINARY}/${CMAKE_STATIC_LIBRARY_PREFIX}turbojpeg${CMAKE_STATIC_LIBRARY_SUFFIX}")
add_dependencies(nadir_turbojpeg nadir_jpeg_build)
add_library(nadir_hrit STATIC app/products/gk2ahrit.cpp app/products/gk2ahritimages.cpp)
target_include_directories(nadir_hrit PUBLIC ${NADIR_APP_INCLUDE_DIRS} PRIVATE
    third_party/openjpeg-2.5.3/src/lib/openjp2
    "${CMAKE_BINARY_DIR}/third_party/openjpeg-2.5.3/src/lib/openjp2"
    third_party/libjpeg-turbo-3.1.2/src "${HRIT_JPEG_BINARY}")
target_compile_definitions(nadir_hrit PRIVATE OPJ_STATIC)
target_compile_options(nadir_hrit PRIVATE ${NADIRSTATION_WARNING_FLAGS})
target_link_libraries(nadir_hrit PUBLIC Qt6::Core Qt6::Gui openjp2 nadir_turbojpeg)
# A pipeline plugin links these archives into a shared module, so they have to be position
# independent. The executable links them too; PIC costs a register and changes nothing else.
set_target_properties(nadir_hrit openjp2 PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ELEKTRO-L LRIT / HRIT images: EUMETSAT PublicDecompWT (Apache-2.0) for the wavelet and JPEG data
# fields, built without its time classes (PUBLICDECOMPWT_NO_TIME, see third_party/PublicDecompWT).
file(GLOB NADIR_PDWT_SOURCES
    third_party/PublicDecompWT/COMP/Src/*.cpp
    third_party/PublicDecompWT/COMP/JPEG/Src/*.cpp
    third_party/PublicDecompWT/COMP/T4/Src/*.cpp
    third_party/PublicDecompWT/COMP/WT/Src/*.cpp)
add_library(nadir_pdwt STATIC ${NADIR_PDWT_SOURCES} third_party/PublicDecompWT/DISE/ErrorHandling.cpp)
target_include_directories(nadir_pdwt PUBLIC
    third_party/PublicDecompWT/DISE
    third_party/PublicDecompWT/COMP/Inc
    third_party/PublicDecompWT/COMP/JPEG/Inc
    third_party/PublicDecompWT/COMP/T4/Inc
    third_party/PublicDecompWT/COMP/WT/Inc)
target_compile_definitions(nadir_pdwt PUBLIC PUBLICDECOMPWT_NO_TIME)
target_compile_options(nadir_pdwt PRIVATE -w)
add_library(nadir_elektro STATIC app/products/elektroxrit.cpp app/products/elektroxrit.h app/products/elektrol2.cpp app/products/elektrol2.h)
target_include_directories(nadir_elektro PUBLIC ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(nadir_elektro PUBLIC nadir_pdwt Qt6::Core Qt6::Gui)
set_target_properties(nadir_elektro nadir_pdwt PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    # PublicDecompWT uses __FILE__ in error messages and inline headers.
    foreach(target IN ITEMS nadir_pdwt nadir_elektro)
        target_compile_options(${target} PRIVATE "-ffile-prefix-map=${PROJECT_SOURCE_DIR}=.")
        if(WIN32)
            file(TO_NATIVE_PATH "${PROJECT_SOURCE_DIR}" native_source_dir)
            target_compile_options(${target} PRIVATE "-ffile-prefix-map=${native_source_dir}=.")
        endif()
    endforeach()
endif()
add_library(nadir_fy4 STATIC
    app/payload/fy4hrit.cpp app/payload/fy4hrit.h app/payload/fy4hrit_ldpc34.inc
    app/payload/fy4bhrit.cpp app/payload/fy4bhrit.h app/payload/dvbs2_ldpc89.inc
    app/payload/dvbs2.cpp app/payload/dvbs2.h)
target_include_directories(nadir_fy4 PUBLIC ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(nadir_fy4 PUBLIC Qt6::Core nadir_sdk)
add_executable(NadirStation_Fy4HritFile tools/fy4_hrit_file.cpp)
target_link_libraries(NadirStation_Fy4HritFile PRIVATE nadir_fy4)

get_property(nadir_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(nadir_target IN LISTS nadir_targets)
    get_target_property(nadir_sources ${nadir_target} SOURCES)
    if("app/decoder/nadirstationdecoder.cpp" IN_LIST nadir_sources)
        target_sources(${nadir_target} PRIVATE app/decoder/nadirstationhrit.cpp
            app/payload/gvarengine.cpp app/decoder/nadirstationgvar.cpp app/payload/goessd.cpp app/payload/goessd.h app/decoder/nadirstationgoessd.cpp app/decoder/nadirstationelektro.cpp app/decoder/nadirstationdiag.cpp app/decoder/pipelinediag.h
            app/payload/polarhrpt.cpp app/payload/polarhrpt.h app/payload/meteorlrpt.cpp app/payload/meteorlrpt.h app/decoder/nadirstationframes.cpp app/payload/polarinstruments.cpp app/payload/polarinstruments.h app/products/ascatl2.cpp app/products/ascatl2.h app/products/geomap.cpp app/products/geomap.h app/products/metopmaps.cpp app/decoder/nadirstationpolar.cpp app/ui/snrmeter.h
            app/decoder/nadirstationfy4.cpp)
        if(NOT "app/support/passpredict.cpp" IN_LIST nadir_sources)
            target_sources(${nadir_target} PRIVATE app/support/passpredict.cpp app/support/passpredict.h)
        endif()
        target_link_libraries(${nadir_target} PRIVATE nadir_hrit nadir_elektro nadir_fy4 nadirstation_sgp4)
    endif()
endforeach()
add_executable(NadirStation_HritTest tools/gk2a_hrit_test.cpp
     app/payload/gk2adecoder.cpp app/payload/gk2adatalink.cpp app/payload/des.cpp)
target_link_libraries(NadirStation_HritTest PRIVATE nadir_hrit nadir_dsp)
target_include_directories(NadirStation_HritTest PRIVATE ${NADIR_APP_INCLUDE_DIRS}
    third_party/openjpeg-2.5.3/src/lib/openjp2
    "${CMAKE_BINARY_DIR}/third_party/openjpeg-2.5.3/src/lib/openjp2"
    third_party/libjpeg-turbo-3.1.2/src)
target_compile_definitions(NadirStation_HritTest PRIVATE OPJ_STATIC)

if(BUILD_TESTING)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/work")
    add_executable(NadirStation_IqRecorderTest tools/iq_recorder_test.cpp)
    target_include_directories(NadirStation_IqRecorderTest PRIVATE ${NADIR_APP_INCLUDE_DIRS})
    target_link_libraries(NadirStation_IqRecorderTest PRIVATE Qt6::Core)
    add_executable(NadirStation_ElektroTest tools/elektro_products_test.cpp)
    target_link_libraries(NadirStation_ElektroTest PRIVATE nadir_elektro)
    if(WIN32)
        target_link_libraries(NadirStation_ElektroTest PRIVATE dbghelp)
    endif()
    foreach(test IN ITEMS GK2ATest GK2AE2E GK2ADatalink HritTest IqRecorderTest ElektroTest)
        add_test(NAME ${test} COMMAND NadirStation_${test})
    endforeach()
    set_tests_properties(IqRecorderTest PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(UNIX AND NOT APPLE)
    # Bundled OpenJPEG also configures CPack. Write the station's config last.
    include(CPack)
endif()

# Every command-line tool links the core library: the run log, the interface text and the plugin
# registry live there, and a tool that compiles a shared source (the GK-2A product code, the
# decoder) needs them exactly as the executable does. Doing it here keeps the per-target lists from
# having to repeat it, and a new tool cannot forget it.
get_property(_nadir_all_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_nadir_target IN LISTS _nadir_all_targets)
    get_target_property(_nadir_type ${_nadir_target} TYPE)
    if(_nadir_type STREQUAL "EXECUTABLE")
        target_link_libraries(${_nadir_target} PRIVATE nadir_core)
    endif()
endforeach()
