# foundation: pure shared code. Standard library only; no IO, no globals, no business rules.
add_library(edge_foundation STATIC
    src/iec_cp56time.c
    src/simd_cdd_codec.c
    src/edge_tlv.c
    src/edge_app_root.c
    src/edge_thread_port.c
    src/edge_secure_zero.c
)
target_include_directories(edge_foundation PUBLIC include)

# edge_log: pure C11 log port. The concrete backend (zlog) lives in the
# adapters; foundation keeps zero third-party links (Decision A3).
add_library(edge_log STATIC
    src/edge_log.c
)
target_include_directories(edge_log PUBLIC include)

# edge_math: pure matrix/DSP/control math shared by components.
if(NOT CMAKE_CROSSCOMPILING)
    find_package(GSL QUIET)
endif()
if(GSL_FOUND)
    set(MATH_IMPL src/math/linalg_gsl.c)
    set(MATH_DEFS USE_GSL)
else()
    set(MATH_IMPL src/math/linalg_builtin.c)
    set(MATH_DEFS USE_BUILTIN_MATH)
endif()

set(EDGE_MATH_SOURCES
    src/math/motor_algo.c
)
if(CONFIG_EDGEC_ALGO_LINALG)
    list(APPEND EDGE_MATH_SOURCES ${MATH_IMPL})
endif()
if(CONFIG_EDGEC_ALGO_DSP)
    list(APPEND EDGE_MATH_SOURCES
        src/math/windowing.c
        src/math/dsp_algo.c
    )
endif()
if(CONFIG_EDGEC_ALGO_AHRS)
    list(APPEND EDGE_MATH_SOURCES src/math/quat_math.c)
endif()

add_library(edge_math STATIC ${EDGE_MATH_SOURCES})
target_include_directories(edge_math PUBLIC include)
target_link_libraries(edge_math PUBLIC m)
target_compile_definitions(edge_math PRIVATE ${MATH_DEFS})
if(GSL_FOUND)
    target_link_libraries(edge_math PRIVATE GSL::gsl GSL::gslcblas)
endif()

# edge_netbuf: shared industrial buffer pool.
add_library(edge_netbuf STATIC
    src/net_buf.c
)
target_include_directories(edge_netbuf PUBLIC include)

# edge_crypto: consumer-owned crypto ops registry (no backend implementation).
add_library(edge_crypto STATIC
    src/hal_crypto.c
)
target_include_directories(edge_crypto PUBLIC include)

# edge_codec: pure byte-level protocol codecs. No logging, no DataHub, no IO.
set(EDGE_CODEC_SOURCES
    src/protocol/can_codec.c
    src/protocol/dlt645_codec.c
    src/protocol/dlt698_codec.c
    src/protocol/ipc_binary_flow_codec.c
    src/protocol/ydt1363_codec.c
)
if(CONFIG_EDGEC_PROTO_MODBUS)
    list(APPEND EDGE_CODEC_SOURCES src/protocol/modbus_codec.c)
endif()
if(CONFIG_EDGEC_PROTO_DLMS)
    list(APPEND EDGE_CODEC_SOURCES
        src/protocol/dlms_codec.c
        src/protocol/dlms_cosem.c
        src/protocol/dlms_gbt.c
        src/protocol/dlms_hdlc.c
        src/protocol/dlms_security.c
    )
endif()
if(CONFIG_EDGEC_PROTO_IEC104)
    list(APPEND EDGE_CODEC_SOURCES
        src/protocol/iec_asdu_codec.c
        src/protocol/iec104_apci.c
        src/protocol/iec101_link.c
    )
endif()
add_library(edge_codec STATIC ${EDGE_CODEC_SOURCES})
target_include_directories(edge_codec PUBLIC include)
target_link_libraries(edge_codec PUBLIC edge_foundation edge_netbuf edge_crypto)
# Foundation libraries do not link edge_common_interface, so the --coverage and
# sanitizer flags set there do not reach them. Instrument every first-party
# foundation .c library directly; otherwise lcov only sees incidental header
# lines and the foundation floor measures a mirage (ci/baseline/coverage_floor.txt),
# and the __asan_default_options / __tsan_default_options hooks in edge_log.c are
# compiled out so the runtimes fall back to fail-open defaults.
set(_foundation_libs edge_foundation edge_log edge_math edge_netbuf edge_crypto edge_codec)
if(COVERAGE OR ENABLE_COVERAGE)
    foreach(_foundation_lib ${_foundation_libs})
        target_compile_options(${_foundation_lib} PRIVATE --coverage)
    endforeach()
endif()
if(ENABLE_ASAN)
    foreach(_foundation_lib ${_foundation_libs})
        target_compile_options(${_foundation_lib} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
    endforeach()
endif()
if(ENABLE_TSAN)
    foreach(_foundation_lib ${_foundation_libs})
        target_compile_options(${_foundation_lib} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
    endforeach()
endif()
if(ENABLE_UBSAN)
    foreach(_foundation_lib ${_foundation_libs})
        target_compile_options(${_foundation_lib} PRIVATE -fsanitize=undefined -fno-omit-frame-pointer -fsanitize=float-divide-by-zero -fsanitize=bounds-strict)
    endforeach()
endif()
unset(_foundation_libs)
unset(_foundation_lib)
