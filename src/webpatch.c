#define _GNU_SOURCE
#include "webpatch.h"

#include <errno.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATCH_MARKER "ZXCT_IMS_WEB_PATCH_V2"
#define SMS_SOURCE "/etc_ro/web/js/sms/smslist.js"
#define STATUS_SOURCE "/etc_ro/web/js/status/statusBar.js"
#define BUNDLED_STATUS "/etc_ro/web/js/status/device_info.js"
#define INDEX_SOURCE "/etc_ro/web/index.html"
#define LEGACY_INDEX_COPY "/tmp/zxct-ims-index.html"
#define PATCH_DIR "/tmp/zxct-ims-web.XXXXXX"

static const char patch_script[] =
#include "webpatch-script.h"
;

static char patch_dir[sizeof(PATCH_DIR)];
static char mounted_targets[3][256];
static size_t mounted_count;

static int mounted_path(const char *target)
{
    FILE *file = fopen("/proc/mounts", "r");
    char line[512], device[256], directory[256];
    int found = 0;
    if (!file) return -1;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "%255s %255s", device, directory) == 2 &&
            !strcmp(directory, target)) {
            found = 1;
            break;
        }
    }
    fclose(file);
    return found;
}

static int same_file(const char *first, const char *second)
{
    struct stat a, b;
    return !stat(first, &a) && !stat(second, &b) &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

int webpatch_remove_legacy(void)
{
    int mounted;
    if (!same_file(LEGACY_INDEX_COPY, INDEX_SOURCE)) return 0;
    mounted = mounted_path(INDEX_SOURCE);
    if (mounted <= 0) return mounted;
    return umount2(INDEX_SOURCE, 0);
}

int webpatch_restore(void)
{
    char copy[96];
    int rc = 0;
    while (mounted_count) {
        mounted_count--;
        snprintf(copy, sizeof(copy), "%s/%u", patch_dir, (unsigned int)mounted_count);
        if (same_file(copy, mounted_targets[mounted_count]) &&
            umount2(mounted_targets[mounted_count], MNT_DETACH)) rc = -1;
        unlink(copy);
    }
    if (*patch_dir) rmdir(patch_dir);
    patch_dir[0] = 0;
    return rc;
}

static int patch_page(const char *source, unsigned short port, int sms, int status, int html)
{
    char copy[96], *data = NULL, *tail;
    const char *before = html ? "\n<script>\n" : "", *after = html ? "</script>\n" : "\n";
    FILE *file;
    long length;
    int rc = -1, ok;
    if (mounted_count >= sizeof(mounted_targets) / sizeof(mounted_targets[0]) ||
        strlen(source) >= sizeof(mounted_targets[0]) || mounted_path(source) != 0) return -1;
    file = fopen(source, "rb");
    if (!file) goto out;
    if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
        length > 1024 * 1024 || fseek(file, 0, SEEK_SET)) goto read_done;
    data = malloc((size_t)length + 1);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) goto read_done;
    data[length] = 0;
    tail = html ? strcasestr(data, "</body>") : data + length;
    if (html && !tail) tail = strcasestr(data, "</html>");
    if (!tail || strstr(data, PATCH_MARKER)) goto read_done;
    fclose(file);

    snprintf(copy, sizeof(copy), "%s/%u", patch_dir, (unsigned int)mounted_count);
    file = fopen(copy, "wb");
    if (!file) goto out;
    ok = fwrite(data, 1, (size_t)(tail - data), file) == (size_t)(tail - data) &&
         fputs(before, file) != EOF && fputs("\n;/*" PATCH_MARKER "*/\n", file) != EOF &&
         fputs(patch_script, file) != EOF &&
         fprintf(file, "('http://' + location.hostname + ':%u', %d, %d);\n", port, sms, status) >= 0 &&
         fputs(after, file) != EOF &&
         fwrite(tail, 1, (size_t)((data + length) - tail), file) == (size_t)((data + length) - tail);
    if (fclose(file) || !ok || mount(copy, source, NULL, MS_BIND, NULL)) {
        unlink(copy);
        goto out;
    }
    snprintf(mounted_targets[mounted_count++], sizeof(mounted_targets[0]), "%s", source);
    rc = 0;
    goto out;
read_done:
    fclose(file);
out:
    free(data);
    return rc;
}

int webpatch_apply(unsigned short port, const char *source)
{
    int sms, status;
    if (mounted_count) return 0;
    memcpy(patch_dir, PATCH_DIR, sizeof(patch_dir));
    if (!mkdtemp(patch_dir)) { patch_dir[0] = 0; return -1; }

    sms = (source && *source && !patch_page(source, port, 1, 0, 0)) ||
          !patch_page(SMS_SOURCE, port, 1, 0, 0);
    status = !patch_page(STATUS_SOURCE, port, 0, 1, 0) ||
             !patch_page(BUNDLED_STATUS, port, 0, 1, 0);
    if ((!sms || !status) && !patch_page(INDEX_SOURCE, port, !sms, !status, 1))
        return 0;
    if (!mounted_count) webpatch_restore();
    return sms && status ? 0 : -1;
}
