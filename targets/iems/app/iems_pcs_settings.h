/**
 * @file iems_pcs_settings.h
 * @brief P2-02a: typed PCS/EMS settings loaded from converted ems/lc configs.
 *
 * Data shape: every non-deprecated key of config/schema/ems.schema.json and
 * the object branch of lc.schema.json gets a named field; there is no dynamic
 * map. Defaults are zero values except the PF family, which the loader presets
 * from v3's jsonct.c initializer before parsing, so an absent key keeps that
 * default and an explicit 0 overrides it. The schemas define no defaults, and
 * v3's runtime static defaults (e.g. SOCmax=100, SOCmaxErr=5) are NOT applied
 * here. The golden files' values are test placeholders. Fields are named
 * exactly like the JSON keys so the mapping stays reviewable.
 *
 * Trust boundary: only P1-03b converted artifacts (schema_version "1.0.0")
 * are accepted. The loader revalidates keys and representation itself
 * (integers must fit int32, doubles must be finite), rejects deprecated keys
 * (the converter drops them), and never resolves secrets. ctrl_enable and
 * PCUEnCtrl are 0/1 and reactive_mode is 0..2, checked here and in the ems
 * schema; v3 treats any nonzero as enabled, this loader rejects out-of-range
 * values instead of silently disabling or coercing. Other semantic bounds
 * (SOC 0..100 etc.) are deliberately not enforced here - that belongs to
 * P2-03/P5-03 or a schema update.
 *
 * SOCmax/SOCmin and the nine power-envelope keys carry per-key presence flags
 * because 0 is a legal value: only the key's existence distinguishes an
 * explicit 0 from an absent direction. The loader sets them; consumers read
 * the value only when the flag is true.
 */

#ifndef IEMS_PCS_SETTINGS_H
#define IEMS_PCS_SETTINGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_config_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ems.schema.json: 42 non-deprecated scalar keys + tou (maxItems 6). */
#define IEMS_EMS_SETTINGS_SCALAR_KEYS 42u
#define IEMS_EMS_TOU_MAX 6u
#define IEMS_EMS_TOU_KEYS 8u

/* lc.schema.json object branch: 24 keys. */
#define IEMS_LC_SETTINGS_KEYS 24u

typedef struct {
    int32_t StHour;
    int32_t StMin;
    int32_t EnHour;
    int32_t EnMin;
    int32_t Power;
    int32_t RePower;
    int32_t SOCUpperLimit;
    int32_t SOCLowerLimit;
} iems_ems_tou_t;

/* v3 ems_cfg.json PF keys (define.h:534-541). Absent keys keep the v3
 * jsonct.c:54-62 initializer defaults (0/0/0.97/0.02/5/2/2/3), which are
 * initialization values, not the runtime fallbacks; an explicit 0 overrides
 * them. PF stays disabled unless ctrl_enable is 1. */
typedef struct {
    int32_t ctrl_enable;     /* v3 CTRL_ENABLE, 0/1 */
    int32_t reactive_mode;   /* v3 REACTIVE_MODE, 0/1/2 */
    double target_pf;        /* v3 TARGET_PF, signed */
    double deadband;         /* v3 DEADBAND */
    double low_power_limit;  /* v3 LOW_POWER_LIMIT, kW */
    int32_t adjust_period;   /* v3 ADJUST_PERIOD, s */
    int32_t reactive_delay;  /* v3 REACTIVE_DELAY, s */
    int32_t hold_time;       /* v3 HOLD_TIME, s */
} iems_ems_pf_t;

/* v3 ems_cfg.json EV keys (define.h:520-523,179-188). An absent Pile* key is
 * 0 (v3 jsonct.c:43-45); EV is disabled unless PCUEnCtrl is 1, and an enabled
 * EV needs a positive PileMaxPower. PileCtrlRatio passes through unclamped;
 * the EV engine owns the (0,1] bound. */
typedef struct {
    int32_t PCUEnCtrl;       /* v3 PCUEnCtrl, 0/1 */
    int32_t MaxLoadLimit;    /* v3 MaxLoadLimit, kW */
    int32_t ExpansionStart;  /* v3 ExpansionStart, kW */
    double PCUPowerLimit;    /* v3 PCUPowerLimit, kW */
    int32_t PileMinPower;    /* v3 PileMinPower, kW */
    int32_t PileMaxPower;    /* v3 PileMaxPower, kW; > 0 when EV is enabled */
    int32_t PileAddThreshold;    /* v3 PileAddThreshold, kW */
    int32_t PileReduceThreshold; /* v3 PileReduceThreshold, kW */
    double PileCtrlRatio;        /* v3 PileCtrlRatio; clamp is the engine's */
} iems_ems_ev_t;

/* v3 site power envelope (define.h:26-32,122-123,288; jsonct.c:20-40); all
 * nine int32. Presence is key existence, never inferred from 0 (see header). */
typedef struct {
    int32_t Pmlmax; /* kVA label, consumed as kW (v3 behavior) */
    bool Pmlmax_present;
    int32_t K1; /* percent */
    bool K1_present;
    int32_t Pset; /* kW, positive import reserve */
    bool Pset_present;
    int32_t MaxDemand; /* kW, max-demand mode target */
    bool MaxDemand_present;
    int32_t DemandMargin; /* kW, v3 runtime 0 -> 30 */
    bool DemandMargin_present;
    int32_t chargeMaxPower; /* kW positive magnitude */
    bool chargeMaxPower_present;
    int32_t dischargeMaxPower; /* kW positive magnitude */
    bool dischargeMaxPower_present;
    int32_t EnProtectTransf; /* enum, v3 code uses 1 and 2 */
    bool EnProtectTransf_present;
    int32_t EnProtectReverse; /* enum 0/1/2 */
    bool EnProtectReverse_present;
} iems_ems_power_t;

typedef struct {
    /* 13 个保留旧键（golden ems/ems_cfg.json 的形态）。 */
    iems_ems_power_t power;
    int32_t K2;
    int32_t EnProtectDOD;
    int32_t EnBmsAlarm;
    int32_t SOCmax;
    int32_t SOCmin;
    /* true only when the key exists in ems_cfg.json; 0 is a legal value, so
     * presence is never inferred from the value. Set by the loader. */
    bool SOCmax_present;
    bool SOCmin_present;
    int32_t Adjpreriod;
    int32_t SleepMode;
    double SocKeepActiveSOC;
    double SocKeepMargin;
    double SocKeepChargePower;
    /* schema 的当前读取键：转换源若已用新名，原样保留。 */
    int32_t PvMode;
    int32_t CabPower;
    /* A1: PCS 额定（kW）；转换器由 v3 cab_power × 柜数派生。0 = 未配置。 */
    int32_t PcsRatingKw;
    int32_t ENRPComp;
    double SetPowerFactor;
    int32_t SocKeepModeEnable;
    /* tou：仅保留已出现的元素，tou_count <= 6。 */
    iems_ems_tou_t tou[IEMS_EMS_TOU_MAX];
    uint32_t tou_count;
    iems_ems_pf_t pf;
    iems_ems_ev_t ev;
} iems_ems_settings_t;

typedef struct {
    int32_t EnBmsAlarm;
    int32_t EnProtectDOD;
    int32_t BmsPowerLimit;
    int32_t PcsAutoTurn;
    int32_t PcsAutoTurnOffTime;
    int32_t EnIoProtect;
    int32_t SOCmax;
    int32_t SOCmin;
    int32_t PowerLimit;
    int32_t TMSCtrlTempCold;
    int32_t TMSCtrlTempHot;
    int32_t TMSCtrlState;
    int32_t AirCondStartStopCtrl;
    double singleMaxVoltage;
    double singleMinVoltage;
    int32_t enSingleVoltage;
    double singleMaxVoltageErr;
    double singleMinVoltageErr;
    int32_t SOCminErr;
    int32_t SOCmaxErr;
    int32_t EnDraughtFanPower;
    int32_t DFanPowerThreShold;
    int32_t EnDraughtFanTem;
    int32_t DFanTemThreShold;
} iems_lc_settings_t;

typedef struct {
    iems_ems_settings_t ems;
    iems_lc_settings_t lc;
    /* Per-file presence: true only when that file was present and valid.
     * ABSENT leaves the family at its zero defaults; read a family's values
     * only through its presence flag, so an unloaded zero is not a config 0. */
    bool ems_present;
    bool lc_present;
    /* true only when both files were present and valid. false means "not both
     * loaded", NOT "nothing loaded": an OK file still fills its family while
     * the other one stays at defaults. */
    bool loaded;
} iems_pcs_settings_t;

/**
 * @brief Load ems_cfg.json and lc/lc_cfg.json from the injected source.
 *
 * Each file is OK (validated + applied), ABSENT (missing: defaults kept,
 * startup continues) or ERROR (bad content: -1, out untouched). A file is
 * applied atomically: parse into a fresh default struct first, so a failed
 * file never leaves half of its fields behind. `loaded` is true only when
 * both files loaded.
 *
 * @return 0 on success (including ABSENT files); -1 with "KIND path: detail"
 *         in err for bad content or unreadable files.
 */
int iems_pcs_settings_load(const iems_config_source_t *source, iems_pcs_settings_t *out,
                           char *err, size_t err_size);

/**
 * @brief Load both typed settings files from a config directory.
 *
 * Same contracts as iems_pcs_settings_load; the file-source construction stays
 * out of the composition root so its line budget does not grow.
 */
int iems_pcs_settings_load_dir(const char *config_dir, iems_pcs_settings_t *out, char *err,
                               size_t err_size);

/**
 * @brief Load both typed settings files and log the boot-failure diagnostic.
 *
 * A1: the composition root calls this before node creation; a bad file aborts
 * boot with the same message as the other startup configs.
 */
int iems_pcs_settings_load_dir_logged(const char *config_dir, iems_pcs_settings_t *out);

/**
 * @brief A1: the one typed PCS rating source.
 *
 * Returns PcsRatingKw (kW), or 0 when unconfigured (the node then takes its
 * single 500 kW default). A present 0 or negative value is rejected by the
 * loader, so a loaded value here is always positive.
 */
double iems_pcs_settings_rating_kw(const iems_pcs_settings_t *settings);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PCS_SETTINGS_H */
