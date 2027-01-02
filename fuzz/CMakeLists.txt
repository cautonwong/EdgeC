# fuzz/CMakeLists.txt - EdgeOS LibFuzzer & Standalone Fuzzing Harnesses

if(ENABLE_FUZZING)
    message(STATUS "[FUZZ] Building with LLVM libFuzzer instrumentation...")
    add_executable(fuzz_protocol_decoder fuzz_protocol_decoder.c)
    target_compile_options(fuzz_protocol_decoder PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(fuzz_protocol_decoder PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_protocol_decoder PRIVATE
        edge_dlt698_codec edge_dlms_cosem_codec edge_modbus_codec)

    add_executable(fuzz_bacnet fuzz_bacnet.c)
    target_compile_options(fuzz_bacnet PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(fuzz_bacnet PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_bacnet PRIVATE edge_bacnet_codec)

    add_executable(fuzz_opcua_client fuzz_opcua_client.c)
    target_compile_options(fuzz_opcua_client PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(fuzz_opcua_client PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_opcua_client PRIVATE
        edge_opcua_client edge_common_interface)
else()
    # Standalone verification runner without libFuzzer dependency (runs seed corpus)
    add_executable(fuzz_protocol_decoder fuzz_protocol_decoder.c)
    target_compile_definitions(fuzz_protocol_decoder PRIVATE STANDALONE_FUZZER=1)
    target_link_libraries(fuzz_protocol_decoder PRIVATE edge_common_interface
        edge_dlt698_codec edge_dlms_cosem_codec edge_modbus_codec)
    add_test(NAME test_fuzz_protocol_seed COMMAND fuzz_protocol_decoder)

    add_executable(fuzz_bacnet fuzz_bacnet.c)
    target_compile_definitions(fuzz_bacnet PRIVATE STANDALONE_FUZZER=1)
    target_link_libraries(fuzz_bacnet PRIVATE edge_common_interface edge_bacnet_codec)
    add_test(NAME test_fuzz_bacnet_seed COMMAND fuzz_bacnet)

    add_executable(fuzz_opcua_client fuzz_opcua_client.c)
    target_compile_definitions(fuzz_opcua_client PRIVATE STANDALONE_FUZZER=1)
    target_link_libraries(fuzz_opcua_client PRIVATE edge_opcua_client
        edge_common_interface)
    add_test(NAME test_fuzz_opcua_client_seed COMMAND fuzz_opcua_client)

    add_executable(fuzz_cp56time fuzz_cp56time.c)
    target_compile_definitions(fuzz_cp56time PRIVATE STANDALONE_FUZZER=1)
    target_link_libraries(fuzz_cp56time PRIVATE edge_foundation edge_common_interface)
    add_test(NAME test_fuzz_cp56time_seed COMMAND fuzz_cp56time)

    add_executable(fuzz_simd_cdd fuzz_simd_cdd.c)
    target_compile_definitions(fuzz_simd_cdd PRIVATE STANDALONE_FUZZER=1)
    target_link_libraries(fuzz_simd_cdd PRIVATE edge_foundation edge_common_interface)
    add_test(NAME test_fuzz_simd_cdd_seed COMMAND fuzz_simd_cdd)
endif()
