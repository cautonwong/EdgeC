# rt-control-loop（种子）

确定性控制环骨架种子：周期/抖动/deadline-miss 记账 + PI 步进逻辑，
时间戳注入，因此可在 CI 本机构建运行并断言：

```sh
gcc -DRT_CONTROL_LOOP_HOST_TEST rt_control_loop.c -o /tmp/rt && /tmp/rt
```

**不声称实时能力。** PREEMPT_RT 调度、优先级、CPU 隔离与目标机
延迟证据仍以 `docs/rt/RT_CHECKLIST.md` 的 E1/E2 为门，未在真机上
验证前，本种子只是可运行的逻辑骨架。
