# rt-control-loop（种子）

确定性控制环骨架种子：周期/抖动/deadline-miss 记账 + PI 步进逻辑，
含限幅（输出钳位 + 每步 slew）、死区（|error| 内不积分）与保护
（非有限测量立即安全输出且冻结积分、条件积分抗饱和 + 积分钳位、
连续 deadline miss 达限跳闸安全输出、达标周期自动恢复）。
时间戳注入，因此可在 CI 本机构建运行并断言：

```sh
gcc -DRT_CONTROL_LOOP_HOST_TEST rt_control_loop.c -lm -o /tmp/rt && /tmp/rt
```

**不声称实时能力。** PREEMPT_RT 调度、优先级、CPU 隔离与目标机
延迟证据仍以 `docs/rt/RT_CHECKLIST.md` 的 E1/E2 为门，未在真机上
验证前，本种子只是可运行的逻辑骨架。
