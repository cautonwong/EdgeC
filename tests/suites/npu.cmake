# tests/suites/npu.cmake (generated split of tests/CMakeLists.txt)


# AEP-741 华为昇腾 (Ascend ACL) NPU 统一驱动契约与零拷贝张量映射测试
add_executable(test_npu_ascend_acl test_npu_ascend_acl.c)
target_include_directories(test_npu_ascend_acl PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_ascend_acl PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_ascend_acl COMMAND test_npu_ascend_acl)


# AEP-742 瑞芯微 (Rockchip RKNN) NPU 硬件多核负载均衡与 DMA-BUF 绑定测试 (Issue #272)
add_executable(test_npu_rockchip_rknn test_npu_rockchip_rknn.c)
target_include_directories(test_npu_rockchip_rknn PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_rockchip_rknn PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_rockchip_rknn COMMAND test_npu_rockchip_rknn)


# AEP-743 地平线 (Horizon BPU) 嵌入式异构计算接入测试 (Issue #273)
add_executable(test_npu_horizon_bpu test_npu_horizon_bpu.c)
target_include_directories(test_npu_horizon_bpu PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_horizon_bpu PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_horizon_bpu COMMAND test_npu_horizon_bpu)


# AEP-744 英伟达 (NVIDIA Jetson) TensorRT 异步推理与 CUDA 流绑定测试 (Issue #274)
add_executable(test_npu_nvidia_trt test_npu_nvidia_trt.c)
target_include_directories(test_npu_nvidia_trt PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_nvidia_trt PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_nvidia_trt COMMAND test_npu_nvidia_trt)


# AEP-745 德州仪器 (TI Sitara) C7x DSP / MMA 矩阵加速器测试 (Issue #275)
add_executable(test_npu_ti_sitara test_npu_ti_sitara.c)
target_include_directories(test_npu_ti_sitara PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_ti_sitara PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_ti_sitara COMMAND test_npu_ti_sitara)


# AEP-746 Linux DMA-BUF 内存文件描述符生命周期管理器与内存池测试 (Issue #276)
add_executable(test_dma_buf_pool test_dma_buf_pool.c)
target_include_directories(test_dma_buf_pool PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_dma_buf_pool PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_dma_buf_pool COMMAND test_dma_buf_pool)


# AEP-610: NPU HAL & DMA-BUF Zero-Copy Hardware Acceleration (Issue #229)
add_executable(test_npu_hal test_npu_hal.c)
target_include_directories(test_npu_hal PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_hal PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_hal COMMAND test_npu_hal)


# AEP-747 NPU 硬件异常过温/死锁自愈机制与 CPU 备用推理核测试 (Issue #277)
add_executable(test_npu_self_healing test_npu_self_healing.c)
target_include_directories(test_npu_self_healing PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_self_healing PRIVATE
    edge_infra
    edge_core
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_self_healing COMMAND test_npu_self_healing)


# AEP-748: NPU PMU Hardware Performance Counters Test (Issue #278)
add_executable(test_npu_pmu test_npu_pmu.c)
target_include_directories(test_npu_pmu PRIVATE
    ${CMAKE_SOURCE_DIR}/adapters/datahub_bridges/include
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_pmu PRIVATE
    edge_infra
    edge_core
    edge_datahub_bridges
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_pmu COMMAND test_npu_pmu)


# AEP-749: NPU Model Encryption & Secure Enclave Test (Issue #279)
add_executable(test_npu_enclave test_npu_enclave.c)
target_include_directories(test_npu_enclave PRIVATE
    ${CMAKE_SOURCE_DIR}/adapters/datahub_bridges/include
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_enclave PRIVATE
    edge_infra
    edge_core
    edge_datahub_bridges
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_enclave COMMAND test_npu_enclave)


# AEP-750: NPU Power Manager & Dynamic Clock Gating Test (Issue #280)
add_executable(test_npu_power_manager test_npu_power_manager.c)
target_include_directories(test_npu_power_manager PRIVATE
    ${CMAKE_SOURCE_DIR}/adapters/datahub_bridges/include
    ${CMAKE_SOURCE_DIR}/modules/edge_infra/include
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_npu_power_manager PRIVATE
    edge_infra
    edge_core
    edge_datahub_bridges
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_npu_power_manager COMMAND test_npu_power_manager)
