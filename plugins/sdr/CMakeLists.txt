# One DLL per input. Each compiles the driver it wraps; none of them sees the application.
nadir_add_plugin(sdr_pluto WITH_DSP SOURCES sdr_pluto.cpp drivers/plutoreceiver.cpp)
nadir_add_plugin(sdr_rtlsdr WITH_DSP SOURCES sdr_rtlsdr.cpp drivers/rtlsdrreceiver.cpp)
nadir_add_plugin(sdr_hackrf WITH_DSP SOURCES sdr_hackrf.cpp drivers/hackrfreceiver.cpp)
nadir_add_plugin(sdr_satdump WITH_DSP SOURCES sdr_satdump.cpp drivers/satdumpreceiver.cpp)
nadir_add_plugin(sdr_file WITH_DSP SOURCES sdr_file.cpp drivers/wavreceiver.cpp)

foreach(_receiver sdr_pluto sdr_rtlsdr sdr_hackrf sdr_satdump sdr_file)
    target_include_directories(${_receiver} PRIVATE
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/core/include")
endforeach()
# The SatDump server is a TCP stream.
target_link_libraries(sdr_satdump PRIVATE Qt6::Network)
# Reading a recording and writing the log are core services, not driver code. On Linux an
# unresolved symbol in a module is tolerated and resolves against the executable at load time; on
# Windows the linker refuses it, and relying on the host's exports was wrong either way.
foreach(_receiver sdr_pluto sdr_rtlsdr sdr_hackrf sdr_satdump sdr_file)
    target_link_libraries(${_receiver} PRIVATE nadir_core)
endforeach()

# The drivers load their own library at run time (RTL-SDR, HackRF), but PlutoSDR is linked when
# libiio is available. nadir_enable_libiio() is defined in the top-level file.
nadir_enable_libiio(sdr_pluto)
target_compile_definitions(sdr_pluto PRIVATE
    NADIRSTATION_DEFAULT_PLUTO_IP="${NADIRSTATION_DEFAULT_PLUTO_IP}")
