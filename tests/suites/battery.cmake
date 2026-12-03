# tests/suites/battery.cmake (generated split of tests/CMakeLists.txt)

set(TEST_DEPS edge_battery)
add_edge_test(test_battery_algo test_battery_algo.c)


# AEP-731 分数阶等效电路 FO-ECM 在线参数自适应卡尔曼滤波单测
add_executable(test_battery_fo_ecm_ekf test_battery_fo_ecm_ekf.c)
target_include_directories(test_battery_fo_ecm_ekf PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_fo_ecm_ekf PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_fo_ecm_ekf COMMAND test_battery_fo_ecm_ekf)


# AEP-732 储能电芯析锂微内短路 1~7 天早期预警模型与残差辨识核单测
add_executable(test_battery_micro_isc test_battery_micro_isc.c)
target_include_directories(test_battery_micro_isc PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_micro_isc PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_micro_isc COMMAND test_battery_micro_isc)


# AEP-733 4096 节点电芯空间矩阵与热失控扩散预测单测
add_executable(test_battery_spatial_matrix test_battery_spatial_matrix.c)
target_include_directories(test_battery_spatial_matrix PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_spatial_matrix PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_spatial_matrix COMMAND test_battery_spatial_matrix)


# AEP-734 在线电化学阻抗谱 (EIS) 宽频 PRBS 快速辨识单测
add_executable(test_battery_eis test_battery_eis.c)
target_include_directories(test_battery_eis PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_eis PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_eis COMMAND test_battery_eis)


# AEP-735 动力/储能电池健康状态 (SOH) 与剩余寿命 (RUL) 融合估计单测
add_executable(test_battery_soh_fusion test_battery_soh_fusion.c)
target_include_directories(test_battery_soh_fusion PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_soh_fusion PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_soh_fusion COMMAND test_battery_soh_fusion)


# AEP-736 多电芯被动/主动均衡最优能效与寿命均衡控制单测
add_executable(test_battery_balancer test_battery_balancer.c)
target_include_directories(test_battery_balancer PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_balancer PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_balancer COMMAND test_battery_balancer)


# AEP-737 电池热失控喷阀前气体多源融合概率预警单测
add_executable(test_battery_gas_early_warning test_battery_gas_early_warning.c)
target_include_directories(test_battery_gas_early_warning PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_gas_early_warning PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_gas_early_warning COMMAND test_battery_gas_early_warning)


# AEP-738 极端低温环境电池脉冲自加热热电耦合控制单测
add_executable(test_battery_pulse_heating test_battery_pulse_heating.c)
target_include_directories(test_battery_pulse_heating PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_pulse_heating PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_pulse_heating COMMAND test_battery_pulse_heating)


# AEP-739 电池单体热阻抗矩阵非均匀热场三维重建单测
add_executable(test_battery_thermal_mesh test_battery_thermal_mesh.c)
target_include_directories(test_battery_thermal_mesh PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_thermal_mesh PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_thermal_mesh COMMAND test_battery_thermal_mesh)


# AEP-740 电池峰值充放电功率 SOP 多约束物理边界求解器单测
add_executable(test_battery_sop_dynamic_bounds test_battery_sop_dynamic_bounds.c)
target_include_directories(test_battery_sop_dynamic_bounds PRIVATE
    ${CMAKE_SOURCE_DIR}/modules/edge_core/include
)
target_link_libraries(test_battery_sop_dynamic_bounds PRIVATE
    edge_battery
    cmocka::cmocka
    pthread dl rt m
)
add_test(NAME test_battery_sop_dynamic_bounds COMMAND test_battery_sop_dynamic_bounds)


# AEP-608 储能电芯热失控 PINN 早期预警单测
add_edge_test(test_battery_thermal_pinn test_battery_thermal_pinn.c)
