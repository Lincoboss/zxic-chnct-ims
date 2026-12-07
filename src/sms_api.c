#define _GNU_SOURCE
#include "sms_api.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <net/if.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define REQUEST_CAPACITY 16384
#define BODY_CAPACITY 12288
#define TEXT_CAPACITY 4096
#define WEB_SESSION_COUNT 4

static void trim(char *text)
{
    size_t length = strlen(text);
    while (length && (text[length - 1] == '\r' || text[length - 1] == '\n' ||
                      text[length - 1] == ' ' || text[length - 1] == '\t'))
        text[--length] = 0;
}

static int disabled(const char *value)
{
    return !strcasecmp(value, "0") || !strcasecmp(value, "off") ||
           !strcasecmp(value, "false") || !strcasecmp(value, "no");
}

static int generate_token(char *out, size_t capacity)
{
    static const char digits[] = "0123456789abcdef";
    unsigned char raw[16];
    size_t i;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t n;
    if (fd < 0) return -1;
    do { n = read(fd, raw, sizeof(raw)); } while (n < 0 && errno == EINTR);
    close(fd);
    if (n != (ssize_t)sizeof(raw)) return -1;
    if (capacity < sizeof(raw) * 2 + 1) return -1;
    for (i = 0; i < sizeof(raw); i++) {
        out[i * 2] = digits[raw[i] >> 4];
        out[i * 2 + 1] = digits[raw[i] & 15];
    }
    out[sizeof(raw) * 2] = 0;
    return 0;
}

int sms_api_config_load(struct sms_api_config *config, const char *path)
{
    FILE *file;
    char line[512], token[65] = "", web_js[256], sms_db[256];
    unsigned short port = 18765;
    int webinject = 1, port_explicit = 0;

    web_js[0] = 0;
    snprintf(sms_db, sizeof(sms_db), "/etc_rw/sms.db");
    file = fopen(path, "r");
    if (file) {
        while (fgets(line, sizeof(line), file)) {
            char *value, *equals = strchr(line, '=');
            if (!equals) continue;
            *equals = 0;
            trim(line);
            value = equals + 1;
            while (*value == ' ' || *value == '\t') value++;
            trim(value);
            if (!strcmp(line, "api_port")) {
                int number = atoi(value);
                if (number > 0 && number < 65536) {
                    port = (unsigned short)number;
                    port_explicit = 1;
                }
            } else if (!strcmp(line, "api_token")) {
                snprintf(token, sizeof(token), "%s", value);
            } else if (!strcmp(line, "webinject")) {
                webinject = !disabled(value);
            } else if (!strcmp(line, "web_sms_js")) {
                if (value[0] == '/') snprintf(web_js, sizeof(web_js), "%s", value);
            } else if (!strcmp(line, "sms_db")) {
                if (value[0] == '/') snprintf(sms_db, sizeof(sms_db), "%s", value);
            }
        }
        fclose(file);
    }
    if (!token[0] && !generate_token(token, sizeof(token))) {
        FILE *output;
        int fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0600);
        if (fd >= 0) {
            output = fdopen(fd, "a");
            if (output) {
                int error = fchmod(fd, 0600) || fprintf(output, "\napi_token=%s\n", token) < 0;
                if (fclose(output) || error) token[0] = 0;
            } else {
                close(fd);
                token[0] = 0;
            }
        } else token[0] = 0;
    }
    config->port = port;
    config->port_explicit = port_explicit;
    snprintf(config->token, sizeof(config->token), "%s", token);
    config->webinject = webinject;
    snprintf(config->web_js, sizeof(config->web_js), "%s", web_js);
    snprintf(config->sms_db, sizeof(config->sms_db), "%s", sms_db);
    return 0;
}

int sms_api_open(unsigned short *port, int port_explicit)
{
    struct sockaddr_in address;
    struct ifreq lan;
    unsigned short candidate = *port;
    int fd, on = 1, flags, attempts = port_explicit ? 1 : 8;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&lan, 0, sizeof(lan));
    memcpy(lan.ifr_name, "br0", sizeof("br0"));
    if (ioctl(fd, SIOCGIFADDR, &lan)) goto fail;
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, lan.ifr_name, sizeof("br0"))) goto fail;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr = ((struct sockaddr_in *)&lan.ifr_addr)->sin_addr;
    for (;;) {
        address.sin_port = htons(candidate);
        if (!bind(fd, (struct sockaddr *)&address, sizeof(address))) break;
        if (errno != EADDRINUSE || !--attempts) goto fail;
        candidate++;
    }
    if (listen(fd, 4)) goto fail;
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK)) goto fail;
    *port = candidate;
    return fd;
fail:
    close(fd);
    return -1;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int url_decode(const char *source, size_t length, char *out, size_t capacity)
{
    size_t i, used = 0;
    for (i = 0; i < length; i++) {
        int c = (unsigned char)source[i];
        if (c == '+') {
            c = ' ';
        } else if (c == '%' && i + 2 < length) {
            int high = hex_value(source[i + 1]), low = hex_value(source[i + 2]);
            if (high < 0 || low < 0) return -1;
            c = high * 16 + low;
            i += 2;
        }
        if (!c || used + 1 >= capacity) return -1;
        out[used++] = (char)c;
    }
    out[used] = 0;
    return (int)used;
}

static int query_value(const char *query, const char *name, char *out, size_t capacity)
{
    size_t name_length = strlen(name);
    const char *item = query;
    if (!query) return -1;
    while (item && *item) {
        const char *end = strchr(item, '&');
        size_t length = end ? (size_t)(end - item) : strlen(item);
        if (length > name_length && !strncmp(item, name, name_length) &&
            item[name_length] == '=')
            return url_decode(item + name_length + 1, length - name_length - 1,
                              out, capacity);
        item = end ? end + 1 : NULL;
    }
    return -1;
}

static int form_value(const char *body, const char *name, char *out, size_t capacity)
{
    return query_value(body, name, out, capacity);
}

static void write_all(int fd, const char *data, size_t length)
{
    while (length) {
        ssize_t n = send(fd, data, length, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        data += n;
        length -= (size_t)n;
    }
}

static void respond(int fd, int code, const char *body, const char *origin)
{
    const char *reason = "Internal Server Error";
    char header[768];
    size_t length = body ? strlen(body) : 0;
    int n;
    if (code == 200) reason = "OK";
    else if (code == 204) reason = "No Content";
    else if (code == 400) reason = "Bad Request";
    else if (code == 401) reason = "Unauthorized";
    else if (code == 404) reason = "Not Found";
    else if (code == 405) reason = "Method Not Allowed";
    else if (code == 409) reason = "Conflict";
    n = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
        "Content-Length: %zu\r\nCache-Control: no-store\r\n"
        "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type, X-Auth-Token, X-IMS-Password\r\n"
        "Access-Control-Max-Age: 600\r\nConnection: close\r\n\r\n",
        code, reason, length, origin && *origin ? origin : "null");
    if (n > 0 && (size_t)n < sizeof(header)) write_all(fd, header, (size_t)n);
    if (length) write_all(fd, body, length);
}

static int allowed_origin(const char *origin, const char *host)
{
    size_t n = strcspn(host, ":");
    const char *suffix;
    if (!n || strncmp(origin, "http://", 7) || strncmp(origin + 7, host, n)) return 0;
    suffix = origin + 7 + n;
    return !*suffix || !strcmp(suffix, ":80");
}

static ssize_t read_until(int fd, char *out, size_t capacity, const struct timespec *start)
{
    struct timespec now;
    struct pollfd socket = {fd, POLLIN, 0};
    long elapsed_ms;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    elapsed_ms = (now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000;
    if (elapsed_ms >= 1000 || poll(&socket, 1, 1000 - (int)elapsed_ms) <= 0) return -1;
    return recv(fd, out, capacity, MSG_DONTWAIT);
}

static void serve(int client, const struct sms_api_ops *ops)
{
    static char request[REQUEST_CAPACITY];
    static char body[BODY_CAPACITY];
    static char json[1024];
    static struct {
        char token[33];
        time_t expires;
    } sessions[WEB_SESSION_COUNT];
    struct timespec start;
    size_t used = 0, header_size = 0, content_length = 0;
    char method[8], target[512], path[512], header_token[80];
    char origin[256] = "", host[256] = "", password[768] = "";
    char number[64], text[TEXT_CAPACITY];
    char *line, *end;
    int code, session;

    if (clock_gettime(CLOCK_MONOTONIC, &start)) return;
    for (;;) {
        ssize_t n = read_until(client, request + used, sizeof(request) - 1 - used, &start);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        used += (size_t)n;
        request[used] = 0;
        end = strstr(request, "\r\n\r\n");
        if (end) {
            header_size = (size_t)(end - request) + 4;
            break;
        }
        if (used + 1 >= sizeof(request)) return;
    }
    if (sscanf(request, "%7s %511s", method, target) != 2) return;

    snprintf(path, sizeof(path), "%s", target);
    end = strchr(path, '?');
    if (end) *end = 0;

    header_token[0] = 0;
    line = strchr(request, '\n');
    if (!line) return;
    line++;
    while (line < request + header_size && *line) {
        char *eol = strstr(line, "\r\n");
        if (!eol) break;
        *eol = 0;
        if (!strncasecmp(line, "content-length:", 15)) {
            long value = atol(line + 15);
            if (value > 0) content_length = (size_t)value;
        } else if (!strncasecmp(line, "x-auth-token:", 13)) {
            char *value = line + 13;
            while (*value == ' ' || *value == '\t') value++;
            snprintf(header_token, sizeof(header_token), "%s", value);
        } else if (!strncasecmp(line, "x-ims-password:", 15)) {
            const char *value = line + 15;
            value += strspn(value, " \t");
            if (strlen(value) < sizeof(password)) memcpy(password, value, strlen(value) + 1);
            memset(line + 15, 0, strlen(line + 15));
        } else if (!strncasecmp(line, "origin:", 7)) {
            const char *value = line + 7;
            snprintf(origin, sizeof(origin), "%s", value + strspn(value, " \t"));
        } else if (!strncasecmp(line, "host:", 5)) {
            const char *value = line + 5;
            snprintf(host, sizeof(host), "%s", value + strspn(value, " \t"));
        }
        line = eol + 2;
    }
    if (*origin && !allowed_origin(origin, host)) return;
    if (content_length >= sizeof(body)) {
        respond(client, 400, "{\"error\":\"body_too_large\"}", origin);
        return;
    }
    while (used - header_size < content_length) {
        ssize_t n = read_until(client, request + used, sizeof(request) - 1 - used, &start);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        used += (size_t)n;
        request[used] = 0;
        if (used + 1 >= sizeof(request) && used - header_size < content_length) return;
    }
    memcpy(body, request + header_size, content_length);
    body[content_length] = 0;

    if (!strcasecmp(method, "OPTIONS")) {
        respond(client, 204, NULL, origin);
        return;
    }

    if (!strcasecmp(method, "GET") && !strcmp(path, "/status")) {
        json[0] = 0;
        ops->status(ops->context, json, sizeof(json));
        respond(client, 200, json, origin);
        return;
    }
    if (!strcasecmp(method, "POST") && !strcmp(path, "/auth")) {
        char decoded[256];
        int length = url_decode(password, strlen(password), decoded, sizeof(decoded));
        memset(password, 0, sizeof(password));
        if (length <= 0 || !ops->authorize || !ops->authorize(ops->context, decoded)) {
            memset(decoded, 0, sizeof(decoded));
            respond(client, 401, "{\"error\":\"unauthorized\"}", origin);
            return;
        }
        memset(decoded, 0, sizeof(decoded));
        session = 0;
        for (int i = 1; i < WEB_SESSION_COUNT; i++)
            if (sessions[i].expires < sessions[session].expires) session = i;
        if (generate_token(sessions[session].token, sizeof(sessions[session].token))) {
            respond(client, 500, "{\"error\":\"token_unavailable\"}", origin);
            return;
        }
        sessions[session].expires = start.tv_sec + 600;
        snprintf(json, sizeof(json), "{\"token\":\"%s\"}", sessions[session].token);
        respond(client, 200, json, origin);
        return;
    }
    for (session = 0; session < WEB_SESSION_COUNT; session++)
        if (start.tv_sec < sessions[session].expires &&
            !strcmp(header_token, sessions[session].token)) break;
    if (!*header_token || (session == WEB_SESSION_COUNT &&
                           (!ops->token || strcmp(header_token, ops->token)))) {
        respond(client, 401, "{\"error\":\"unauthorized\"}", origin);
        return;
    }
    if (!strcasecmp(method, "POST") && !strcmp(path, "/send")) {
        if (form_value(body, "number", number, sizeof(number)) < 0 ||
            form_value(body, "text", text, sizeof(text)) < 0) {
            respond(client, 400, "{\"error\":\"invalid_request\"}", origin);
            return;
        }
        json[0] = 0;
        code = ops->send(ops->context, number, text, json, sizeof(json));
        respond(client, code, json, origin);
        return;
    }
    if (!strcasecmp(method, "POST") && !strcmp(path, "/reregister")) {
        json[0] = 0;
        code = ops->reregister(ops->context, json, sizeof(json));
        respond(client, code, json, origin);
        return;
    }
    if (!strcasecmp(method, "GET") && !strncmp(path, "/send/", 6)) {
        char *stop = NULL;
        long long id = strtoll(path + 6, &stop, 10);
        if (stop == path + 6 || (stop && *stop)) {
            respond(client, 404, "{\"error\":\"not_found\"}", origin);
            return;
        }
        json[0] = 0;
        code = ops->query(ops->context, id, json, sizeof(json));
        respond(client, code, json, origin);
        return;
    }
    if (!strcmp(path, "/status") || !strcmp(path, "/send") ||
        !strcmp(path, "/reregister") || !strncmp(path, "/send/", 6)) {
        respond(client, 405, "{\"error\":\"method_not_allowed\"}", origin);
        return;
    }
    respond(client, 404, "{\"error\":\"not_found\"}", origin);
}

void sms_api_process(int fd, const struct sms_api_ops *ops)
{
    int flags, client = accept(fd, NULL, NULL);
    if (client < 0) return;
    flags = fcntl(client, F_GETFL, 0);
    if (flags >= 0 && !fcntl(client, F_SETFL, flags | O_NONBLOCK)) serve(client, ops);
    close(client);
}
