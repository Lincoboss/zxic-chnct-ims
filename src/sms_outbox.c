#define _POSIX_C_SOURCE 200809L
#include "sms_outbox.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

/* Lock a separate file so replacing the queue leaves the lock in effect. */
static int lock_queue(const char *path, int flags)
{
    char lock[strlen(path) + sizeof(".lock")];
    int fd;
    snprintf(lock, sizeof(lock), "%s.lock", path);
    fd = open(lock, O_WRONLY | O_CREAT, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | flags)) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

int sms_outbox_push(const char *path, const char *number, const char *text)
{
    char line[SMS_OUTBOX_NUMBER_CAPACITY + SMS_OUTBOX_TEXT_CAPACITY];
    int fd, lock, result = -1;
    int length;
    off_t end;
    ssize_t written;

    if (!*number || strlen(number) >= SMS_OUTBOX_NUMBER_CAPACITY || strpbrk(number, "\t\r\n") ||
        !*text || strlen(text) >= SMS_OUTBOX_TEXT_CAPACITY || strpbrk(text, "\r\n")) return -1;
    length = snprintf(line, sizeof(line), "%s\t%s\n", number, text);
    lock = lock_queue(path, 0);
    if (lock < 0) return -1;
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0600);
    if (fd >= 0) {
        end = lseek(fd, 0, SEEK_END);
        if (end >= 0) {
            do { written = write(fd, line, (size_t)length); } while (written < 0 && errno == EINTR);
            if (written == length) result = 0;
            else if (written > 0) (void)ftruncate(fd, end);
        }
        if (close(fd)) result = -1;
    }
    close(lock);
    return result;
}

static int save_remainder(FILE *input, const char *path)
{
    char next[strlen(path) + sizeof(".XXXXXX")], buffer[4096];
    FILE *output;
    int fd, result = 0;
    size_t length = fread(buffer, 1, sizeof(buffer), input);
    if (ferror(input)) return -1;
    if (!length) return unlink(path);

    snprintf(next, sizeof(next), "%s.XXXXXX", path);
    fd = mkstemp(next);
    if (fd < 0) return -1;
    output = fdopen(fd, "w");
    if (output) {
        do {
            if (fwrite(buffer, 1, length, output) != length) { result = -1; break; }
            length = fread(buffer, 1, sizeof(buffer), input);
        } while (length);
        if (fclose(output) || ferror(input)) result = -1;
        if (!result && !rename(next, path)) return 0;
    } else close(fd);
    unlink(next);
    return -1;
}

int sms_outbox_pop(const char *path, char *number, size_t number_capacity,
                   char *text, size_t text_capacity)
{
    FILE *input;
    char *line = NULL, *separator;
    size_t capacity = 0, digits, bytes;
    ssize_t length;
    int lock, result = -1;

    if (access(path, F_OK)) return errno == ENOENT ? 0 : -1;
    lock = lock_queue(path, LOCK_NB);
    if (lock < 0) return errno == EWOULDBLOCK ? 0 : -1;
    input = fopen(path, "r");
    if (!input) {
        result = errno == ENOENT ? 0 : -1;
        goto out;
    }
    length = getline(&line, &capacity, input);
    if (length < 0) {
        if (feof(input) && !unlink(path)) result = 0;
        goto out;
    }
    if (save_remainder(input, path) || line[length - 1] != '\n' ||
        memchr(line, 0, (size_t)length)) goto out;
    line[--length] = 0;
    if (length && line[length - 1] == '\r') line[--length] = 0;
    separator = strchr(line, '\t');
    if (!separator) goto out;
    digits = (size_t)(separator - line);
    bytes = (size_t)length - digits - 1;
    if (!digits || digits >= number_capacity || !bytes || bytes >= text_capacity) goto out;
    memcpy(number, line, digits);
    number[digits] = 0;
    memcpy(text, separator + 1, bytes + 1);
    result = 1;
out:
    if (input) fclose(input);
    free(line);
    close(lock);
    return result;
}
