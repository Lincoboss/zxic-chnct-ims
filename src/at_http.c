#define _GNU_SOURCE
#include "at_http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static char *form_encode(const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    char *out = malloc(strlen(s) * 3 + 1), *p = out;
    if (!out) return NULL;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            *p++ = (char)c;
        else { *p++ = '%'; *p++ = hex[c >> 4]; *p++ = hex[c & 15]; }
    }
    *p = 0;
    return out;
}

static char *base64(const char *s)
{
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(s), i, k = 0;
    char *out = malloc((n + 2) / 3 * 4 + 1);
    if (!out) return NULL;
    for (i = 0; i < n; i += 3) {
        unsigned int v = (unsigned char)s[i] << 16;
        if (i + 1 < n) v |= (unsigned char)s[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)s[i + 2];
        out[k++] = table[v >> 18]; out[k++] = table[(v >> 12) & 63];
        out[k++] = i + 1 < n ? table[(v >> 6) & 63] : '=';
        out[k++] = i + 2 < n ? table[v & 63] : '=';
    }
    out[k] = 0;
    return out;
}

static int send_all(int fd, const char *data, size_t n)
{
    while (n) {
        ssize_t sent = send(fd, data, n, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;
        data += sent; n -= (size_t)sent;
    }
    return 0;
}

static int post(struct at_http *client, const char *body, char *response, size_t capacity)
{
    struct sockaddr_in addr;
    struct timeval timeout = {30, 0};
    char header[1024], *end, *cookie;
    size_t used = 0;
    int fd, header_size, status = -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET; addr.sin_port = htons(80);
    if (inet_pton(AF_INET, client->address, &addr.sin_addr) != 1) return -1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (client->interface && setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE,
                                        client->interface, strlen(client->interface) + 1)) goto out;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr))) goto out;
    header_size = snprintf(header, sizeof(header),
        "POST /goform/goform_set_cmd_process HTTP/1.0\r\n"
        "Host: %s\r\nReferer: http://%s/index.html\r\n"
        "Content-Type: application/x-www-form-urlencoded\r\n"
        "Cookie: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        client->address, client->address, client->cookie, strlen(body));
    if (header_size < 0 || (size_t)header_size >= sizeof(header) ||
        send_all(fd, header, (size_t)header_size) || send_all(fd, body, strlen(body))) goto out;
    while (used + 1 < capacity) {
        ssize_t n = recv(fd, response + used, capacity - used - 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto out;
        if (!n) break;
        used += (size_t)n;
    }
    if (used + 1 == capacity) goto out;
    response[used] = 0;
    if (strncmp(response, "HTTP/1.", 7) || response[9] != '2' || response[10] != '0' || response[11] != '0') goto out;
    end = strstr(response, "\r\n\r\n");
    if (end) end += 4;
    else {
        end = strstr(response, "\n\n");
        if (!end) goto out;
        end += 2;
    }
    cookie = strcasestr(response, "\nSet-Cookie:");
    if (cookie && cookie < end) {
        size_t len;
        cookie += 12;
        while (*cookie == ' ') cookie++;
        len = strcspn(cookie, ";\r\n");
        if (len >= sizeof(client->cookie)) goto out;
        memcpy(client->cookie, cookie, len); client->cookie[len] = 0;
    }
    memmove(response, end, used - (size_t)(end - response) + 1);
    status = 0;
out:
    close(fd);
    return status;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int ascii_space(char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* The firmware returns a JSON object with a string-valued result field. */
static int json_result(const char *json, char *result, size_t size)
{
    const char *p = strstr(json, "\"result\"");
    size_t used = 0;
    if (!p) return -1;
    p += 8;
    while (ascii_space(*p)) p++;
    if (*p++ != ':') return -1;
    while (ascii_space(*p)) p++;
    if (*p++ != '"') return -1;
    while (*p && *p != '"') {
        unsigned int c = (unsigned char)*p++;
        if (c == '\\') {
            c = (unsigned char)*p++;
            if (c == 'r') c = '\r'; else if (c == 'n') c = '\n';
            else if (c == 't') c = '\t'; else if (c == 'b') c = '\b';
            else if (c == 'f') c = '\f';
            else if (c == 'u') {
                int a, b, d, e;
                if (strlen(p) < 4 || (a = hexval(p[0])) < 0 || (b = hexval(p[1])) < 0 ||
                    (d = hexval(p[2])) < 0 || (e = hexval(p[3])) < 0) return -1;
                c = (unsigned int)((a << 12) | (b << 8) | (d << 4) | e); p += 4;
                if (c == 0 || c >= 0x80) return -1;
            } else if (c != '"' && c != '\\' && c != '/') return -1;
        }
        if (!c || used + 1 >= size) return -1;
        result[used++] = (char)c;
    }
    if (*p != '"') return -1;
    result[used] = 0;
    return 0;
}

/* The vendor AT service replies on a private System V queue. */
static void *ipc_nv, *ipc_softap, *ipc_atutils;
static int (*ipc_send_request)(int, const char *, int, int, int);

static int ipc_available(void)
{
#ifdef ZXCT_WEB_AT
    return 0;
#endif
    if (ipc_send_request) return 1;
    ipc_nv = dlopen("/lib/libnvram.so", RTLD_LAZY | RTLD_GLOBAL);
    ipc_softap = ipc_nv ? dlopen("/lib/libsoftap.so", RTLD_LAZY | RTLD_GLOBAL) : NULL;
    ipc_atutils = ipc_softap ? dlopen("/lib/libatutils.so", RTLD_LAZY | RTLD_GLOBAL) : NULL;
    ipc_send_request = ipc_atutils ? dlsym(ipc_atutils, "send_app_req") : NULL;
    return ipc_send_request != NULL;
}

static int ipc_command(const char *command, char *result, size_t size)
{
    struct { long type; unsigned char data[4097]; } response;
    char request[1024];
    int key, queue = -1, rc = -1, n, i;
    n = snprintf(request, sizeof(request), "%s\r\n", command);
    if (!ipc_available() || n < 0 || (size_t)n >= sizeof(request)) goto out;
    for (key = 4659; key >= 4402; key--) {
        queue = msgget((key_t)key, IPC_CREAT | IPC_EXCL | 0600);
        if (queue >= 0 || errno != EEXIST) break;
    }
    if (queue < 0) goto out;
    (void)ipc_send_request(key, request, n, 0, 1);
    for (i = 0; i < 300; i++) {
        ssize_t length = msgrcv(queue, &response, sizeof(response.data) - 1, 0, IPC_NOWAIT | MSG_NOERROR);
#ifdef AT_HTTP_DEBUG
        if (length > 16) {
            response.data[length] = 0;
            char dbg[160];
            int dn = snprintf(dbg, sizeof(dbg), "IPC len=%d ev=%02x%02x f12=%02x text=[%.40s]\n",
                              (int)length, response.data[8], response.data[9],
                              response.data[12], (const char *)response.data + 16);
            if (dn > 0) (void)write(STDERR_FILENO, dbg, (size_t)dn);
        }
#endif
        /* AT 回复事件：0x152f（部分固件）、0x1531（F32 Pro / U10L 实测）、
           0x1530（U15 实测） */
        if (length >= 16 && (response.data[8] == 0x2f || response.data[8] == 0x30 ||
                             response.data[8] == 0x31) &&
            response.data[9] == 0x15) {
            size_t len = (size_t)length - 16;
            while (len && !response.data[16 + len - 1]) len--;
            if (len < size) { memcpy(result, response.data + 16, len); result[len] = 0; rc = 0; }
            break;
        }
        if (length < 0 && errno != ENOMSG && errno != EINTR) break;
        usleep(100000);
    }
out:
    if (queue >= 0) (void)msgctl(queue, IPC_RMID, NULL);
    memset(&response, 0, sizeof(response));
    memset(request, 0, sizeof(request));
    return rc;
}

static int looks_like_hash(const char *s)
{
    size_t i, n = strlen(s);
    if (n != 64) return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return 0;
    }
    return 1;
}

int at_http_web_login(struct at_http *client, const char *password)
{
    char response[4096], result[64];
    char *encoded, *form;
    int rc = -1;
    encoded = base64(password);
    if (!encoded) return -1;
    form = form_encode(encoded);
    memset(encoded, 0, strlen(encoded)); free(encoded);
    if (form) {
        size_t size = strlen(form) + 32;
        char *body = malloc(size);
        if (body) {
            snprintf(body, size, "goformId=LOGIN&password=%s", form);
            if (!post(client, body, response, sizeof(response)) &&
                !json_result(response, result, sizeof(result)) &&
                (!strcmp(result, "0") || !strcmp(result, "4"))) rc = 0;
            memset(body, 0, strlen(body)); free(body);
        }
        memset(form, 0, strlen(form)); free(form);
    }
    client->http_ready = !rc;
    return rc;
}

static int web_available(struct at_http *client)
{
    if (client->web_pending) {
        client->web_pending = 0;
        (void)at_http_web_login(client, client->web_password);
        memset(client->web_password, 0, sizeof(client->web_password));
    }
    return client->http_ready;
}

int at_http_login(struct at_http *client, const char *password)
{
    client->ipc_ready = ipc_available();
    client->failed = 0;
    client->http_ready = 0;
    memset(client->web_password, 0, sizeof(client->web_password));
    client->web_pending = *password && !looks_like_hash(password);
    if (client->web_pending)
        snprintf(client->web_password, sizeof(client->web_password), "%s", password);
    return client->ipc_ready || web_available(client) ? 0 : -1;
}

static int http_command(struct at_http *client, const char *command, char *result, size_t size)
{
    char response[16384];
    char *form = form_encode(command), *body;
    int rc = -1;
    if (!form) return -1;
    body = malloc(strlen(form) + 48);
    if (body) {
        sprintf(body, "goformId=EXECUTE_AT_COMMAND&at_cmd=%s", form);
        if (!post(client, body, response, sizeof(response))) rc = json_result(response, result, size);
        memset(body, 0, strlen(body));
        free(body);
    }
    memset(form, 0, strlen(form));
    free(form);
    return rc;
}

static int command_ok(const char *result)
{
    const char *p = result;
    while ((p = strstr(p, "OK")) != NULL) {
        if ((p == result || p[-1] == '\r' || p[-1] == '\n') &&
            (!p[2] || p[2] == '\r' || p[2] == '\n')) return 1;
        p += 2;
    }
    return 0;
}

int at_http_command(struct at_http *client, const char *command, char *result, size_t size)
{
    int replied = 0;
    if (size) result[0] = 0;
    client->failed = 0;
    client->last_ipc = 0;
    if (client->ipc_ready && !ipc_command(command, result, size)) {
        replied = 1;
        if (command_ok(result)) {
            client->last_ipc = 1;
            return 0;
        }
    }
    if (web_available(client) && !http_command(client, command, result, size)) {
        replied = 1;
        if (command_ok(result)) return 0;
    }
    client->failed = !replied;
    return -1;
}

int at_http_command_on(struct at_http *client, enum at_transport transport,
                       const char *command, char *result, size_t size)
{
    int rc = -1;
    if (size) result[0] = 0;
    client->last_ipc = 0;
    if (transport == AT_TRANSPORT_INTERNAL && client->ipc_ready) {
        rc = ipc_command(command, result, size);
        if (!rc) client->last_ipc = 1;
    } else if (transport == AT_TRANSPORT_WEB && web_available(client))
        rc = http_command(client, command, result, size);
    return rc;
}

int at_http_command_once(struct at_http *client, const char *command, char *result, size_t size)
{
    client->last_ipc = 0;
    if (client->ipc_ready) {
        if (!ipc_command(command, result, size) && command_ok(result)) {
            client->last_ipc = 1;
            return 0;
        }
    } else if (web_available(client) && !http_command(client, command, result, size) && command_ok(result)) {
        return 0;
    }
    client->failed = 1;
    return -1;
}

int at_http_command_web(struct at_http *client, const char *command, char *result, size_t size)
{
    if (web_available(client) && !http_command(client, command, result, size) && command_ok(result))
        return 0;
    return -1;
}

int at_http_command_alternate(struct at_http *client, const char *command, char *result, size_t size)
{
    if (client->last_ipc && web_available(client) &&
        !http_command(client, command, result, size) && command_ok(result)) return 0;
    return -1;
}
