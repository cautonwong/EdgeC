# iems-demand-control（种子 .eapp）

需量控制 / 防逆流 / 峰谷调度的完整 .eapp 种子（native，ABI v2）：
新领域走应用平台，不进 iems 主二进制（Release 体积不受影响）。

每 tick：读 `GRID_KW` / `DEMAND_KW` / `SOC_PCT` / `SECOND_OF_DAY`，
纯决策核 `demand_control.c` 求值，发布带符号 PCS 目标到
`app.iems-demand-control.pcs_target_kw`（正放负充，与
`domain/iems_ess` 符号约定一致）并日志 reason。读失败/质量非 good
发布待机 0（fail-safe，不保持上一目标）。

决策顺序（保护后置胜出）：无效输入待机 → 峰谷基线 → 需量叠加
（超限放电、释放带锁存、近限禁充）→ 防逆流上限（预测关口功率
保持 ≥ 裕度，已逆流时强制吸收）→ SOC 门（满电无法吸收逆流时
置 `export_unresolved` 上报，不假装解决）→ 限幅/死区/爬坡
（爬坡只限经济动作，保护动作立即执行）。

验证（CI 强制，runnable 硬规则）：

```sh
gcc -DIEMS_DEMAND_CONTROL_HOST_TEST demand_control.c iems_demand_control.c -lm -o /tmp/idc && /tmp/idc
# eapp-host-run: catalog/eapp_harness.py scenario iems-demand-control
#   真构建 + fake host 四 tick 断言（谷充/需量爬坡/防逆流/坏质量待机）
```

诚实边界：默认时段表/限值是示例工商业电价形态，上站前必须按
当地电价表与 PCS 额定重整定；`entry_sha256` 为占位，打包时填充；
本种子不声称替代 iems 协调器真机闭环（点位接线、PCS 下发与
真机证据仍待产品集成）。
