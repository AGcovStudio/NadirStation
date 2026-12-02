# The two libraries every other target builds on.
#
# nadir_dsp is deliberately Qt-free: the DSP primitives are plain C++ over std::vector, and the
# command-line tools link it without pulling in a GUI toolkit. nadir_core is the application's own
# library: the plugin registry and the interface-text lookup.

add_library(nadir_dsp SHARED
    dsp/Dsp.cpp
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
    include/nadir/core/I18n.h
    include/nadir/core/PluginRegistry.h
    include/nadir/core/ReceiverBridge.h
    include/nadir/core/IqFile.h)
target_include_directories(nadir_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(nadir_core PUBLIC nadir_sdk nadir_dsp Qt6::Core Qt6::Gui Qt6::Widgets)
set_target_properties(nadir_core PROPERTIES OUTPUT_NAME nadir_core)

# Keep the libraries beside the executable so the program starts from the build tree without an
# install step (and Windows finds them without a PATH change).
set_target_properties(nadir_core nadir_dsp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
