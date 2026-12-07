"""dist_terminal 烟测:真实 FTU/DTU 二进制自检 + 平台模拟台架读通路。

产品壳已先跑过 edge-ftu/edge-dtu 的 `--selftest`(SOE 排序、SBO、setting-group),
退出码非 0 时本任务在启动阶段就失败。这条用例再验平台的模拟台架本身可用,
避免"产品自检过了、但验收台架是坏的"这种假绿。
"""
import pytest

from testplatform.cases import case


@case(id="DIST_00_00_01_000001_01",
      clause="free: dist_terminal 产品自检与验收台架通路",
      tags=["dist_terminal"])
@pytest.mark.contract
def test_bench_meter_reads_inside_its_criteria(meter):
    meter.connect()
    bench = meter.read_all()

    assert bench.readings, "一次读数至少要有一个量"
    assert bench.passed, f"台架自身读数没过判据:{bench.readings} · 越界 {bench.breaches}"
