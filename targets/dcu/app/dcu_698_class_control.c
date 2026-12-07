#include "dcu_698_object_internal.h"
#include <stdint.h>
#include <string.h>
#include "dcu_inventory.h"
#include "dcu_relay_control.h"
#include "dcu_relay_map.h"
#include "edge_log.h"
#include "edge_relay_port.h"
#include "edge_slave_plane.h"

/* 产品点位表把 A.9 的继电器 OAD 解析成表地址 + DO 通道；DO 端口由组合根
 * 注入（真实 sysfs 或 HIL 后端），未注入时映射命中仍 fail-closed 回 DAR 5。 */
static const edge_relay_port_t *s_do_port;

void dcu_698_control_set_do_port(const edge_relay_port_t *port) {
    s_do_port = port;
}

int dcu_698_control_legacy_action(uint32_t slot, uint8_t action) {
    const production_meter_t *m = dcu_inventory_by_slot(dcu_698_internal_inventory(), slot);
    if (!m) {
        LOG_WARN(LOG_CAT_CORE, "DCU control: slot %u 不在档案里，拒绝执行", slot);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    dcu_control_sink_t sink = NULL;
    void *sink_ctx = NULL;
    dcu_698_internal_control_sink(&sink, &sink_ctx);
    if (!sink) {
        LOG_ERROR(LOG_CAT_CORE, "DCU control: 控制下沉端口未注入，拒绝执行 dev=%s", m->address);
        return EDGE_SLAVE_SRC_DENIED;
    }
    int rc = sink(sink_ctx, m->address, (uint16_t)OI_REMOTE_CONTROL, action != 0, NULL, NULL);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "DCU control: 聚合根拒绝/提交失败 dev=%s action=%u rc=%d",
                 m->address, action, rc);
    }
    return rc;
}

int dcu_698_control_execute(const dcu_698_object_t *obj, uint8_t method_id, const void *param,
                            void *result) {
    (void)obj;
    (void)result;
    if (method_id < DCU_ACTION_METHOD_FIRST || method_id > DCU_ACTION_METHOD_LAST) {
        return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }
    if (method_id <= DCU_ACTION_METHOD_FIRST + 1) {
        LOG_WARN(LOG_CAT_CORE, "OI 8000 method %u: 产品没有告警输出，拒绝执行", method_id);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (!param) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    const dcu_action_param_t *p = (const dcu_action_param_t *)param;
    const dcu_relay_entry_t *target = dcu_relay_map_find(dcu_relay_map_active(), p->relay_oad);
    if (!target) {
        LOG_WARN(LOG_CAT_CORE,
                 "OI 8000 method %u: 继电器 OAD=0x%08X 未映射（HW_GATED），拒绝执行",
                 method_id, p->relay_oad);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    edge_relay_command_t cmd;
    int plan = dcu_relay_control_plan(method_id, p->relay_oad, target->meter_addr,
                                      target->do_channel, &cmd);
    if (plan != 0) {
        LOG_WARN(LOG_CAT_CORE, "OI 8000 method %u: 领域拒绝（plan=%d）", method_id, plan);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (!s_do_port || !s_do_port->execute) {
        LOG_WARN(LOG_CAT_CORE,
                 "OI 8000 method %u: 目标 %s DO %u 已映射，但未注入真实/HIL DO 端口，拒绝执行",
                 method_id, target->meter_addr, (unsigned)target->do_channel);
        return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }
    int rc = s_do_port->execute(s_do_port->ctx, &cmd);
    if (rc != 0) {
        /* 回读不一致/执行失败：绝不回 0（主站会以为继电器动了）。 */
        LOG_WARN(LOG_CAT_CORE, "OI 8000 method %u: DO 执行/回读失败 rc=%d", method_id, rc);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    LOG_INFO(LOG_CAT_CORE, "OI 8000 method %u: %s DO %u 已执行并回读确认", method_id,
             target->meter_addr, (unsigned)target->do_channel);
    return 0;
}
