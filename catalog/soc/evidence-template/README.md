# 证据目录模板

新板卡认证时复制 board-template/ 为 catalog/soc/evidence/<board>/
（<board> 用厂商-型号小写连字符，如 vendor-rk3568-gateway），
然后：

1. 填 summary.md（板卡/SoC/镜像/内核/EdgeC commit/维护人/结论）。
2. 复制 ../certification-checklist.md 的表格到 checklist.md 逐项填。
3. 原始输出放 logs/，文件名与 checklist 证据列一致。
4. reference-designs.md 对应行证据列链接到 evidence/<board>/，
   按 ../tiers.md 准入标准定 tier。
5. 跑 python3 catalog/soc/check_soc.py --root . 自检台账。

证据目录结构：

    evidence/<board>/
    ├── summary.md      # 索引与结论（必填）
    ├── checklist.md    # 逐项结果（必填）
    └── logs/           # 原始输出，文件名见 checklist 证据列
