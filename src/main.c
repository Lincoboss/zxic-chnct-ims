#include "ims_app.h"
#include "ims_runtime.h"
#include "operator_gate.h"
#include "operator_plmn.h"
#include "sms_submit.h"
#include "webpatch.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int debug_encode(int argc, char **argv)
{
    struct sms_submit_segment segments[SMS_SUBMIT_MAX_SEGMENTS];
    int count = 0, ucs2 = 0, rc, i;
    size_t j;
    static const char usage[] = "Usage: zxct-ims --encode <sca> <number> <text>\n";
    if (argc != 5) {
        (void)write(STDERR_FILENO, usage, sizeof(usage) - 1);
        return 2;
    }
    rc = sms_encode_submit(argv[2], argv[3], argv[4], 0, 0, segments,
                           SMS_SUBMIT_MAX_SEGMENTS, &count, &ucs2);
    if (rc) {
        static const char failed[] = "Encoding failed (invalid or too long).\n";
        (void)write(STDERR_FILENO, failed, sizeof(failed) - 1);
        return 2;
    }
    printf("alphabet: %s, segments: %d\n", ucs2 ? "UCS2" : "GSM7", count);
    for (i = 0; i < count; i++) {
        printf("RP-DATA[%d]: ", i + 1);
        for (j = 0; j < segments[i].length; j++) printf("%02X", segments[i].data[j]);
        printf("\n");
    }
    return 0;
}

/* 插卡预检：0=正常，2=无卡，3=运营商不在启用列表，1=本机通道不可用 */
static int debug_check_sim(struct at_http *at, const char *password)
{
    char imsi[16];
    enum operator_gate_result gate;

    memset(imsi, 0, sizeof(imsi));
    if (at_http_login(at, password)) {
        static const char text[] = "SIM check: local modem login failed.\n";
        (void)write(STDERR_FILENO, text, sizeof(text) - 1);
        return 1;
    }
    gate = operator_gate(at, imsi);
    if (gate == OPERATOR_GATE_OK) {
        printf("SIM check: ready, imsi=%s\n", imsi);
        memset(imsi, 0, sizeof(imsi));
        return 0;
    }
    if (gate == OPERATOR_GATE_UNAVAILABLE) {
        static const char text[] = "SIM check: no SIM card.\n";
        (void)write(STDERR_FILENO, text, sizeof(text) - 1);
        return 2;
    }
    {
        static const char text[] = "SIM check: operator not enabled.\n";
        (void)write(STDERR_FILENO, text, sizeof(text) - 1);
    }
    return 3;
}

static int debug_send(int argc, char **argv)
{
    FILE *file;
    static const char usage[] = "Usage: zxct-ims --send <number> <text>\n";
    if (argc != 4) {
        (void)write(STDERR_FILENO, usage, sizeof(usage) - 1);
        return 2;
    }
    (void)mkdir("/mnt/userdata/smsims", 0700);
    file = fopen(SMS_SUBMIT_OUTBOX, "a");
    if (!file) {
        static const char failed[] = "Cannot open the IMS sending queue.\n";
        (void)write(STDERR_FILENO, failed, sizeof(failed) - 1);
        return 2;
    }
    fprintf(file, "%s\t%s\n", argv[2], argv[3]);
    fclose(file);
    return 0;
}

int main(int argc, char **argv)
{
    struct at_http at = {.address = "127.0.0.1"};
    char password[256];
    size_t length = 0;
    char ch;
    ssize_t n;
    int result, daemon = 0;
    if (argc == 2 && !strcmp(argv[1], "--restore-vendor-web")) {
        if (!webpatch_remove_legacy()) return 0;
        perror("Cannot restore the vendor web page");
        return 1;
    }
    operator_load_config("/mnt/userdata/smsims/smsims.conf");
    if (argc == 5 && !strcmp(argv[1], "--encode")) return debug_encode(argc, argv);
    if (argc == 4 && !strcmp(argv[1], "--send")) return debug_send(argc, argv);
    if (argc == 2 && !strcmp(argv[1], "--daemon")) daemon = 1;
    else if (argc == 2 && !strcmp(argv[1], "--check-sim")) { }
    else if (argc != 1) return 1;
    if ((daemon || argc == 1) && webpatch_remove_legacy())
        perror("Cannot restore the vendor web page");
    while (length + 1 < sizeof(password)) {
        n = read(STDIN_FILENO, &ch, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n != 1) return 1;
        if (ch == '\n' || ch == '\r') break;
        password[length++] = ch;
    }
    if (length + 1 == sizeof(password)) return 1;
    password[length] = 0;
    if (argc == 2 && !strcmp(argv[1], "--check-sim")) {
        result = debug_check_sim(&at, password);
        memset(password, 0, sizeof(password));
        return result;
    }
    result = ims_app_run(&at, password, ims_runtime_start, &daemon);
    memset(password, 0, sizeof(password));
    if (result == IMS_APP_UNSUPPORTED_OPERATOR)
        (void)write(STDERR_FILENO, "SIM operator is unsupported; exiting.\n", 38);
    else if (result == IMS_APP_SIM_UNAVAILABLE)
        (void)write(STDERR_FILENO, "SIM identity unavailable; exiting.\n", 35);
    else if (result == IMS_APP_LOGIN_FAILED)
        (void)write(STDERR_FILENO, "Local modem login failed.\n", 26);
    return result;
}
