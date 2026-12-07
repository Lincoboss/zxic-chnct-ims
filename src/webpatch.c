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
"\n;/*" PATCH_MARKER "*/"
"\n(function (api, sms, status) {"
"\n    var token = '';"
"\n    var tokenExpires = 0;"
"\n    function call(method, path, body, cb, password) {"
"\n        var x = new XMLHttpRequest();"
"\n        x.open(method, api + path, true);"
"\n        x.timeout = 5000;"
"\n        if (body) x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');"
"\n        if (password) x.setRequestHeader('X-IMS-Password', encodeURIComponent(password));"
"\n        else if (token) x.setRequestHeader('X-Auth-Token', token);"
"\n        x.onreadystatechange = function () {"
"\n            if (x.readyState !== 4) return;"
"\n            var data = null;"
"\n            try { data = JSON.parse(x.responseText); } catch (e) { }"
"\n            cb(x.status, data);"
"\n        };"
"\n        x.send(body || null);"
"\n    }"
"\n    function login(action, success, fail) {"
"\n        var password = window.prompt('请输入原厂后台密码以' + action);"
"\n        if (!password) { fail(); return; }"
"\n        call('POST', '/auth', null, function (code, res) {"
"\n            if (code !== 200 || !res || !res.token) { fail(); return; }"
"\n            token = res.token;"
"\n            tokenExpires = Date.now() + 60000;"
"\n            success();"
"\n        }, password);"
"\n    }"
"\n    function installSms() {"
"\n        if (!require.defined('service')) return false;"
"\n        require(['service'], function (svc) {"
"\n            if (!svc || typeof svc.sendSMS !== 'function' || svc.__imsSendPatched) return;"
"\n            var vendorSend = svc.sendSMS;"
"\n            svc.__imsSendPatched = true;"
"\n            svc.sendSMS = function (opts, ok, fail) {"
"\n                var args = arguments, self = this;"
"\n                function stop() {"
"\n                    var cb = fail || ok;"
"\n                    if (cb) cb({errorType: 'sendFail', errorText: 'send_fail_try_again'});"
"\n                }"
"\n                function authorize() { login('发送 IMS 短信', send, stop); }"
"\n                function send() {"
"\n                    var body = 'number=' + encodeURIComponent(opts.number) + '&text=' + encodeURIComponent(opts.message);"
"\n                    call('POST', '/send', body, function (code, res) {"
"\n                        if (code === 401) { token = ''; authorize(); return; }"
"\n                        if (code === 409 && res && res.error === 'not_registered') { vendorSend.apply(self, args); return; }"
"\n                        if (code !== 200 || !res || !res.id) { stop(); return; }"
"\n                        var until = Date.now() + (res.segments || 1) * 95000;"
"\n                        function poll() {"
"\n                            if (Date.now() > until) { stop(); return; }"
"\n                            call('GET', '/send/' + res.id, null, function (status, r) {"
"\n                                if (status === 401 || (r && r.state === 'failed')) stop();"
"\n                                else if (r && r.state === 'sent') { if (ok) ok({result: 'success'}); }"
"\n                                else setTimeout(poll, 500);"
"\n                            });"
"\n                        }"
"\n                        setTimeout(poll, 500);"
"\n                    });"
"\n                }"
"\n                if (!opts || !opts.number || !opts.message) return vendorSend.apply(self, args);"
"\n                call('GET', '/status', null, function (code, st) {"
"\n                    if (code !== 200 || !st || !st.use_ims) vendorSend.apply(self, args);"
"\n                    else if (Date.now() < tokenExpires) send();"
"\n                    else authorize();"
"\n                });"
"\n            };"
"\n        }, function () {});"
"\n        return true;"
"\n    }"
"\n    function updateStatus() {"
"\n        var bar = document.getElementById('statusBar') || document.querySelector('.device_info_container');"
"\n        var el = document.getElementById('zxct-ims-status');"
"\n        if (!bar) return;"
"\n        if (!el) {"
"\n            el = document.createElement('button');"
"\n            el.id = 'zxct-ims-status';"
"\n            el.type = 'button';"
"\n            el.textContent = 'IMS';"
"\n            el.title = '重新注册 IMS';"
"\n            el.style.cssText = 'margin-left:4px;padding:0 3px;font-size:12px;border:1px solid;border-radius:3px';"
"\n            el.onclick = function () {"
"\n                login('重新注册 IMS', function () {"
"\n                    call('POST', '/reregister', null, function (code) {"
"\n                        if (code !== 200) window.alert('无法重新注册 IMS，请检查设备状态。');"
"\n                    });"
"\n                }, function () {});"
"\n            };"
"\n            bar.appendChild(el);"
"\n        }"
"\n        call('GET', '/status', null, function (code, st) {"
"\n            el.style.color = code === 200 && st && st.ims_registered ? '#1f9d55' : '#9aa5b1';"
"\n        });"
"\n    }"
"\n    function init() {"
"\n        if (sms && typeof require === 'function' && typeof require.defined === 'function' && !installSms()) {"
"\n            var waitForService = setInterval(function () {"
"\n                if (installSms()) clearInterval(waitForService);"
"\n            }, 500);"
"\n        }"
"\n        if (status) {"
"\n            updateStatus();"
"\n            setInterval(updateStatus, 5000);"
"\n        }"
"\n    }"
"\n    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', init);"
"\n    else init();"
"\n})('http://' + location.hostname + ':%u', %d, %d);";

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

int webpatch_restore(void)
{
    char copy[96];
    int rc = 0;
    while (mounted_count) {
        mounted_count--;
        if (umount2(mounted_targets[mounted_count], MNT_DETACH)) rc = -1;
        snprintf(copy, sizeof(copy), "%s/%u", patch_dir, (unsigned int)mounted_count);
        unlink(copy);
    }
    if (*patch_dir) rmdir(patch_dir);
    patch_dir[0] = 0;
    return rc;
}

static int patch_page(const char *source, unsigned short port, int sms, int status, int html)
{
    char copy[96], mirror[96] = "", *data = NULL, *tail;
    const char *input = source;
    const char *before = html ? "\n<script>\n" : "", *after = html ? "</script>\n" : "\n";
    FILE *file;
    long length;
    int rc = -1, ok, is_mounted;
    struct stat current, legacy;
    if (mounted_count >= sizeof(mounted_targets) / sizeof(mounted_targets[0]) ||
        strlen(source) >= sizeof(mounted_targets[0])) return -1;
    is_mounted = mounted_path(source);
    if (is_mounted) {
        if (is_mounted < 0 || !html || stat(source, &current) ||
            stat(LEGACY_INDEX_COPY, &legacy) || current.st_dev != legacy.st_dev ||
            current.st_ino != legacy.st_ino) return -1;
        /* Bind the directory to read the vendor index under our older file mount. */
        snprintf(mirror, sizeof(mirror), "%s/vendor", patch_dir);
        if (mkdir(mirror, 0700)) return -1;
        if (mount("/etc_ro/web", mirror, NULL, MS_BIND, NULL)) {
            rmdir(mirror);
            return -1;
        }
        snprintf(copy, sizeof(copy), "%s/vendor/index.html", patch_dir);
        input = copy;
    }
    file = fopen(input, "rb");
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
         fputs(before, file) != EOF && fprintf(file, patch_script, port, sms, status) >= 0 &&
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
    if (*mirror) {
        umount2(mirror, MNT_DETACH);
        rmdir(mirror);
    }
    free(data);
    return rc;
}

int webpatch_apply(unsigned short port, const char *source)
{
    int sms, status;
    if (mounted_count) return 0;
    memcpy(patch_dir, PATCH_DIR, sizeof(patch_dir));
    if (!mkdtemp(patch_dir)) { patch_dir[0] = 0; return -1; }

    if (!source || !*source) source = SMS_SOURCE;
    sms = !patch_page(source, port, 1, 0, 0);
    status = !patch_page(STATUS_SOURCE, port, 0, 1, 0) ||
             !patch_page(BUNDLED_STATUS, port, 0, 1, 0);
    if ((!sms || !status) && !patch_page(INDEX_SOURCE, port, !sms, !status, 1))
        return 0;
    if (!mounted_count) webpatch_restore();
    return sms && status ? 0 : -1;
}
