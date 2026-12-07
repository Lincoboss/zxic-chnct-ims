#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "ims_runtime.h"
#include "ims_identity.h"
#include "ims_pdn.h"
#include "ims_registration.h"
#include "ims_socket.h"
#include "operator_plmn.h"
#include "sip_transaction.h"
#include "sms_api.h"
#include "sms_incoming.h"
#include "sms_store.h"
#include "webpatch.h"
#include "sms_submit.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define REPORT_QUEUE_SIZE 4
#define IMS_LOG_PATH "/tmp/zxct-ims.log"
#define SMS_SUBMIT_REPORT_TIMEOUT_MS 60000

/* 每条日志带本机时间，便于判断注册各阶段耗时 */
static void log_line(const char *message)
{
    char buf[384];
    struct tm tmv;
    time_t now = time(NULL);
    int n;

    localtime_r(&now, &tmv);
    n = snprintf(buf, sizeof(buf), "%02d:%02d:%02d %s",
                 tmv.tm_hour, tmv.tm_min, tmv.tm_sec, message);
    if (n > 0) {
        if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
        (void)write(STDERR_FILENO, buf, (size_t)n);
    }
}

#define LOG(message) log_line(message)

static void log_printf(const char *format, ...)
{
    char buffer[384];
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (n > 0) log_line(buffer);
}

static void log_errno(const char *stage)
{
    char line[128];
    int n = snprintf(line, sizeof(line), "%s: errno %d.\n", stage, errno);
    if (n > 0 && (size_t)n < sizeof(line)) (void)write(STDERR_FILENO, line, (size_t)n);
}

static volatile sig_atomic_t stopping;
static int background;

static void update_status(const char *value)
{
    int fd;
    if (!background) return;
    fd = open("/tmp/zxct-ims.status", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) { (void)write(fd, value, strlen(value)); close(fd); }
}

static void stop_handler(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

struct report_slot {
    char packet[4096], fallback_packet[4096], call_id[64], fallback_call_id[64];
    char transaction_key[1024], sip_response[2048];
    size_t length, fallback_length, sip_response_length;
    enum ims_flow incoming_flow;
    int fallback_active, response_legacy;
    struct sip_transaction transaction;
    int active;
};

/* One mobile-originated SMS (possibly several segments, sent in order). */
struct mo_slot {
    struct sms_submit_segment segments[SMS_SUBMIT_MAX_SEGMENTS];
    char packet[4096], call_id[64], number[32];
    size_t length;
    unsigned int rp_reference, current_reference;
    sqlite3_int64 db_id;
    struct sip_transaction transaction;
    uint64_t report_deadline;
    int count, index, ucs2, active;
};

struct runtime {
    struct at_http *at;
    struct usim usim;
    struct ims_identity identity;
    struct ims_pdn_info pdn;
    struct ims_registration registration;
    struct sip_transaction register_transaction;
    struct report_slot reports[REPORT_QUEUE_SIZE];
    struct mo_slot mo;
    struct sms_incoming_result incoming;
    sqlite3 *db;
    char local_address[INET6_ADDRSTRLEN], register_uri[300];
    char call_id[64], tag[64], branch[96], cnonce[64], contact_user[32];
    char smsc[32], smsc_uri[300], contact[128];
    char outgoing[4096];
    unsigned char incoming_packet[4096];
    size_t outgoing_length;
    uint32_t serial, register_cseq, mo_cseq;
    uint16_t client_port, server_port;
    unsigned int queue_head, queue_count, pcscf_index;
    int udp_fd, esp_fd, register_active, register_protected, sms_legacy;
    enum operator_kind kind;
    int api_fd, registered, webinject, reregister;
    unsigned int api_auth_failures;
    uint64_t api_auth_retry_at;
    unsigned short api_port;
    char api_token[65], web_js[256];
};

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static int random_values(void *out, size_t length)
{
    unsigned char *p = out;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) { log_errno("Random source failed"); return -1; }
    while (length) {
        ssize_t n = read(fd, p, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return -1; }
        p += n; length -= (size_t)n;
    }
    close(fd);
    return 0;
}

static int open_bootstrap(struct runtime *r, unsigned int *port)
{
    struct sockaddr_in6 local, remote;
    socklen_t size = sizeof(local);
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) { log_errno("IMS UDP socket failed"); return -1; }
    memset(&local, 0, sizeof(local)); local.sin6_family = AF_INET6;
    memcpy(&local.sin6_addr, r->pdn.address, 16);
    memset(&remote, 0, sizeof(remote)); remote.sin6_family = AF_INET6;
    remote.sin6_port = htons(5060); memcpy(&remote.sin6_addr, r->pdn.pcscf[r->pcscf_index], 16);
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, r->pdn.interface, strlen(r->pdn.interface) + 1)) {
        log_errno("IMS interface binding failed"); close(fd); return -1;
    }
    if (bind(fd, (struct sockaddr *)&local, sizeof(local))) {
        log_errno("IMS source binding failed"); close(fd); return -1;
    }
    if (connect(fd, (struct sockaddr *)&remote, sizeof(remote))) {
        log_errno("IMS UDP connect failed"); close(fd); return -1;
    }
    if (getsockname(fd, (struct sockaddr *)&local, &size)) {
        log_errno("IMS local endpoint query failed"); close(fd); return -1;
    }
    *port = ntohs(local.sin6_port);
    return fd;
}

static int authenticate(void *context, const unsigned char rand[16],
                        const unsigned char autn[16], struct usim_aka_result *result)
{
    return usim_authenticate(context, rand, autn, result);
}

static int begin_registration(struct runtime *r)
{
    struct ims_register_request req;
    uint32_t random[6];
    unsigned int port;
    r->registered = 0;
    if (random_values(random, sizeof(random)) ||
        !inet_ntop(AF_INET6, r->pdn.address, r->local_address, sizeof(r->local_address))) return -1;
    r->udp_fd = open_bootstrap(r, &port);
    if (r->udp_fd < 0) return -1;
    snprintf(r->register_uri, sizeof(r->register_uri), "sip:%s", r->identity.domain);
    if (!r->contact_user[0]) {
        snprintf(r->call_id, sizeof(r->call_id), "%08x%08x", random[0], random[1]);
        snprintf(r->tag, sizeof(r->tag), "%08x", random[2]);
        snprintf(r->contact_user, sizeof(r->contact_user), "%08x", random[1]);
        r->client_port = (uint16_t)(10000 + random[2] % 50000);
        r->server_port = (uint16_t)(10000 + random[3] % 50000);
        if (r->client_port == r->server_port) r->server_port++;
    }
    if (r->register_cseq >= 0x7ffffffeU) return -1;
    snprintf(r->branch, sizeof(r->branch), "z9hG4bK%08x%08x", random[3], random[4]);
    snprintf(r->cnonce, sizeof(r->cnonce), "%08x%08x", random[4], random[5]);
    memset(&req, 0, sizeof(req));
    req.private_identity = r->identity.private_identity; req.public_identity = r->identity.public_identity;
    req.realm = r->identity.domain; req.register_uri = r->register_uri;
    req.contact_user = r->contact_user; req.local_address = r->local_address;
    req.call_id = r->call_id; req.from_tag = r->tag; req.branch = r->branch;
    req.via_port = req.contact_port = port; req.expires = 3600; req.cseq = ++r->register_cseq;
    req.cnonce = r->cnonce; req.nonce_count = 1;
    req.security.spi_client = random[0] < 256 ? random[0] + 256 : random[0];
    req.security.spi_server = random[1] < 256 ? random[1] + 256 : random[1];
    if (req.security.spi_client == req.security.spi_server)
        req.security.spi_server = req.security.spi_client == 0xffffffffU ? req.security.spi_client - 1 : req.security.spi_client + 1;
    req.security.port_client = r->client_port; req.security.port_server = r->server_port;
    if (ims_registration_init(&r->registration, &req, r->pdn.address, r->pdn.pcscf[r->pcscf_index]) ||
        ims_registration_begin(&r->registration, r->outgoing, sizeof(r->outgoing), &r->outgoing_length)) return -1;
    sip_tx_start(&r->register_transaction, monotonic_ms());
    r->register_active = 1; r->register_protected = 0;
    return 0;
}

static int send_register(struct runtime *r)
{
    if (r->register_protected)
        return ims_socket_send(r->esp_fd, &r->registration.transport, IMS_FLOW_CLIENT,
                               r->outgoing, r->outgoing_length);
    return send(r->udp_fd, r->outgoing, r->outgoing_length, 0) == (ssize_t)r->outgoing_length ? 0 : -1;
}

static void trim(char *s)
{
    char *start = s;
    size_t length;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') start++;
    length = strlen(start);
    while (length && (start[length - 1] == ' ' || start[length - 1] == '\t' ||
                      start[length - 1] == '\r' || start[length - 1] == '\n')) length--;
    memmove(s, start, length);
    s[length] = 0;
}

static int valid_smsc(const char *s)
{
    size_t i = 0, length = strlen(s);
    if (length < 3 || length >= 24) return 0;
    if (s[0] == '+') i = 1;
    for (; i < length; i++)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

static int nv_smsc(const char *tool, char *out, size_t capacity)
{
    char command[128], line[128];
    FILE *pipe;
    snprintf(command, sizeof(command), "%s get sms_center_num 2>/dev/null", tool);
    pipe = popen(command, "r");
    if (!pipe) return -1;
    if (!fgets(line, sizeof(line), pipe)) { pclose(pipe); return -1; }
    pclose(pipe);
    trim(line);
    if (!valid_smsc(line) || strlen(line) >= capacity) return -1;
    snprintf(out, capacity, "%s", line);
    return 0;
}

/* 从 NV 重新读取短信中心号码；开机早期 nv 服务可能还没就绪，因此允许稍后重试 */
static int reload_nv_smsc(struct runtime *r)
{
    char value[32];
    value[0] = 0;
    if (nv_smsc("/bin/nv", value, sizeof(value)))
        (void)nv_smsc("/sbin/nv", value, sizeof(value));
    if (!value[0]) return -1;
    snprintf(r->smsc, sizeof(r->smsc), "%s", value);
    return 0;
}

static int parse_csca(const char *response, char smsc[32])
{
    const char *line = strstr(response, "+CSCA:");
    char number[24];
    unsigned int type;
    if (!line || sscanf(line + 6, " \"%23[+0-9]\" , %u", number, &type) != 2 ||
        !valid_smsc(number)) return -1;
    snprintf(smsc, 32, "%s%s", type == 145 && number[0] != '+' ? "+" : "", number);
    return 0;
}

static void load_modem_smsc(struct runtime *r)
{
    char response[256];
    int previous_failure = r->at->failed;
    if (r->smsc[0] || !reload_nv_smsc(r)) return;
    if (!at_http_command(r->at, "AT+CSCA?", response, sizeof(response)) &&
        !parse_csca(response, r->smsc)) LOG("SMS service centre loaded from modem.\n");
    r->at->failed = previous_failure;
}

static void load_smsc(struct runtime *r)
{
    char line[256];
    FILE *file = fopen("/mnt/userdata/smsims/smsims.conf", "r");
    if (file) {
        while (fgets(line, sizeof(line), file)) {
            if (!strncmp(line, "smsc=", 5)) {
                trim(line + 5);
                if (valid_smsc(line + 5) && strlen(line + 5) < sizeof(r->smsc))
                    snprintf(r->smsc, sizeof(r->smsc), "%s", line + 5);
                break;
            }
        }
        fclose(file);
    }
    if (!r->smsc[0]) (void)reload_nv_smsc(r);
    if (!r->smsc[0]) LOG("No SMS service centre in config or NV; will query the modem.\n");
}

static void build_contact(struct runtime *r)
{
    if (r->contact[0]) return;
    snprintf(r->contact, sizeof(r->contact), "<sip:%s@[%s]:%u>;+g.3gpp.smsip",
             r->contact_user, r->local_address,
             r->registration.request.security.port_server);
}

/* Store numbers the way the device UI shows them (no +86 for CN mobiles). */
static void display_number(const char *number, char *out, size_t capacity)
{
    const char *p = number;
    size_t length;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '+') p++;
    length = strlen(p);
    if (length == 13 && p[0] == '8' && p[1] == '6' && p[2] == '1') p += 2;
    snprintf(out, capacity, "%s", p);
}

static int mo_send_segment(struct runtime *r)
{
    struct sms_message_request request;
    struct sip_slice verify = {r->registration.security_verify, r->registration.verify.length};
    struct sip_slice route = {r->registration.service_route, strlen(r->registration.service_route)};
    char tag[64], branch[96], call_id[64];
    r->serial++;
    r->mo_cseq++;
    snprintf(call_id, sizeof(call_id), "%.16s-m%u", r->call_id, r->serial);
    snprintf(tag, sizeof(tag), "%.8s-m%u", r->tag, r->serial);
    snprintf(branch, sizeof(branch), "%.23s-m%u", r->branch, r->serial);
    memset(&request, 0, sizeof(request));
    request.target = r->smsc_uri;
    request.identity = r->registration.associated_uri[0] ?
                       r->registration.associated_uri : r->identity.public_identity;
    request.contact = r->contact; request.local_address = r->local_address;
    request.call_id = call_id; request.tag = tag; request.branch = branch;
    request.local_port = r->registration.request.security.port_server;
    request.cseq = r->mo_cseq;
    request.security_verify = &verify;
    if (route.length) request.service_route = &route;
    if (sms_message_build(&request, r->mo.segments[r->mo.index].data,
                          r->mo.segments[r->mo.index].length, r->mo.packet,
                          sizeof(r->mo.packet), &r->mo.length)) {
        LOG("IMS SMS: cannot build the MESSAGE.\n");
        return -1;
    }
    {
        int fd = open("/tmp/zxct-ims.mo", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) { (void)write(fd, r->mo.packet, r->mo.length); close(fd); }
    }
    memcpy(r->mo.call_id, call_id, strlen(call_id) + 1);
    r->mo.current_reference = (r->mo.rp_reference + (unsigned int)r->mo.index) & 0xff;
    r->mo.report_deadline = 0;
    sip_tx_start(&r->mo.transaction, monotonic_ms());
    log_printf("IMS SMS segment %d/%d to %s (ref=%u).\n", r->mo.index + 1,
               r->mo.count, r->mo.number, r->mo.current_reference);
    return 0;
}

static void mo_finish(struct runtime *r, int sent)
{
    if (r->mo.db_id &&
        sms_store_outgoing_tag(r->db, r->mo.db_id, sent ? "2" : "3") != SQLITE_OK)
        LOG("Cannot save IMS SMS result.\n");
    r->mo.active = 0;
}

static int mo_start(struct runtime *r, const char *number, const char *text)
{
    unsigned char random[2];
    char reference[8], shown[32];
    int rc;
    if (!r->smsc[0] && !reload_nv_smsc(r))
        log_printf("SMS service centre loaded: %s\n", r->smsc);
    if (!r->smsc[0]) { LOG("IMS SMS: no service centre configured.\n"); return -1; }
    snprintf(r->smsc_uri, sizeof(r->smsc_uri), "sip:%s@%s", r->smsc, r->identity.domain);
    build_contact(r);
    if (random_values(random, sizeof(random))) return -1;
    rc = sms_encode_submit(r->smsc, number, text, random[0], random[1],
                           r->mo.segments, SMS_SUBMIT_MAX_SEGMENTS,
                           &r->mo.count, &r->mo.ucs2);
    if (rc == -2) {
        log_printf("IMS SMS to %s is too long (max %d segments).\n",
                   number, SMS_SUBMIT_MAX_SEGMENTS);
        return -1;
    }
    if (rc) { log_printf("IMS SMS to %s: invalid number or text.\n", number); return -1; }
    snprintf(r->mo.number, sizeof(r->mo.number), "%s", number);
    r->mo.rp_reference = random[0];
    r->mo.index = 0;
    snprintf(reference, sizeof(reference), "%u", (unsigned int)random[0]);
    display_number(number, shown, sizeof(shown));
    r->mo.db_id = sms_store_outgoing(r->db, shown, text, reference,
                                     (sqlite3_int64)time(NULL));
    if (!r->mo.db_id) return -1;
    r->mo.active = 1;
    log_printf("IMS SMS to %s queued (%d segment(s), %s).\n", number,
               r->mo.count, r->mo.ucs2 ? "UCS2" : "GSM7");
    if (!mo_send_segment(r)) return 0;
    mo_finish(r, 0);
    return -1;
}

static int mo_tick(struct runtime *r, uint64_t now)
{
    enum sip_tx_action action;
    if (!r->mo.active) return 0;
    if (r->mo.report_deadline) {
        if (now >= r->mo.report_deadline) {
            LOG("IMS SMS submit report timed out.\n");
            mo_finish(r, 0);
        }
        return 0;
    }
    action = sip_tx_poll(&r->mo.transaction, now);
    if (action == SIP_TX_SEND &&
        ims_socket_send(r->esp_fd, &r->registration.transport, IMS_FLOW_CLIENT,
                        r->mo.packet, r->mo.length)) return -1;
    if (action == SIP_TX_TIMEOUT) {
        log_printf("IMS SMS segment %d/%d: no response.\n",
                   r->mo.index + 1, r->mo.count);
        mo_finish(r, 0);
    }
    return 0;
}

static int mo_response(struct runtime *r, const struct sip_message *message)
{
    const struct sip_slice *id, *cseq;
    const char *line = message->start_line.data;
    unsigned int status;
    size_t i;
    if (!r->mo.active) return 0;
    if (message->start_line.length < 12 || memcmp(line, "SIP/2.0 ", 8)) return 0;
    id = sip_header_get(message, "call-id");
    if (!id || id->length != strlen(r->mo.call_id) ||
        memcmp(id->data, r->mo.call_id, id->length)) return 0;
    cseq = sip_header_get(message, "cseq");
    if (!cseq || cseq->length < 7 || memcmp(cseq->data + cseq->length - 7, "MESSAGE", 7))
        return 0;
    if (line[8] < '1' || line[8] > '6' || line[9] < '0' || line[9] > '9' ||
        line[10] < '0' || line[10] > '9') return 0;
    if (r->mo.report_deadline) return 1;
    status = (unsigned int)(line[8] - '0') * 100 + (unsigned int)(line[9] - '0') * 10 +
             (unsigned int)(line[10] - '0');
    sip_tx_response(&r->mo.transaction, status, monotonic_ms());
    if (status < 200) return 1;
    if (status < 300) {
        r->mo.report_deadline = monotonic_ms() + SMS_SUBMIT_REPORT_TIMEOUT_MS;
    } else {
        log_printf("IMS SMS segment %d/%d rejected (%.3s).\n",
                   r->mo.index + 1, r->mo.count, line + 8);
        for (i = 0; i < message->header_count && i < 24; i++) {
            const struct sip_header *h = &message->headers[i];
            log_printf("  %.*s: %.*s\n", (int)(h->name.length > 40 ? 40 : h->name.length),
                       h->name.data, (int)(h->value.length > 200 ? 200 : h->value.length),
                       h->value.data);
        }
        mo_finish(r, 0);
    }
    return 1;
}

static void plmn_text(const struct runtime *r, char *out, size_t capacity)
{
    const char *mcc = strstr(r->identity.domain, "mcc");
    const char *mnc = strstr(r->identity.domain, "mnc");
    char mcc_digits[4] = "", mnc_digits[4] = "";
    size_t i;
    if (mcc && mnc && strlen(mcc) >= 6 && strlen(mnc) >= 6) {
        for (i = 0; i < 3 && mcc[3 + i] >= '0' && mcc[3 + i] <= '9'; i++)
            mcc_digits[i] = mcc[3 + i];
        mcc_digits[i] = 0;
        for (i = 0; i < 3 && mnc[3 + i] >= '0' && mnc[3 + i] <= '9'; i++)
            mnc_digits[i] = mnc[3 + i];
        mnc_digits[i] = 0;
        if (mcc_digits[0] && mnc_digits[0]) {
            if (mnc_digits[0] == '0') memmove(mnc_digits, mnc_digits + 1, strlen(mnc_digits));
            snprintf(out, capacity, "%s%s", mcc_digits, mnc_digits);
            return;
        }
    }
    snprintf(out, capacity, "%s", operator_default_plmn(r->kind));
}

static void api_status(void *context, char *json, size_t capacity)
{
    struct runtime *r = context;
    char plmn[16];
    int use_ims = r->registered && r->smsc[0] && operator_enabled(r->kind);
    plmn_text(r, plmn, sizeof(plmn));
    snprintf(json, capacity,
             "{\"operator\":\"%s\",\"mccmnc\":\"%s\",\"ims_registered\":%s,"
             "\"use_ims\":%s,\"max_segments\":%d,"
             "\"limits\":{\"gsm7\":%d,\"ucs2\":%d}}",
             operator_kind_name(r->kind), plmn,
             r->registered ? "true" : "false", use_ims ? "true" : "false",
             SMS_SUBMIT_MAX_SEGMENTS, SMS_SUBMIT_MAX_SEGMENTS * 153,
             SMS_SUBMIT_MAX_SEGMENTS * 67);
}

static int api_authorize(void *context, const char *password)
{
    struct runtime *r = context;
    struct at_http web = {.address = r->at->address, .interface = r->at->interface};
    uint64_t now = monotonic_ms();
    FILE *nv;
    char stored[256] = "";
    int ok = 0;
    if (now < r->api_auth_retry_at) return 0;
    nv = popen("nv get admin_Password", "r");
    if (nv) {
        if (fgets(stored, sizeof(stored), nv)) {
            stored[strcspn(stored, "\r\n")] = 0;
            if (strlen(stored) == 64 &&
                strspn(stored, "0123456789abcdefABCDEF") == 64) {
                /* The firmware must verify its own password hash. */
                if (strlen(password) != 64 ||
                    strspn(password, "0123456789abcdefABCDEF") != 64)
                    ok = !at_http_web_login(&web, password);
            } else {
                ok = *stored && !strcmp(stored, password);
            }
        }
        pclose(nv);
    }
    memset(stored, 0, sizeof(stored));
    memset(&web, 0, sizeof(web));
    if (ok) r->api_auth_failures = 0;
    else if (++r->api_auth_failures >= 5) {
        r->api_auth_failures = 0;
        r->api_auth_retry_at = now + 300000;
    }
    return ok;
}

static int api_send(void *context, const char *number, const char *text,
                    char *json, size_t capacity)
{
    struct runtime *r = context;
    if (!r->registered || (!r->smsc[0] && reload_nv_smsc(r))) {
        snprintf(json, capacity, "{\"error\":\"not_registered\"}");
        return 409;
    }
    if (r->mo.active) {
        snprintf(json, capacity, "{\"error\":\"busy\"}");
        return 409;
    }
    if (!number[0] || !text[0] || strlen(number) + 1 > sizeof(r->mo.number) ||
        strlen(text) >= 4096) {
        snprintf(json, capacity, "{\"error\":\"invalid_request\"}");
        return 400;
    }
    if (mo_start(r, number, text)) {
        snprintf(json, capacity, "{\"error\":\"send_failed\"}");
        return 400;
    }
    snprintf(json, capacity, "{\"id\":%lld,\"segments\":%d,\"state\":\"sending\"}",
             (long long)r->mo.db_id, r->mo.count);
    return 200;
}

static int api_query(void *context, long long id, char *json, size_t capacity)
{
    struct runtime *r = context;
    char tag[8];
    if (id <= 0 || !r->db) {
        snprintf(json, capacity, "{\"error\":\"not_found\"}");
        return 404;
    }
    if (r->mo.db_id == id && r->mo.active) {
        snprintf(json, capacity,
                 "{\"state\":\"sending\",\"segments\":%d,\"sent_segments\":%d}",
                 r->mo.count, r->mo.index);
        return 200;
    }
    if (sms_store_tag(r->db, (sqlite3_int64)id, tag, sizeof(tag))) {
        snprintf(json, capacity, "{\"error\":\"not_found\"}");
        return 404;
    }
    if (!strcmp(tag, "2")) snprintf(json, capacity, "{\"state\":\"sent\"}");
    else if (!strcmp(tag, "3") || !strcmp(tag, "0"))
        snprintf(json, capacity, "{\"state\":\"failed\"}");
    else {
        snprintf(json, capacity, "{\"error\":\"not_found\"}");
        return 404;
    }
    return 200;
}

static int api_reregister(void *context, char *json, size_t capacity)
{
    struct runtime *r = context;
    if (r->mo.active) {
        snprintf(json, capacity, "{\"error\":\"busy\"}");
        return 409;
    }
    r->reregister = 1;
    snprintf(json, capacity, "{\"state\":\"reregistering\"}");
    return 200;
}

/* A submit report (RP-ACK or RP-ERROR) for an earlier MESSAGE. */
static int submit_report(struct runtime *r, const struct sip_message *message, enum ims_flow flow)
{
    static const char sms_type[] = "application/vnd.3gpp.sms";
    const unsigned char *rp = (const unsigned char *)message->body.data;
    const struct sip_slice *content_type = sip_header_get(message, "content-type");
    const struct sip_slice *in_reply_to;
    enum ims_flow response_flow = IMS_FLOW_CLIENT;
    char response[2048];
    size_t response_length = 0;
    unsigned int type, reference;
    if (message->body.length < 2 || !content_type ||
        content_type->length < sizeof(sms_type) - 1 ||
        strncasecmp(content_type->data, sms_type, sizeof(sms_type) - 1) ||
        (content_type->length > sizeof(sms_type) - 1 &&
         content_type->data[sizeof(sms_type) - 1] != ';')) return 0;
    type = rp[0] & 7;
    if (type != 3 && type != 5) return 0;
    reference = rp[1];
    if (!sip_reply_ok(message, r->tag, response, sizeof(response), &response_length)) {
        if (r->sms_legacy) response_flow = flow;
        if (ims_socket_send(r->esp_fd, &r->registration.transport, response_flow,
                            response, response_length) && response_flow != flow)
            (void)ims_socket_send(r->esp_fd, &r->registration.transport, flow,
                                  response, response_length);
    }
    in_reply_to = sip_header_get(message, "in-reply-to");
    if (!r->mo.active || reference != r->mo.current_reference ||
        (in_reply_to && (in_reply_to->length != strlen(r->mo.call_id) ||
         memcmp(in_reply_to->data, r->mo.call_id, in_reply_to->length)))) return 1;
    if (type == 5) {
        unsigned int cause = message->body.length > 3 ? rp[3] : 0;
        log_printf("IMS SMS submit report: RP-ERROR (ref=%u, cause=%u).\n", reference, cause);
        mo_finish(r, 0);
    } else {
        log_printf("IMS SMS submit report: RP-ACK (ref=%u).\n", reference);
        if (++r->mo.index == r->mo.count) mo_finish(r, 1);
        else if (mo_send_segment(r)) mo_finish(r, 0);
    }
    return 1;
}

/* Fetch one line from the debug sending queue; returns 1 when a line was read. */
static int outbox_next(char *number, size_t number_capacity,
                       char *text, size_t text_capacity)
{
    char buffer[4096], *line, *end, *tab, *rest;
    ssize_t n;
    size_t keep, number_length, text_length;
    int fd = open(SMS_SUBMIT_OUTBOX, O_RDWR);
    if (fd < 0) return 0;
    n = read(fd, buffer, sizeof(buffer) - 1);
    if (n <= 0) { close(fd); if (!n) unlink(SMS_SUBMIT_OUTBOX); return 0; }
    buffer[n] = 0;
    line = buffer;
    while (*line == '\n' || *line == '\r') line++;
    if (!*line) { close(fd); unlink(SMS_SUBMIT_OUTBOX); return 0; }
    end = strpbrk(line, "\r\n");
    if (end) {
        *end = 0; rest = end + 1;
        while (*rest == '\n' || *rest == '\r') rest++;
    } else rest = line + strlen(line);
    keep = strlen(rest);
    if (keep && lseek(fd, 0, SEEK_SET) >= 0) {
        size_t left = keep;
        const char *p = rest;
        while (left) {
            ssize_t written = write(fd, p, left);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) break;
            p += written; left -= (size_t)written;
        }
    }
    (void)ftruncate(fd, (off_t)keep);
    close(fd);
    tab = strchr(line, '\t');
    if (!tab) return -1;
    *tab = 0;
    number_length = strlen(line); text_length = strlen(tab + 1);
    if (!number_length || !text_length || number_length >= number_capacity ||
        text_length >= text_capacity) return -1;
    memcpy(number, line, number_length + 1);
    memcpy(text, tab + 1, text_length + 1);
    return 1;
}

static int report_fallback(struct runtime *r, struct report_slot *slot)
{
    if (!slot->fallback_length || slot->fallback_active) return 0;
    if (!slot->response_legacy && slot->incoming_flow != IMS_FLOW_CLIENT) {
        if (ims_socket_send(r->esp_fd, &r->registration.transport, slot->incoming_flow,
                            slot->sip_response, slot->sip_response_length)) return -1;
        slot->response_legacy = 1;
    }
    memcpy(slot->packet, slot->fallback_packet, slot->fallback_length);
    slot->length = slot->fallback_length;
    memcpy(slot->call_id, slot->fallback_call_id, strlen(slot->fallback_call_id) + 1);
    slot->fallback_active = 1;
    sip_tx_start(&slot->transaction, monotonic_ms());
    LOG("IMS SMS report: trying original path.\n");
    return 1;
}

static int report_response(struct runtime *r, const struct sip_message *message)
{
    struct report_slot *slot;
    const struct sip_slice *id, *cseq;
    const char *line = message->start_line.data;
    if (!r->queue_count || message->start_line.length < 12 || memcmp(line, "SIP/2.0 ", 8)) return 0;
    slot = &r->reports[r->queue_head];
    id = sip_header_get(message, "call-id"); cseq = sip_header_get(message, "cseq");
    if (!id || id->length != strlen(slot->call_id) || memcmp(id->data, slot->call_id, id->length) ||
        !cseq || cseq->length != 9 || memcmp(cseq->data, "1 MESSAGE", 9)) return 0;
    if (line[8] == '1') return 1;
    if (line[8] != '2') {
        int fallback = report_fallback(r, slot);
        if (fallback) return fallback;
        LOG("IMS SMS report rejected.\n");
    } else if (slot->fallback_active) {
        r->sms_legacy = 1;
        LOG("IMS SMS original path accepted.\n");
    }
    memset(slot, 0, sizeof(*slot));
    r->queue_head = (r->queue_head + 1) % REPORT_QUEUE_SIZE; r->queue_count--;
    return 1;
}

static int receive_sms(struct runtime *r, const unsigned char *data, size_t length,
                       const struct sip_message *message, enum ims_flow flow)
{
    struct report_slot *slot;
    struct sms_report_request request;
    struct sip_slice verify = {r->registration.security_verify, r->registration.verify.length};
    struct sip_slice route = {r->registration.service_route, strlen(r->registration.service_route)};
    char tag[64], branch[96], fallback_branch[96], target[512], transaction_key[1024];
    struct sip_message report_message;
    unsigned int index, i;
    if (sip_message_transaction_key(message, transaction_key, sizeof(transaction_key))) return 0;
    for (i = 0; i < r->queue_count; i++) {
        index = (r->queue_head + i) % REPORT_QUEUE_SIZE;
        slot = &r->reports[index];
        if (!strcmp(transaction_key, slot->transaction_key)) {
            enum ims_flow response_flow = IMS_FLOW_CLIENT;
            if (r->sms_legacy || flow != IMS_FLOW_CLIENT) {
                response_flow = flow; slot->response_legacy = 1;
            }
            return ims_socket_send(r->esp_fd, &r->registration.transport, response_flow,
                                   slot->sip_response, slot->sip_response_length);
        }
    }
    if (r->queue_count == REPORT_QUEUE_SIZE) return 0;
    index = (r->queue_head + r->queue_count) % REPORT_QUEUE_SIZE;
    slot = &r->reports[index];
    r->serial++;
    snprintf(slot->call_id, sizeof(slot->call_id), "%.16s-%u", r->call_id, r->serial);
    snprintf(tag, sizeof(tag), "%.8s-%u", r->tag, r->serial);
    snprintf(branch, sizeof(branch), "%.23s-r%u", r->branch, r->serial);
    memset(&request, 0, sizeof(request));
    request.identity = !r->sms_legacy && r->registration.associated_uri[0] ?
                       r->registration.associated_uri : r->identity.public_identity;
    request.local_address = r->local_address;
    request.call_id = slot->call_id; request.tag = tag; request.branch = branch;
    request.local_port = r->registration.request.security.port_server; request.cseq = 1;
    request.security_verify = &verify;
    if (route.length) request.service_route = &route;
    if (sms_incoming_process(r->db, data, length, (sqlite3_int64)time(NULL), r->tag, &request, &r->incoming)) {
        LOG("IMS SMS processing failed.\n"); return 0;
    }
    LOG("IMS SMS stored or duplicate handled.\n");
    slot->incoming_flow = flow;
    if (!r->sms_legacy &&
        !sip_parse(r->incoming.report_message, r->incoming.report_message_length, &report_message) &&
        !sms_report_target(message, target, sizeof(target))) {
        snprintf(slot->fallback_call_id, sizeof(slot->fallback_call_id), "%.16s-%u-f", r->call_id, r->serial);
        snprintf(fallback_branch, sizeof(fallback_branch), "%.23s-r%u-f", r->branch, r->serial);
        request.target = target; request.identity = r->identity.public_identity;
        request.call_id = slot->fallback_call_id; request.branch = fallback_branch;
        request.in_reply_to = sip_header_get(message, "call-id");
        if (sms_report_build(&request, (const unsigned char *)report_message.body.data,
                             report_message.body.length, slot->fallback_packet,
                             sizeof(slot->fallback_packet), &slot->fallback_length)) slot->fallback_length = 0;
    }
    memcpy(slot->packet, r->incoming.report_message, r->incoming.report_message_length);
    memcpy(slot->transaction_key, transaction_key, strlen(transaction_key) + 1);
    memcpy(slot->sip_response, r->incoming.sip_response, r->incoming.sip_response_length);
    slot->length = r->incoming.report_message_length;
    slot->sip_response_length = r->incoming.sip_response_length;
    slot->active = 0; r->queue_count++;
    if (ims_socket_send(r->esp_fd, &r->registration.transport,
                        r->sms_legacy ? flow : IMS_FLOW_CLIENT,
                        r->incoming.sip_response, r->incoming.sip_response_length)) {
        if (r->sms_legacy || flow == IMS_FLOW_CLIENT ||
            ims_socket_send(r->esp_fd, &r->registration.transport, flow,
                            r->incoming.sip_response, r->incoming.sip_response_length)) return -1;
        slot->response_legacy = 1;
    }
    return 0;
}

static int process_message(struct runtime *r, const unsigned char *data, size_t length,
                           int protected_transport, enum ims_flow flow)
{
    struct sip_message message;
    enum ims_reg_event event;
    int report;
    if (sip_parse(data, length, &message)) { LOG("IMS SIP parsing failed.\n"); return 0; }
    if (message.start_line.length >= 8 && !memcmp(message.start_line.data, "MESSAGE ", 8)) {
        LOG("IMS MESSAGE received.\n");
        if (!protected_transport) return 0;
        if (submit_report(r, &message, flow)) return 0;
        return receive_sms(r, data, length, &message, flow);
    }
    report = protected_transport ? report_response(r, &message) : 0;
    if (report) return report < 0 ? -1 : 0;
    if (protected_transport && mo_response(r, &message)) return 0;
    if (!r->register_active) return 0;
    event = ims_registration_response(&r->registration, &message, protected_transport,
                                      authenticate, &r->usim, r->outgoing,
                                      sizeof(r->outgoing), &r->outgoing_length);
    r->registration.transport.allow_peer_ports = 1;
    r->register_cseq = r->registration.request.cseq;
    if (event == IMS_REG_ERROR) {
        if (r->registration.failure == IMS_REG_FAILURE_SECURITY)
            LOG("No supported null-encryption IMS security offer.\n");
        else if (r->registration.failure == IMS_REG_FAILURE_AKA)
            LOG("SIM authentication failed.\n");
        else if (r->registration.failure == IMS_REG_FAILURE_CHALLENGE)
            LOG("IMS authentication challenge unsupported.\n");
        else if (r->registration.failure == IMS_REG_FAILURE_RESPONSE) {
            char code[32];
            int n = snprintf(code, sizeof(code), "IMS response: %.3s.\n", message.start_line.data + 8);
            if (n > 0 && (size_t)n < sizeof(code)) (void)write(STDERR_FILENO, code, (size_t)n);
        }
        return -1;
    }
    if (event == IMS_REG_REGISTERED) {
        if (!r->registered) load_modem_smsc(r);
        r->register_active = 0;
        r->registered = 1;
        if (usim_registered(&r->usim)) LOG("Cannot save SIM candidate.\n");
        update_status("registered\n");
        log_printf("IMS identity: %s (IMPU %s).\n",
                   r->registration.associated_uri[0] ? r->registration.associated_uri : "(none)",
                   r->identity.public_identity);
        if (r->registration.server.integrity == IMS_HMAC_MD5_96)
            LOG("IMS registered: ESP null, HMAC-MD5-96.\n");
        else LOG("IMS registered: ESP null, HMAC-SHA1-96.\n");
        return 0;
    }
    if (event == IMS_REG_SEND_CLEAR || event == IMS_REG_SEND_PROTECTED) {
        r->register_protected = event == IMS_REG_SEND_PROTECTED;
        if (r->register_protected && r->esp_fd < 0) {
            r->esp_fd = ims_socket_open(&r->registration.transport, r->pdn.interface);
            if (r->esp_fd < 0) return -1;
        }
        sip_tx_start(&r->register_transaction, monotonic_ms());
    }
    return 0;
}

static void update_management(struct runtime *r, int port_explicit)
{
    if (r->api_fd >= 0) return;
    r->api_fd = sms_api_open(&r->api_port, port_explicit);
    if (r->api_fd >= 0) {
        log_printf("SMS API listening on br0:%u.\n", (unsigned int)r->api_port);
        if (r->webinject && webpatch_apply(r->api_port, r->web_js))
            LOG("No compatible IMS web page could be patched.\n");
    }
}

static void wait_retry(struct runtime *r, int seconds)
{
    struct sms_api_ops ops = {r, r->api_token, api_status, api_send, api_query,
                              api_reregister, api_authorize};
    uint64_t deadline = monotonic_ms() + (uint64_t)seconds * 1000;
    while (!stopping && !r->reregister && monotonic_ms() < deadline) {
        fd_set readfds;
        struct timeval timeout = {1, 0};
        FD_ZERO(&readfds);
        if (r->api_fd >= 0) FD_SET(r->api_fd, &readfds);
        if (select(r->api_fd + 1, &readfds, NULL, NULL, &timeout) > 0)
            sms_api_process(r->api_fd, &ops);
    }
    r->reregister = 0;
}

static int run_connection(struct runtime *r)
{
    uint64_t renew_at = 0, reload_smsc_at = 0;
    struct sms_api_ops ops = { r, r->api_token, api_status, api_send, api_query,
                               api_reregister, api_authorize };
    if (begin_registration(r)) return -1;
    for (;;) {
        fd_set readfds;
        struct timeval timeout = {1, 0};
        uint64_t now = monotonic_ms();
        enum sip_tx_action action;
        int count, maxfd = r->udp_fd;
        if (stopping) return 0;
        if (!now) return -1;
        if (r->reregister) {
            r->reregister = 0;
            LOG("Manual re-registration requested.\n");
            return 2;
        }
        if (r->register_active) {
            action = sip_tx_poll(&r->register_transaction, now);
            if (action == SIP_TX_TIMEOUT) { LOG("IMS registration timed out.\n"); return -1; }
            if (action == SIP_TX_SEND && send_register(r)) { log_errno("IMS register send failed"); return -1; }
        } else if (!renew_at) renew_at = now + (uint64_t)r->registration.expires_seconds * 800;
        if (r->queue_count) {
            struct report_slot *slot = &r->reports[r->queue_head];
            if (!slot->active) { sip_tx_start(&slot->transaction, now); slot->active = 1; }
            action = sip_tx_poll(&slot->transaction, now);
            if (action == SIP_TX_TIMEOUT) {
                int fallback = report_fallback(r, slot);
                if (fallback < 0) return -1;
                if (!fallback) return -1;
            }
            if (action == SIP_TX_SEND && ims_socket_send(r->esp_fd, &r->registration.transport,
                IMS_FLOW_CLIENT, slot->packet, slot->length)) return -1;
        } else if (renew_at && now >= renew_at) {
            if (ims_registration_refresh(&r->registration, r->outgoing, sizeof(r->outgoing),
                                         &r->outgoing_length)) return -1;
            r->registration.transport.allow_peer_ports = 1;
            r->register_cseq = r->registration.request.cseq;
            r->register_active = 1; r->register_protected = 1; renew_at = 0;
            sip_tx_start(&r->register_transaction, now);
        }
        if (r->mo.active) {
            if (mo_tick(r, now)) return -1;
        } else if (r->registered && r->esp_fd >= 0) {
            char number[32], text[4096];
            if (!r->smsc[0] && now >= reload_smsc_at) {
                (void)reload_nv_smsc(r);
                reload_smsc_at = now + 15000;
            }
            int queued = outbox_next(number, sizeof(number), text, sizeof(text));
            if (queued < 0) LOG("IMS SMS: malformed queue line.\n");
            else if (queued > 0) (void)mo_start(r, number, text);
        }
        FD_ZERO(&readfds); FD_SET(r->udp_fd, &readfds);
        if (r->esp_fd >= 0) { FD_SET(r->esp_fd, &readfds); if (r->esp_fd > maxfd) maxfd = r->esp_fd; }
        if (r->api_fd >= 0) { FD_SET(r->api_fd, &readfds); if (r->api_fd > maxfd) maxfd = r->api_fd; }
        count = select(maxfd + 1, &readfds, NULL, NULL, &timeout);
        if (count < 0) { if (errno == EINTR) continue; return -1; }
        if (FD_ISSET(r->udp_fd, &readfds)) {
            ssize_t n = recv(r->udp_fd, r->incoming_packet, sizeof(r->incoming_packet), 0);
            if (n < 0 || process_message(r, r->incoming_packet, (size_t)n, 0, IMS_FLOW_CLIENT)) return -1;
        }
        if (r->esp_fd >= 0 && FD_ISSET(r->esp_fd, &readfds)) {
            const unsigned char *data;
            size_t length;
            enum ims_flow flow;
            if (!ims_socket_receive(r->esp_fd, &r->registration.transport, r->incoming_packet,
                                    sizeof(r->incoming_packet), &flow, &data, &length) &&
                process_message(r, data, length, 1, flow)) return -1;
        }
        if (r->api_fd >= 0 && FD_ISSET(r->api_fd, &readfds))
            sms_api_process(r->api_fd, &ops);
    }
}

int ims_runtime_start(struct at_http *at, const char *imsi, void *context)
{
    struct runtime *r;
    struct sigaction action;
    int identity_status, rc = 4;
    background = 0;
    if (context && *(int *)context) {
        pid_t child;
        int fd, ready[2];
        char result;
        if (pipe(ready)) return rc;
        child = fork();
        if (child < 0) { close(ready[0]); close(ready[1]); return rc; }
        if (child > 0) {
            close(ready[1]);
            identity_status = read(ready[0], &result, 1) == 1 && result == '1';
            close(ready[0]);
            return identity_status ? 0 : rc;
        }
        close(ready[0]);
        if (setsid() < 0) _exit(rc);
        fd = open("/dev/null", O_RDONLY);
        if (fd < 0 || dup2(fd, STDIN_FILENO) < 0) _exit(rc);
        if (fd > STDERR_FILENO) close(fd);
        /* 后台模式保留诊断日志，超过 256KB 时清空重写 */
        {
            struct stat st;
            int flags = O_WRONLY | O_CREAT | O_APPEND;
            if (stat(IMS_LOG_PATH, &st) == 0 && st.st_size > 256 * 1024)
                flags |= O_TRUNC;
            fd = open(IMS_LOG_PATH, flags, 0600);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 ||
                dup2(fd, STDERR_FILENO) < 0) _exit(rc);
            if (fd > STDERR_FILENO) close(fd);
        }
        result = '1';
        if (write(ready[1], &result, 1) != 1) _exit(rc);
        close(ready[1]);
        background = 1;
    }
    r = calloc(1, sizeof(*r));
    if (!r) return rc;
    if (background) {
        FILE *pid_file = fopen("/tmp/zxct-ims.pid", "w");
        if (!pid_file) goto out;
        fprintf(pid_file, "%ld\n", (long)getpid());
        fclose(pid_file);
    }
    update_status("starting\n");
    memset(&action, 0, sizeof(action));
    action.sa_handler = stop_handler;
    sigemptyset(&action.sa_mask);
    stopping = 0;
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    r->at = at; r->udp_fd = r->esp_fd = r->api_fd = -1;
    {
        char variants[96];
        char message[128];
        operator_enabled_text(variants, sizeof(variants));
        snprintf(message, sizeof(message), "zxct-ims variant: %s\n", variants);
        LOG(message);
    }
    r->kind = operator_kind_for_imsi(imsi);
    if (r->kind == OPERATOR_NONE) r->kind = OPERATOR_TELECOM;
    struct sms_api_config config;
    (void)mkdir("/mnt/userdata/smsims", 0700);
    sms_api_config_load(&config, "/mnt/userdata/smsims/smsims.conf");
    {
        snprintf(r->api_token, sizeof(r->api_token), "%s", config.token);
        r->api_port = config.port;
        r->webinject = config.webinject;
        snprintf(r->web_js, sizeof(r->web_js), "%s", config.web_js);
    }
    if (usim_open(&r->usim, at)) { LOG("Cannot open the SIM application.\n"); goto out; }
    for (;;) {
        identity_status = ims_identity_read(&r->usim, &r->identity);
        if (identity_status >= 0 && (!identity_status || !ims_identity_from_imsi(imsi, &r->identity))) break;
        if (usim_next(&r->usim)) { LOG("Cannot read IMS identity.\n"); goto out; }
    }
    if (sms_store_open(&r->db, config.sms_db) != SQLITE_OK) {
        LOG("Cannot open the device SMS database.\n"); goto out;
    }
    load_smsc(r);
    while (!stopping) {
        int failed = 1;
        update_management(r, config.port_explicit);
        if (!r->smsc[0]) (void)reload_nv_smsc(r);
        int retry_delay = 15;
        FILE *interfaces = NULL;
        int pdn_ready = !ims_pdn_acquire(at, &r->pdn);
        if (at->failed) { LOG("AT interfaces unavailable.\n"); goto out; }
        if (pdn_ready) {
            interfaces = fopen("/proc/net/if_inet6", "r");
            pdn_ready = interfaces && !ims_pdn_local_interface(&r->pdn, interfaces);
            if (interfaces) fclose(interfaces);
            if (!pdn_ready && !ims_pdn_prepare_interface(&r->pdn)) {
                interfaces = fopen("/proc/net/if_inet6", "r");
                pdn_ready = interfaces && !ims_pdn_local_interface(&r->pdn, interfaces);
                if (interfaces) fclose(interfaces);
            }
        }
        if (pdn_ready) {
            int result;
            if (r->pcscf_index >= r->pdn.pcscf_count) r->pcscf_index = 0;
            result = run_connection(r);
            failed = result != 0;
            if (result == 2) retry_delay = 1;
            if (r->usim.aka_failed) {
                LOG("SIM authentication interface failed; trying another candidate.\n");
                for (;;) {
                    if (usim_next(&r->usim)) { LOG("No SIM candidate remains.\n"); goto out; }
                    identity_status = ims_identity_read(&r->usim, &r->identity);
                    if (identity_status >= 0 && (!identity_status || !ims_identity_from_imsi(imsi, &r->identity))) break;
                }
            }
            if (at->failed) { LOG("AT interfaces unavailable.\n"); goto out; }
            if (failed) {
                update_status("waiting\n");
                if (result == 2) {
                    LOG("Re-registering IMS connection.\n");
                } else {
                    r->pcscf_index = (r->pcscf_index + 1) % r->pdn.pcscf_count;
                    LOG("IMS connection interrupted; retrying.\n");
                }
            }
        } else { update_status("waiting\n"); LOG("IMS data connection unavailable; retrying.\n"); retry_delay = 5; }
        if (r->udp_fd >= 0) { close(r->udp_fd); r->udp_fd = -1; }
        if (r->esp_fd >= 0) { close(r->esp_fd); r->esp_fd = -1; }
        r->registered = 0;
        memset(r->reports, 0, sizeof(r->reports)); r->queue_head = r->queue_count = 0;
        if (r->mo.active) mo_finish(r, 0);
        memset(&r->mo, 0, sizeof(r->mo)); r->contact[0] = 0;
        if (failed && !stopping) wait_retry(r, retry_delay);
    }
    rc = 0;
out:
    if (r->mo.active) mo_finish(r, 0);
    webpatch_restore();
    if (r->api_fd >= 0) close(r->api_fd);
    ims_pdn_cleanup();
    if (r->udp_fd >= 0) close(r->udp_fd);
    if (r->esp_fd >= 0) close(r->esp_fd);
    if (r->db) sqlite3_close(r->db);
    usim_close(&r->usim);
    if (background) { unlink("/tmp/zxct-ims.status"); unlink("/tmp/zxct-ims.pid"); }
    memset(r, 0, sizeof(*r)); free(r);
    return rc;
}
