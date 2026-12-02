# The two libraries every other target builds on.
#
# nadir_dsp is deliberately Qt-free: the DSP primitives are plain C++ over std::vector, and the
# command-line tools link it without pulling in a GUI toolkit. nadir_core is the application's own
# library: the plugin registry and the interface-text lookup.

add_library(nadir_dsp SHARED
    "${PROJECT_SOURCE_DIR}/dsp/Dsp.cpp"
    "${PROJECT_SOURCE_DIR}/sdk/include/nadir/dsp/Dsp.h"
    "${PROJECT_SOURCE_DIR}/sdk/include/nadir/dsp/SpectrumTap.h")
target_link_libraries(nadir_dsp PUBLIC nadir_sdk)
set_target_properties(nadir_dsp PROPERTIES OUTPUT_NAME nadir_dsp)

add_library(nadir_core SHARED
    src/I18n.cpp
    src/PluginRegistry.cpp
    src/ReceiverBridge.cpp
    src/IqFile.cpp
    src/JsonPipeline.cpp
    "${PROJECT_SOURCE_DIR}/app/support/runtime_logger.cpp"
    include/nadir/core/I18n.h
    include/nadir/core/PluginRegistry.h
    include/nadir/core/ReceiverBridge.h
    include/nadir/core/IqFile.h)
target_include_directories(nadir_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE ${NADIR_APP_INCLUDE_DIRS})
# Builds the classes marked NADIR_CORE_API as exports; consumers see them as imports. Without the
# pair, a signal connection across the module boundary fails on Windows (see Export.h).
target_compile_definitions(nadir_core PRIVATE NADIR_CORE_BUILD)
target_link_libraries(nadir_core PUBLIC nadir_sdk nadir_dsp Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(nadir_core PROPERTIES OUTPUT_NAME nadir_core)

# Keep the libraries beside the executable so the program starts from the build tree without an
# install step (and Windows finds them without a PATH change).
set_target_properties(nadir_core nadir_dsp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${NADIR_RUNTIME_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${NADIR_RUNTIME_DIR}")

# The run log is a core service: plugins write to it through IHost, and a receiver plugin writes to
# it directly. Its crash handler needs dbghelp on Windows.
if(WIN32)
    target_link_libraries(nadir_core PRIVATE dbghelp)
    # Naming an export (Export.h) turns MinGW's implicit "export every symbol" off, so the rest of
    # the library -- the log, the IQ file helpers, everything the plugins call -- would disappear
    # from the import library. Keep the previous behaviour alongside the explicit ones.
    if(MSVC)
        set_target_properties(nadir_core PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS TRUE)
    else()
        target_link_options(nadir_core PRIVATE "-Wl,--export-all-symbols")
    endif()
endif()
