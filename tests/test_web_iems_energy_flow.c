/**
 * test_web_iems_energy_flow.c - Verification of IEMS Dynamic Energy Flow & TOU Dashboard (AEP-494)
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void read_file_content(const char *rel_path, char *buf, size_t max_len) {
    char path[512];
    FILE *fp = NULL;

    const char *prefixes[] = {
        "",
        "../",
        "../../",
#ifdef EDGEC_SOURCE_DIR
        EDGEC_SOURCE_DIR "/",
#endif
        NULL,
    };

    for (int i = 0; prefixes[i] != NULL; i++) {
        snprintf(path, sizeof(path), "%s%s", prefixes[i], rel_path);
        fp = fopen(path, "r");
        if (fp) break;
    }

    assert_non_null(fp);
    size_t n = fread(buf, 1, max_len - 1, fp);
    buf[n] = '\0';
    fclose(fp);
}

static void test_sankey_power_flow_gpu_acceleration_and_bidirectional_mapping(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/core/src/components/SankeyEnergyFlow.vue", content, sizeof(content));

    // Dynamic SVG Sankey topology nodes
    assert_non_null(strstr(content, "光伏"));
    assert_non_null(strstr(content, "电网"));
    assert_non_null(strstr(content, "储能"));
    assert_non_null(strstr(content, "母线"));
    assert_non_null(strstr(content, "负荷"));
    assert_non_null(strstr(content, "充电桩"));

    // GPU hardware acceleration & bidirectional flow classes
    assert_non_null(strstr(content, "stroke-dasharray"));
    assert_non_null(strstr(content, "will-change: stroke-dashoffset"));
    assert_non_null(strstr(content, "flow-forward"));
    assert_non_null(strstr(content, "flow-reverse"));
    assert_non_null(strstr(content, "getStrokeWidth"));
    assert_non_null(strstr(content, "getSpeed"));

    // Real REST telemetry only: no simulation / fake data, explicit empty state.
    assert_null(strstr(content, "Math.random"));
    assert_null(strstr(content, "updateSimulation"));
    assert_null(strstr(content, "isSimulating"));
    assert_null(strstr(content, "/api/v1/iems/telemetry"));
    assert_non_null(strstr(content, "useIemsTelemetry"));
    assert_non_null(strstr(content, "暂无遥测数据"));
}

static void test_tou_arbitrage_gantt_and_four_tier_tariff_schedule(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/core/src/components/TOUArbitrageWidget.vue", content, sizeof(content));

    // 4-stage tariff classification (Valley, Flat, Peak, Critical Peak)
    assert_non_null(strstr(content, "VALLEY (谷)"));
    assert_non_null(strstr(content, "FLAT (平)"));
    assert_non_null(strstr(content, "PEAK (峰)"));
    assert_non_null(strstr(content, "CRITICAL PEAK (尖)"));

    // 24H Gantt bar & economic calculations
    assert_non_null(strstr(content, "24 小时分时电价分布"));
    assert_non_null(strstr(content, "hourlySchedule"));
    assert_non_null(strstr(content, "dailyRevenue"));
    assert_non_null(strstr(content, "往返效率"));
    // No hard-coded profit/energy numbers; explicit empty state until stats API exists.
    assert_null(strstr(content, "842.50"));
    assert_null(strstr(content, "420.0"));
    assert_non_null(strstr(content, "暂无收益/电量统计数据"));
}

static void test_anti_reverse_pid_deadband_and_curtailment_loop(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/core/src/components/AntiReversePIDGauge.vue", content, sizeof(content));

    // 100ms PID deadband & zero-export protection
    assert_non_null(strstr(content, "周期：100ms"));
    assert_non_null(strstr(content, "死区"));
    assert_non_null(strstr(content, "CURTAILMENT ACTIVE"));
    assert_non_null(strstr(content, "Kp / Ki / Kd"));
    assert_non_null(strstr(content, "describeArc"));
    assert_non_null(strstr(content, "并网点功率"));
    assert_null(strstr(content, "Math.random"));
    assert_null(strstr(content, "tickPIDLoop"));
    assert_non_null(strstr(content, "useIemsTelemetry"));
    assert_non_null(strstr(content, "暂无遥测数据"));
}

static void test_demand_peak_shaving_and_transformer_redline_monitoring(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/core/src/components/DemandPeakShavingWidget.vue", content,
                      sizeof(content));

    // 15-min rolling demand & 500kVA transformer protection
    assert_non_null(strstr(content, "15 分钟滚动需量"));
    assert_non_null(strstr(content, "变压器负载率"));
    assert_non_null(strstr(content, "400 kW（80% 红线）"));
    assert_non_null(strstr(content, "500 kVA（上限）"));
    assert_non_null(strstr(content, "historyDemand"));
    assert_null(strstr(content, "Math.random"));
    assert_non_null(strstr(content, "useIemsTelemetry"));
    assert_non_null(strstr(content, "暂无遥测数据"));
}

static void test_energy_flow_view_assembly_and_router_export(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/core/src/modules/energy/EnergyFlowView.vue", content, sizeof(content));

    // View component composition
    assert_non_null(strstr(content, "SankeyEnergyFlow"));
    assert_non_null(strstr(content, "TOUArbitrageWidget"));
    assert_non_null(strstr(content, "AntiReversePIDGauge"));
    assert_non_null(strstr(content, "DemandPeakShavingWidget"));

    // Router & Index export checks
    char index_content[16384];
    read_file_content("web/core/src/index.ts", index_content, sizeof(index_content));
    assert_non_null(strstr(index_content, "SankeyEnergyFlow"));
    assert_non_null(strstr(index_content, "TOUArbitrageWidget"));
    assert_non_null(strstr(index_content, "AntiReversePIDGauge"));
    assert_non_null(strstr(index_content, "DemandPeakShavingWidget"));
    assert_non_null(strstr(index_content, "EnergyFlowView"));

    char router_content[16384];
    read_file_content("web/core/modules.manifest.yaml", router_content, sizeof(router_content));
    assert_non_null(strstr(router_content, "EnergyFlowView.vue"));
}

static void test_iems_telemetry_page_and_widget_use_real_rest(void **state) {
    (void)state;
    char content[65536];
    read_file_content("web/products/iems/pages/TelemetryOverview.vue", content, sizeof(content));
    assert_non_null(strstr(content, "/api/v1/points/latest"));
    assert_null(strstr(content, "/api/v1/iems/telemetry"));
    assert_non_null(strstr(content, "pollIemsTelemetry"));
    assert_non_null(strstr(content, "iems-telemetry-empty"));
    assert_non_null(strstr(content, "暂无遥测数据"));

    read_file_content("web/products/iems/components/PowerFlowCard.vue", content, sizeof(content));
    assert_non_null(strstr(content, "pollIemsTelemetry"));
    assert_non_null(strstr(content, "暂无遥测数据"));
    assert_null(strstr(content, "/api/v1/iems/telemetry"));

    read_file_content("web/core/src/sdk/telemetry.ts", content, sizeof(content));
    assert_non_null(strstr(content, "/api/v1/points/latest?handles="));
    assert_non_null(strstr(content, "emptyIemsTelemetry"));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_sankey_power_flow_gpu_acceleration_and_bidirectional_mapping),
        cmocka_unit_test(test_tou_arbitrage_gantt_and_four_tier_tariff_schedule),
        cmocka_unit_test(test_anti_reverse_pid_deadband_and_curtailment_loop),
        cmocka_unit_test(test_demand_peak_shaving_and_transformer_redline_monitoring),
        cmocka_unit_test(test_energy_flow_view_assembly_and_router_export),
        cmocka_unit_test(test_iems_telemetry_page_and_widget_use_real_rest),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
