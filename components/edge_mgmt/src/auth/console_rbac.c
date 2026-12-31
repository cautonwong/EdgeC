#include "edgeos/console_rbac.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define CONSOLE_CMD_NORM_MAX 512u

static bool s_rbac_initialized = false;

int console_rbac_init(void)
{
    s_rbac_initialized = true;
    return 0;
}

console_role_t console_rbac_parse_role(const char *role_str)
{
    if (!role_str || !*role_str) return CONSOLE_ROLE_ANONYMOUS;

    if (strcasecmp(role_str, "admin") == 0 || strcasecmp(role_str, "administrator") == 0 || strcasecmp(role_str, "root") == 0) {
        return CONSOLE_ROLE_ADMIN;
    }
    if (strcasecmp(role_str, "engineer") == 0 || strcasecmp(role_str, "eng") == 0 || strcasecmp(role_str, "developer") == 0) {
        return CONSOLE_ROLE_ENGINEER;
    }
    if (strcasecmp(role_str, "operator") == 0 || strcasecmp(role_str, "op") == 0 || strcasecmp(role_str, "runner") == 0) {
        return CONSOLE_ROLE_OPERATOR;
    }
    if (strcasecmp(role_str, "observer") == 0 || strcasecmp(role_str, "viewer") == 0 || strcasecmp(role_str, "guest") == 0) {
        return CONSOLE_ROLE_OBSERVER;
    }
    return CONSOLE_ROLE_ANONYMOUS;
}

const char* console_rbac_role_to_str(console_role_t role)
{
    switch (role) {
        case CONSOLE_ROLE_OBSERVER:  return "Observer";
        case CONSOLE_ROLE_OPERATOR:  return "Operator";
        case CONSOLE_ROLE_ENGINEER:  return "Engineer";
        case CONSOLE_ROLE_ADMIN:     return "Admin";
        case CONSOLE_ROLE_ANONYMOUS:
        default:                     return "Anonymous";
    }
}

bool console_rbac_is_console_allowed(console_role_t role)
{
    /* Observer and Anonymous are strictly denied access to the interactive shell console */
    if (role == CONSOLE_ROLE_OBSERVER || role == CONSOLE_ROLE_ANONYMOUS) {
        return false;
    }
    return true;
}

/* Trim, lowercase and collapse whitespace so tabs / multiple spaces cannot
 * bypass the command classifier. Returns false if the command is longer than
 * the normalization buffer (callers treat that fail-closed). */
static bool normalize_command(const char *cmd, char *out, size_t cap)
{
    if (!cmd || cap == 0) return false;
    size_t len = 0;
    bool pending_space = false;
    bool started = false;
    for (const unsigned char *p = (const unsigned char *)cmd; *p; p++) {
        if (isspace(*p)) {
            if (started) pending_space = true;
            continue;
        }
        if (pending_space) {
            if (len + 1 >= cap) return false;
            out[len++] = ' ';
            pending_space = false;
        }
        if (len + 1 >= cap) return false;
        out[len++] = (char)tolower(*p);
        started = true;
    }
    out[len] = '\0';
    return true;
}

static bool has_prefix_word(const char *cmd, const char *prefix)
{
    size_t n = strlen(prefix);
    if (strncmp(cmd, prefix, n) != 0) return false;
    return cmd[n] == '\0' || cmd[n] == ' ';
}

static bool is_readonly_command(const char *cmd)
{
    static const char *const allow[] = {
        "help", "version", "uptime",
        "datahub stats", "datahub dump",
        "dds peers", "dds qos", "dds nodes",
        "mtt clock", "mtt jitter",
        "drivers list", "drivers poll",
        "streams dag", "streams stats",
        "storage wal", "storage snf",
        "metrics", "metrics top", "metrics openmetrics",
        "tag read",
        "audit", "audit log", "audit export", "audit verify",
        "auth whoami",
        "system info", "ping", "top", "ps",
        NULL
    };
    for (size_t i = 0; allow[i]; i++) {
        if (has_prefix_word(cmd, allow[i])) return true;
    }
    return false;
}

console_risk_level_t console_rbac_evaluate_risk(const char *cmd, char *risk_reason, size_t max_len)
{
    char norm[CONSOLE_CMD_NORM_MAX];
    if (risk_reason && max_len > 0) risk_reason[0] = '\0';
    if (!cmd || !*cmd) return CONSOLE_RISK_LOW;
    if (!normalize_command(cmd, norm, sizeof(norm)) || norm[0] == '\0') {
        if (risk_reason && max_len > 0) {
            snprintf(risk_reason, max_len, "Command is too long or malformed; fail closed");
        }
        return CONSOLE_RISK_CRITICAL;
    }

    /* Check for CRITICAL commands */
    if (has_prefix_word(norm, "reboot") || has_prefix_word(norm, "poweroff") ||
        has_prefix_word(norm, "shutdown") || has_prefix_word(norm, "system reboot") ||
        has_prefix_word(norm, "system reset") || has_prefix_word(norm, "wal format") ||
        has_prefix_word(norm, "storage format") || has_prefix_word(norm, "flash erase")) {
        if (risk_reason && max_len > 0) {
            snprintf(risk_reason, max_len, "Critical destructive action: system shutdown, reboot, or storage format");
        }
        return CONSOLE_RISK_CRITICAL;
    }

    /* Check for HIGH risk commands (Remote control, Tag write, Telecontrol trip, Pipeline stop) */
    if (has_prefix_word(norm, "tag write") || has_prefix_word(norm, "do write") ||
        has_prefix_word(norm, "relay trip") || has_prefix_word(norm, "relay close") ||
        has_prefix_word(norm, "breaker trip") || has_prefix_word(norm, "breaker close") ||
        has_prefix_word(norm, "pipeline stop") || has_prefix_word(norm, "streams stop") ||
        has_prefix_word(norm, "param apply") || has_prefix_word(norm, "param set") ||
        has_prefix_word(norm, "kill") || has_prefix_word(norm, "driver stop")) {
        if (risk_reason && max_len > 0) {
            snprintf(risk_reason, max_len, "High-risk direct physical telecontrol or parameter write operation");
        }
        return CONSOLE_RISK_HIGH;
    }

    /* Check for MEDIUM risk commands */
    if (has_prefix_word(norm, "pipeline start") || has_prefix_word(norm, "streams start") ||
        has_prefix_word(norm, "driver reload") || has_prefix_word(norm, "tag mock")) {
        if (risk_reason && max_len > 0) {
            snprintf(risk_reason, max_len, "Configuration change or runtime execution control");
        }
        return CONSOLE_RISK_MEDIUM;
    }

    if (risk_reason && max_len > 0) {
        snprintf(risk_reason, max_len, "Standard read-only or diagnostic telemetry inspection");
    }
    return CONSOLE_RISK_LOW;
}

static bool command_is_high_risk(const char *cmd, char *risk_reason, size_t max_len)
{
    char norm[CONSOLE_CMD_NORM_MAX];
    console_risk_level_t risk;
    if (cmd && *cmd && normalize_command(cmd, norm, sizeof(norm))) {
        risk = console_rbac_evaluate_risk(norm, risk_reason, max_len);
    } else {
        risk = console_rbac_evaluate_risk(cmd, risk_reason, max_len);
    }
    return (risk >= CONSOLE_RISK_HIGH);
}

bool console_rbac_is_high_risk(const char *cmd, char *risk_reason, size_t max_len)
{
    return command_is_high_risk(cmd, risk_reason, max_len);
}

bool console_rbac_is_command_allowed(console_role_t role, const char *cmd, char *err_msg, size_t max_len)
{
    char norm[CONSOLE_CMD_NORM_MAX];
    if (err_msg && max_len > 0) err_msg[0] = '\0';

    if (!console_rbac_is_console_allowed(role)) {
        if (err_msg && max_len > 0) {
            snprintf(err_msg, max_len, "RBAC Security Gate: Observer role has no permission to access Web Console");
        }
        return false;
    }

    if (!cmd || !*cmd) return true;

    /* Admin and Engineer can execute all commands (subject to Two-Man rule for high risk) */
    if (role == CONSOLE_ROLE_ADMIN || role == CONSOLE_ROLE_ENGINEER) {
        return true;
    }

    /* Operator Role Enforcement: allowlist of read-only diagnostics only. */
    if (role == CONSOLE_ROLE_OPERATOR) {
        if (!normalize_command(cmd, norm, sizeof(norm)) || norm[0] == '\0' ||
            console_rbac_evaluate_risk(norm, NULL, 0) >= CONSOLE_RISK_MEDIUM ||
            !is_readonly_command(norm)) {
            if (err_msg && max_len > 0) {
                snprintf(err_msg, max_len, "RBAC Permission Denied: Operator role is restricted to read-only diagnostics (IEC 62443 SL-2)");
            }
            return false;
        }
        return true;
    }

    if (err_msg && max_len > 0) {
        snprintf(err_msg, max_len, "RBAC Security Violation: Unrecognized caller credentials");
    }
    return false;
}
