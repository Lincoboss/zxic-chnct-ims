#ifndef SMS_API_H
#define SMS_API_H

#include <stddef.h>

struct sms_api_ops {
    void *context;
    const char *token;
    /* Fills json with the status document. */
    void (*status)(void *context, char *json, size_t capacity);
    /* Returns an HTTP status code; json carries the response body. */
    int (*send)(void *context, const char *number, const char *text,
                char *json, size_t capacity);
    int (*query)(void *context, long long id, char *json, size_t capacity);
    /* Asks the runtime to drop the current IMS connection and register again. */
    int (*reregister)(void *context, char *json, size_t capacity);
    int (*authorize)(void *context, const char *password);
};

struct sms_api_config {
    unsigned short port;
    int port_explicit;
    char token[65];
    int webinject;
    char web_js[256];
    /* Device SMS database; /etc_rw/sms.db when the config has no override. */
    char sms_db[256];
};

/* Load api_port/api_token/webinject/web_sms_js from the daemon config.
 * A random token is generated and appended when the file has none. */
int sms_api_config_load(struct sms_api_config *config, const char *path);
int sms_api_open(unsigned short *port, int port_explicit);
/* Serve at most one pending request per IMS loop iteration. */
void sms_api_process(int fd, const struct sms_api_ops *ops);

#endif
