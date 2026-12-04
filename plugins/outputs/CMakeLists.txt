# Where a chain ends. One module per kind of destination, so a build can ship only what it needs and
# a missing output is a missing file rather than an error in the chain builder.
#
# Every stage here declares StageRole::Output and produces nothing: the JSON validator accepts one
# only as a sink, and the settings list shows the three groups -- inputs, stages, outputs -- apart.

# Files and text: no dependency beyond the SDK and the session folder.
nadir_add_plugin(out_files SOURCES out_files.cpp OutputSink.h)
target_link_libraries(out_files PRIVATE nadir_core)

# IQ recordings: WAV and cs16.
nadir_add_plugin(out_iq SOURCES out_iq.cpp OutputSink.h)
target_link_libraries(out_iq PRIVATE nadir_core)

# xRIT: the splitter and the image expander come from nadir_elektro, the same library the ELEKTRO-L
# pipeline uses, so a file written here decodes exactly like one written there.
nadir_add_plugin(out_xrit SOURCES out_xrit.cpp OutputSink.h)
target_link_libraries(out_xrit PRIVATE nadir_elektro nadir_core)
