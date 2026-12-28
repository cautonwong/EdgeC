# tools/rt — RT 检测与证据采集

只读、不改系统状态的两个脚本，输出结构化 JSON。证据等级定义与
配置检查清单见 `docs/rt/RT_CHECKLIST.md`。

```sh
# E1: PREEMPT_RT / sched / 隔离 / mlock 能力检测
python3 tools/rt/rt_detect.py --pretty
python3 tools/rt/rt_detect.py --require-rt   # 非 RT 内核退出码 3

# E2: cyclictest 短时证据（缺工具时如实报 tool_missing，不伪造数字）
python3 tools/rt/cyclictest_evidence.py --duration 60 --out cyclictest.json
python3 tools/rt/cyclictest_evidence.py --require  # 非 ok 退出码 3
```

在非 RT 开发机上跑出 `is_rt_kernel=false` / `tool_missing` 是正确
结果，不是脚本故障；延迟结论只能来自目标机实测。
