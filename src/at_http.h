#ifndef AT_HTTP_H
#define AT_HTTP_H

#define AT_HTTP_HAS_FAILED 1

#include <stddef.h>

enum at_transport { AT_TRANSPORT_INTERNAL = 1, AT_TRANSPORT_WEB = 2 };

struct at_http {
    const char *address;
    const char *interface;
    char cookie[256];
    int ipc_ready;
    int http_ready;
    int last_ipc;
    int failed;
    char web_password[256];
    int web_pending;
};

/* Keep the web credential until the fallback is needed. */
int at_http_login(struct at_http *client, const char *password);
int at_http_web_login(struct at_http *client, const char *password);

/* Try the device AT service first, then the authenticated web interface. */
int at_http_command(struct at_http *client, const char *command,
                    char *result, size_t result_size);

/* Do not replay a command after an ambiguous transport failure. */
int at_http_command_once(struct at_http *client, const char *command,
                         char *result, size_t result_size);

int at_http_command_web(struct at_http *client, const char *command,
                        char *result, size_t result_size);
int at_http_command_alternate(struct at_http *client, const char *command,
                              char *result, size_t result_size);

/* Send once on the selected AT interface. */
int at_http_command_on(struct at_http *client, enum at_transport transport,
                       const char *command, char *result, size_t result_size);

#endif
