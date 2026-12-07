#define _POSIX_C_SOURCE 200809L
#include "sms_outbox.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    char dir[] = "/tmp/zxct-outbox-test.XXXXXX", path[128], lock[128];
    char number[SMS_OUTBOX_NUMBER_CAPACITY], text[SMS_OUTBOX_TEXT_CAPACITY];
    char message[SMS_OUTBOX_TEXT_CAPACITY];
    assert(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/outbox", dir);
    snprintf(lock, sizeof(lock), "%s/outbox.lock", dir);

    memset(message, 'A', sizeof(message) - 1);
    message[sizeof(message) - 1] = 0;
    assert(!sms_outbox_push(path, "10086", "short"));
    assert(!sms_outbox_push(path, "10010", message));
    assert(!sms_outbox_push(path, "10000", "last"));
    assert(sms_outbox_push(path, "10086", "two\nlines") == -1);

    assert(sms_outbox_pop(path, number, sizeof(number), text, sizeof(text)) == 1);
    assert(!strcmp(number, "10086") && !strcmp(text, "short"));
    assert(sms_outbox_pop(path, number, sizeof(number), text, sizeof(text)) == 1);
    assert(!strcmp(number, "10010") && !strcmp(text, message));
    assert(sms_outbox_pop(path, number, sizeof(number), text, sizeof(text)) == 1);
    assert(!strcmp(number, "10000") && !strcmp(text, "last"));
    assert(!sms_outbox_pop(path, number, sizeof(number), text, sizeof(text)));

    assert(!unlink(lock));
    assert(!rmdir(dir));
    puts("sms_outbox: ok");
    return 0;
}
