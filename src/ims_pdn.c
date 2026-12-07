#define _POSIX_C_SOURCE 200809L
#include "ims_pdn.h"
#include "ims_activate.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static time_t next_activation, activation_started;
static int activation_queue = -1, activation_event;

static time_t uptime_seconds(void)
{
    struct timespec ts;
    return clock_gettime(CLOCK_MONOTONIC, &ts) ? -1 : ts.tv_sec;
}

/* 记录 PDP 探测/激活失败时的 AT 原始回复，定位开机阶段失败原因 */
static void pdn_log(const char *tag, const char *text)
{
    char clean[128], line[256];
    struct tm tmv;
    time_t now = time(NULL);
    size_t i, j = 0;
    int n;

    if (!text) text = "";
    for (i = 0; text[i] && j + 1 < sizeof(clean); i++) {
        char c = text[i];
        if (c == '\r' || c == '\n') c = ' ';
        clean[j++] = c;
    }
    clean[j] = 0;
    localtime_r(&now, &tmv);
    n = snprintf(line, sizeof(line), "%02d:%02d:%02d %s [%s]\n",
                 tmv.tm_hour, tmv.tm_min, tmv.tm_sec, tag, clean);
    if (n > 0) {
        if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
        (void)write(STDERR_FILENO, line, (size_t)n);
    }
}

void ims_pdn_cleanup(void)
{
    if (activation_queue >= 0) ims_activate_end(activation_queue);
    activation_queue = -1;
    activation_event = 0;
}

static int discover(struct at_http *at, struct ims_pdn_info *info)
{
    char states[2048], response[4096], command[32];
    int cid, active, recognized = 0;
    if (at_http_command(at, "AT+CGACT?", states, sizeof(states))) {
        pdn_log("CGACT? failed", states);
        return -1;
    }
    if (!strstr(states, "+CGACT:") || !strstr(states, "OK")) {
        pdn_log("CGACT? bad reply", states);
        return -1;
    }
    for (cid = 1; cid <= 8; cid++) {
        active = modem_context_active(states, cid);
        if (active >= 0) recognized = 1;
        if (active != 1) continue;
        snprintf(command, sizeof(command), "AT+CGCONTRDP=%d", cid);
        if (at_http_command(at, command, response, sizeof(response))) {
            pdn_log("CGCONTRDP failed", response);
            return -1;
        }
        if (!modem_ims_pdn(response, cid, info)) return 0;
        if (modem_context_is_ims(response, cid) != 0) return -1;
    }
    return recognized ? 1 : -1;
}

static int activate_web(struct at_http *at, struct ims_pdn_info *info)
{
    char response[1024];
    if (at_http_command_web(at, "AT+ZPDPACT=0,\"IPV4V6\",\"ims\",0,1,1,0,\"\",\"\",\"\",0,1",
                            response, sizeof(response))) return -1;
    return discover(at, info) == 0 ? 0 : -1;
}

int ims_pdn_acquire(struct at_http *at, struct ims_pdn_info *info)
{
    int i, response, rc = discover(at, info);
    time_t now = uptime_seconds();
    if (now < 0) return -1;
    if (activation_queue < 0) {
        if (rc <= 0) return rc;
        if (now < next_activation) return -1;
        /* 开机阶段模组常未就绪，失败后 20 秒即可再试，缩短注册等待 */
        next_activation = now + 20;
        activation_queue = ims_activate_begin();
        if (activation_queue < 0) return activate_web(at, info);
        activation_started = now;
        activation_event = 0;
    }
    /* 开机阶段 ZPDPACT 回复可能很慢（最长接近 60 秒），窗口放宽到 45 秒 */
    for (i = 0; i < 45; i++) {
        now = uptime_seconds();
        if (now < 0) return -1;
        if (now - activation_started >= 90) {
            ims_pdn_cleanup();
            return activate_web(at, info);
        }
        response = ims_activate_poll(activation_queue);
        if (response == 2) activation_event = 1;
        else if (response != 0) {
            char code[32];
            snprintf(code, sizeof(code), "code=%d", response);
            pdn_log("ZPDPACT result", code);
            ims_pdn_cleanup();
            if (response < 0) return activate_web(at, info);
            return discover(at, info) == 0 ? 0 : -1;
        }
        rc = discover(at, info);
        if (rc < 0) {
            ims_pdn_cleanup();
            return -1;
        }
        if (rc == 0 && activation_event) {
            ims_pdn_cleanup();
            return 0;
        }
        if (i != 44) sleep(1);
    }
    /* 超时没有任何回复：销毁队列，下次重新申请一个新 key（固件服务重启后旧 key 会失效） */
    ims_pdn_cleanup();
    return -1;
}

int ims_pdn_local_interface(struct ims_pdn_info *info, FILE *interfaces)
{
    char line[256], hex[33], name[16], chosen[16];
    unsigned int index, prefix, scope, flags, value;
    unsigned char address[16], found[16];
    int matches = 0, i;
    snprintf(chosen, sizeof(chosen), "wan%d", info->cid);
    while (fgets(line, sizeof(line), interfaces)) {
        if (sscanf(line, "%32s %x %x %x %x %15s", hex, &index, &prefix, &scope, &flags, name) != 6 ||
            strlen(hex) != 32 || scope != 0 || strcmp(chosen, name)) continue;
        for (i = 0; i < 16; i++) {
            if (sscanf(hex + i * 2, "%2x", &value) != 1) break;
            address[i] = (unsigned char)value;
        }
        if (i != 16) continue;
        if (matches && memcmp(found, address, 16)) return -1;
        memcpy(found, address, 16); matches = 1;
    }
    if (!matches) return -1;
    memcpy(info->address, found, 16); strcpy(info->interface, chosen);
    return 0;
}
