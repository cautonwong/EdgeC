# Pure IEMS ESS invariants: PCS/BMS aggregates, SOC bounds, fire interlock, TOU.
add_library(edge_domain_iems_ess STATIC
    src/iems_bess_aggregate.c
    src/iems_bess_expansion_state.c
    src/iems_bms_cluster_engine.c
    src/iems_pcs_controller.c
    src/iems_multi_pcs_dispatcher.c
    src/iems_fire_safety_interlock.c
    src/iems_tou_demand.c
    src/iems_soc_policy.c
    src/iems_soc_keep.c
    src/iems_soc_strategy.c
    src/iems_power_stable.c
)
target_include_directories(edge_domain_iems_ess PUBLIC include)
target_link_libraries(edge_domain_iems_ess PUBLIC edge_domain_common)
target_link_libraries(edge_domain_iems_ess PRIVATE m)
