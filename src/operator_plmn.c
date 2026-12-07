#include "operator_plmn.h"

#include <stdio.h>
#include <string.h>

/* 中国四大运营商在 MCC 460 下的 MNC 列表 */
static const char *const telecom_prefixes[] = {
    "46003", "46005", "46011", "46012"
};

static const char *const unicom_prefixes[] = {
    "46001", "46006", "46009"
};

static const char *const mobile_prefixes[] = {
    "46000", "46002", "46004", "46007", "46008"
};

static const char *const broadnet_prefixes[] = {
    "46015"
};

struct operator_entry {
    enum operator_kind kind;
    const char *name;
    const char *const *prefixes;
    size_t count;
};

static const struct operator_entry entries[] = {
    {OPERATOR_TELECOM, "telecom", telecom_prefixes,
     sizeof(telecom_prefixes) / sizeof(telecom_prefixes[0])},
    {OPERATOR_UNICOM, "unicom", unicom_prefixes,
     sizeof(unicom_prefixes) / sizeof(unicom_prefixes[0])},
    {OPERATOR_MOBILE, "mobile", mobile_prefixes,
     sizeof(mobile_prefixes) / sizeof(mobile_prefixes[0])},
    {OPERATOR_BROADNET, "broadnet", broadnet_prefixes,
     sizeof(broadnet_prefixes) / sizeof(broadnet_prefixes[0])}
};

#define ENTRY_COUNT (sizeof(entries) / sizeof(entries[0]))

/* Preserve the operators already supported before this change. */
static int enabled[OPERATOR_BROADNET + 1] = {
    [OPERATOR_TELECOM] = 1, [OPERATOR_UNICOM] = 1
};

static int has_prefix(const char *imsi, const char *const *list, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++)
        if (!strncmp(imsi, list[i], 5)) return 1;
    return 0;
}

/* 按逗号/空格分隔的列表里查找完整名字，避免子串误匹配 */
static int has_token(const char *list, const char *name)
{
    size_t n;
    const char *p = list;
    if (!list || !name || !name[0]) return 0;
    n = strlen(name);
    while ((p = strstr(p, name)) != NULL) {
        char before = p == list ? ',' : p[-1];
        char after = p[n];
        int before_ok = before == ',' || before == ' ' || before == '\t';
        int after_ok = after == 0 || after == ',' || after == ' ' ||
                       after == '\t' || after == '\r' || after == '\n';
        if (before_ok && after_ok) return 1;
        p += n;
    }
    return 0;
}

enum operator_kind operator_kind_for_imsi(const char *imsi)
{
    size_t i;
    if (!imsi || strlen(imsi) != 15) return OPERATOR_NONE;
    for (i = 0; i < ENTRY_COUNT; i++)
        if (has_prefix(imsi, entries[i].prefixes, entries[i].count))
            return entries[i].kind;
    return OPERATOR_NONE;
}

int operator_supported_imsi(const char *imsi)
{
    enum operator_kind kind = operator_kind_for_imsi(imsi);
    return kind != OPERATOR_NONE && operator_enabled(kind);
}

const char *operator_kind_name(enum operator_kind kind)
{
    switch (kind) {
    case OPERATOR_TELECOM: return "telecom";
    case OPERATOR_UNICOM: return "unicom";
    case OPERATOR_MOBILE: return "mobile";
    case OPERATOR_BROADNET: return "broadnet";
    default: return "unknown";
    }
}

const char *operator_default_plmn(enum operator_kind kind)
{
    switch (kind) {
    case OPERATOR_UNICOM: return "46001";
    case OPERATOR_MOBILE: return "46000";
    case OPERATOR_BROADNET: return "46015";
    default: return "46011";
    }
}

int operator_kind_client_flow(enum operator_kind kind)
{
    return kind != OPERATOR_NONE && kind != OPERATOR_TELECOM;
}

int operator_enabled(enum operator_kind kind)
{
    if (kind <= OPERATOR_NONE || kind > OPERATOR_BROADNET) return 0;
    return enabled[kind];
}

void operator_configure(const char *operators)
{
    size_t i;
    int matched = 0;
    memset(enabled, 0, sizeof(enabled));
    if (operators) {
        for (i = 0; i < ENTRY_COUNT; i++) {
            if (has_token(operators, entries[i].name)) {
                enabled[entries[i].kind] = 1;
                matched = 1;
            }
        }
    }
    if (!matched) {
        enabled[OPERATOR_TELECOM] = 1;
        enabled[OPERATOR_UNICOM] = 1;
    }
}

void operator_enabled_text(char *out, size_t capacity)
{
    size_t used = 0, i;
    if (!out || !capacity) return;
    out[0] = 0;
    for (i = 0; i < ENTRY_COUNT; i++) {
        if (!enabled[entries[i].kind]) continue;
        if (used && used + 1 < capacity) out[used++] = '+';
        if (used + strlen(entries[i].name) >= capacity) break;
        snprintf(out + used, capacity - used, "%s", entries[i].name);
        used += strlen(entries[i].name);
    }
    if (used < capacity) out[used] = 0;
}

void operator_load_config(const char *path)
{
    char line[256];
    FILE *file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        if (!strncmp(line, "operators=", 10)) {
            operator_configure(line + 10);
            break;
        }
    }
    fclose(file);
}
