#ifndef OPERATOR_PLMN_H
#define OPERATOR_PLMN_H

#include <stddef.h>

enum operator_kind {
    OPERATOR_NONE = 0,
    OPERATOR_TELECOM,
    OPERATOR_UNICOM,
    OPERATOR_MOBILE,
    OPERATOR_BROADNET
};

/* 哪些运营商走 IMS 由 smsims.conf 的 operators= 决定；缺省仅电信 */
int operator_supported_imsi(const char *imsi);
enum operator_kind operator_kind_for_imsi(const char *imsi);
const char *operator_kind_name(enum operator_kind kind);
const char *operator_default_plmn(enum operator_kind kind);
/* 电信沿用原厂回包路径；联通/移动/广电走纯 IMS 客户端流 */
int operator_kind_client_flow(enum operator_kind kind);
int operator_enabled(enum operator_kind kind);
void operator_configure(const char *operators);
/* 生成 "telecom+unicom+mobile+broadnet" 形式的启用列表，用于日志 */
void operator_enabled_text(char *out, size_t capacity);

/* 读取配置文件（key=value 逐行），失败时保持默认（仅电信） */
void operator_load_config(const char *path);

#endif
