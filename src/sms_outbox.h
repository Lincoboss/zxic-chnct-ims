#ifndef SMS_OUTBOX_H
#define SMS_OUTBOX_H

#include <stddef.h>

#define SMS_SUBMIT_OUTBOX "/mnt/userdata/smsims/outbox"
#define SMS_OUTBOX_NUMBER_CAPACITY 32
#define SMS_OUTBOX_TEXT_CAPACITY 4096

int sms_outbox_push(const char *path, const char *number, const char *text);
/* Returns 1 for a message, 0 for an empty or busy queue, and -1 on error. */
int sms_outbox_pop(const char *path, char *number, size_t number_capacity,
                   char *text, size_t text_capacity);

#endif
