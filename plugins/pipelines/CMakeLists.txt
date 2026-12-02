# One module per downlink. A plugin that a build has not ported yet simply does not exist, and the
# application falls back to the chain still compiled into the decoder.

nadir_add_plugin(pipe_ggak SOURCES pipe_ggak.cpp
    "${PROJECT_SOURCE_DIR}/src/ggak.cpp"
    "${PROJECT_SOURCE_DIR}/src/ggak.h")
target_include_directories(pipe_ggak PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(pipe_ggak PRIVATE nadir_dsp nadir_core)
