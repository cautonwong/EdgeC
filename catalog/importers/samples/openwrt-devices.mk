# SAMPLE: hand-crafted in the real OpenWrt target image/*.mk structure.
# Vendor/model are fictional (Example); this is NOT upstream data.
# Real files live in target/linux/<target>/image/*.mk (GPL-2.0).

define Device/example_router-x1
  DEVICE_VENDOR := Example
  DEVICE_MODEL := Router X1
  DEVICE_PACKAGES := kmod-usb3 kmod-mt7603 kmod-mt76x2
  SOC := mt7621
  IMAGE_SIZE := 16064k
endef
TARGET_DEVICES += example_router-x1

define Device/example_ap-y2
  DEVICE_VENDOR := Example
  DEVICE_MODEL := AP Y2
  DEVICE_VARIANT := v2
  DEVICE_PACKAGES := kmod-ath10k-ct
  DEVICE_PACKAGES += ath10k-firmware-qca4019-ct
  SOC := ipq4019
  IMAGE_SIZE := 31232k
  SUPPORTED_DEVICES += example,ap-y2
  SUPPORTED_DEVICES += example,ap-y2-v2
endef
TARGET_DEVICES += example_ap-y2
