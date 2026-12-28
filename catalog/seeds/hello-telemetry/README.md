# hello-telemetry（种子）

最小 .eapp 种子：ABI v2、wasm 执行档，读相电压、发布滑动平均。
逻辑与宿主导入解耦，可独立构建与冒烟运行：

```sh
gcc -DHELLO_TELEMETRY_HOST_TEST hello_telemetry.c -o /tmp/hello && /tmp/hello
```

`manifest.json` 按 ABI v2 规则编写（`limits.storage_kb` 必填；
native 档才需要 `entry_sha256`，本种子为 wasm 档故无此字段）。
宿主接线（tag 读取/点位发布）由应用作者按 `sdk/wit` 补齐，
本种子不声称已完成宿主集成。
