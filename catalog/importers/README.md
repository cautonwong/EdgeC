# 存量目录导入适配器（Stage 4 路 A）

把四种存量生态的设备/集成目录格式解析为统一 catalog 条目 JSON
（格式定义见 common.py），每条带 source/license/来源 URL 标注。
纯文本解析，不执行上游代码（不跑 make/JS，不联网）。

| 格式 | 解析器 | 上游真实位置 | 许可标注 | 样本条数 |
|---|---|---|---|---|
| OpenWrt 设备表 | openwrt.py | target/linux/<target>/image/*.mk 的 `define Device/...` | GPL-2.0 | 2 |
| Home Assistant 集成 | home_assistant.py | homeassistant/components/<domain>/manifest.json | Apache-2.0 | 1 |
| Zigbee2MQTT converter | zigbee2mqtt.py | external converter / zigbee-herdsman-converters 设备定义 | GPL-3.0（见下） | 2 |
| evcc 模板 | evcc.py | templates/definition/{meter,charger,vehicle}/*.yaml | MIT | 1 |

许可核对（2026-12-28）：OpenWrt 主仓 GPL-2.0、Home Assistant core
Apache-2.0、Zigbee2MQTT 主仓 GPL-3.0、evcc MIT。注意
zigbee-herdsman-converters（设备定义仓）为 MIT，真实导入时按实际
来源仓标注；样本保守标 GPL-3.0。单个上游文件头 SPDX 与主仓不一致
时以文件头为准；拿不准标 UNCHECKED，不猜（common.ALLOWED_LICENSES）。

## 样本与边界

- samples/ 四个样本均为手工构造的真实结构样本，厂商/型号虚构
  （Example），输出 source.sample=true、origin=sample-handcrafted，
  不得当上游目录数据引用。HA manifest 样本同理（domain=example_meter）。
- 解析不到的字段为 null，不臆造：Z2M 预置 exposes（e.temperature()）
  与 evcc render 量测键的单位不在源内明示，unit=null；只有
  withUnit('W') 这类明示单位才填。
- OpenWrt 变量展开（$(...)）不做，原样保留在 attributes。
- 真实批量导入前须逐源确认许可与再分发方式（GPL 系目录数据的
  汇编/再发布义务），本层只产出带标注的条目，不替上游授权。

## 用法

    python3 catalog/importers/import_catalog.py --selftest
    python3 catalog/importers/import_catalog.py --format openwrt \
        --input <file.mk> --out /tmp/entries.json
    python3 catalog/importers/import_catalog.py --format evcc \
        --input catalog/importers/samples/evcc-meter-template.yaml --sample

自检（样本条数/许可/属性抽取 + 四种畸形输入与篡改条目负例）已接入
CI 三处：run_guard_selftest live 段、ci.yml 架构门禁步、
run_arch_gates.sh 镜像（gate parity）。
