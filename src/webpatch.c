#include "webpatch.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATCH_MARKER "ZXCT_IMS_SEND_PATCH_V1"
#define STATUS_MARKER "ZXCT_IMS_STATUS_PATCH_V1"
#define PATCH_COPY "/mnt/userdata/smsims/web/smslist.js"
#define STATUS_COPY "/mnt/userdata/smsims/web/statusBar.js"
#define PATCH_SOURCE "/etc_ro/web/js/sms/smslist.js"
#define STATUS_SOURCE "/etc_ro/web/js/status/statusBar.js"
/* 旧版注入目标，仅用于卸载时兜底还原 */
#define STATUS_SOURCE_OLD "/etc_ro/web/js/status/device_info.js"
#define PATCH_DIR "/mnt/userdata/smsims/web"

/* Appended to the vendor SMS script. It only acts when the daemon reports IMS. */
static const char patch_script[] =
"\n;/*" PATCH_MARKER "*/"
"\n(function () {"
"\n    var API = location.protocol + \"//\" + location.hostname + \":%u\";"
"\n    var TOKEN = \"%s\";"
"\n    function call(method, path, body, cb) {"
"\n        var x = new XMLHttpRequest();"
"\n        x.open(method, API + path + (path.indexOf(\"?\") < 0 ? \"?\" : \"&\") +"
"\n            \"token=\" + encodeURIComponent(TOKEN), true);"
"\n        x.setRequestHeader(\"Content-Type\", \"application/x-www-form-urlencoded\");"
"\n        x.onreadystatechange = function () {"
"\n            if (x.readyState !== 4) return;"
"\n            var data = null;"
"\n            try { data = JSON.parse(x.responseText); } catch (e) { }"
"\n            cb(x.status, data);"
"\n        };"
"\n        x.send(body || null);"
"\n    }"
"\n    call(\"GET\", \"/status\", null, function (code, st) {"
"\n        if (code !== 200 || !st || !st.use_ims) return;"
"\n        require([\"service\"], function (svc) {"
"\n            if (!svc || svc.__imsSendPatched) return;"
"\n            svc.__imsSendPatched = true;"
"\n            svc.sendSMS = function (opts, ok, fail) {"
"\n                function stop() { if (fail) fail({ errorText: \"send_fail_try_again\" }); }"
"\n                if (!opts || !opts.number || !opts.message) { stop(); return; }"
"\n                var body = \"number=\" + encodeURIComponent(opts.number) +"
"\n                    \"&text=\" + encodeURIComponent(opts.message);"
"\n                call(\"POST\", \"/send\", body, function (code2, res) {"
"\n                    if (code2 !== 200 || !res || !res.id) { stop(); return; }"
"\n                    var tries = 0;"
"\n                    var timer = setInterval(function () {"
"\n                        if (++tries > 120) { clearInterval(timer); stop(); return; }"
"\n                        call(\"GET\", \"/send/\" + res.id, null, function (code3, r) {"
"\n                            if (code3 !== 200 || !r) return;"
"\n                            if (r.state === \"sent\") { clearInterval(timer); if (ok) ok({}); }"
"\n                            else if (r.state === \"failed\") { clearInterval(timer); stop(); }"
"\n                        });"
"\n                    }, 500);"
"\n                });"
"\n            };"
"\n        });"
"\n    });"
"\n})();\n";

/* Appended to the vendor status-bar script: adds an IMS badge right after the
 * signal icon. Clicking it asks for re-registration. */
static const char status_script[] =
"\n;/*" STATUS_MARKER "*/"
"\n(function () {"
"\n    var API = location.protocol + \"//\" + location.hostname + \":%u\";"
"\n    var TOKEN = \"%s\";"
"\n    var ID = \"zxct-ims-status\";"
"\n    function paint(el, color) {"
"\n        el.style.borderColor = color;"
"\n        el.style.color = color;"
"\n        el.textContent = \"IMS\";"
"\n        el.setAttribute(\"tipTitle\", \"点击重新注册 IMS\");"
"\n        if (el.hasAttribute(\"title\")) el.removeAttribute(\"title\");"
"\n    }"
"\n    function showTip(el) {"
"\n        if (el._tip) return;"
"\n        var tip = document.createElement(\"div\");"
"\n        tip.className = \"tooltip in\";"
"\n        tip.appendChild(document.createTextNode(\n"
"\n            el.getAttribute(\"tipTitle\") || \"\"));"
"\n        document.body.appendChild(tip);"
"\n        tip.style.position = \"absolute\";"
"\n        tip.style.display = \"block\";"
"\n        tip.style.zIndex = \"9999\";"
"\n        var r = el.getBoundingClientRect();"
"\n        tip.style.left = (r.left + window.pageXOffset +"
"\n            (r.width - tip.offsetWidth) / 2) + \"px\";"
"\n        tip.style.top = (r.bottom + window.pageYOffset + 5) + \"px\";"
"\n        el._tip = tip;"
"\n    }"
"\n    function hideTip(el) {"
"\n        if (el._tip) { el._tip.parentNode.removeChild(el._tip); el._tip = null; }"
"\n    }"
"\n    function ensure() {"
"\n        var bar = document.getElementById(\"statusBar\");"
"\n        var sig = document.getElementById(\"signal_strength\");"
"\n        var el = document.getElementById(ID);"
"\n        if (el) return el;"
"\n        if (!bar) return null;"
"\n        el = document.createElement(\"span\");"
"\n        el.id = ID;"
"\n        el.className = \"zxct-ims-status\";"
"\n        el.style.cssText = \"margin-left:4px;padding:0 3px;font-size:12px;\" +"
"\n            \"font-weight:700;line-height:16px;border:1px solid #9aa5b1;border-radius:3px;\" +"
"\n            \"color:#9aa5b1;cursor:pointer;vertical-align:middle;\";"
"\n        el.appendChild(document.createTextNode(\"IMS\"));"
"\n        el.setAttribute(\"tipTitle\", \"点击重新注册 IMS\");"
"\n        el.onmouseenter = function () { showTip(el); };"
"\n        el.onmouseleave = function () { hideTip(el); };"
"\n        el.onclick = function () {"
"\n            if (el._busy) return;"
"\n            el._busy = true;"
"\n            paint(el, \"#d98b0b\");"
"\n            var x = new XMLHttpRequest();"
"\n            x.open(\"POST\", API + \"/reregister?token=\" +"
"\n                encodeURIComponent(TOKEN), true);"
"\n            x.setRequestHeader(\"Content-Type\", \"application/x-www-form-urlencoded\");"
"\n            x.onreadystatechange = function () {"
"\n                if (x.readyState === 4) el._busy = false;"
"\n            };"
"\n            x.send(\"action=1\");"
"\n        };"
"\n        if (sig && sig.parentNode === bar) bar.insertBefore(el, sig.nextSibling);"
"\n        else bar.appendChild(el);"
"\n        return el;"
"\n    }"
"\n    function poll() {"
"\n        var el = ensure();"
"\n        if (!el) return;"
"\n        var x = new XMLHttpRequest();"
"\n        x.open(\"GET\", API + \"/status?token=\" + encodeURIComponent(TOKEN), true);"
"\n        x.onreadystatechange = function () {"
"\n            if (x.readyState !== 4) return;"
"\n            var st = null;"
"\n            try { st = JSON.parse(x.responseText); } catch (e) { }"
"\n            if (x.status !== 200) paint(el, \"#9aa5b1\");"
"\n            else if (st && st.ims_registered) paint(el, \"#1f9d55\");"
"\n            else paint(el, \"#9aa5b1\");"
"\n        };"
"\n        x.send(null);"
"\n    }"
"\n    ensure();"
"\n    poll();"
"\n    setInterval(function () { ensure(); poll(); }, 5000);"
"\n})();\n";

static char mounted_targets[4][256];
static int mounted_count;

static int mounted_path(const char *target)
{
    FILE *file = fopen("/proc/mounts", "r");
    char line[512], device[256], directory[256];
    if (!file) return 0;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "%255s %255s", device, directory) != 2) continue;
        if (!strcmp(directory, target)) {
            fclose(file);
            return 1;
        }
    }
    fclose(file);
    return 0;
}

static void remember_target(const char *target)
{
    int i;
    for (i = 0; i < mounted_count; i++)
        if (!strcmp(mounted_targets[i], target)) return;
    if (mounted_count < (int)(sizeof(mounted_targets) / sizeof(mounted_targets[0])))
        snprintf(mounted_targets[mounted_count++], sizeof(mounted_targets[0]), "%s",
                 target);
}

int webpatch_restore(void)
{
    int i, rc = 0;
    for (i = 0; i < mounted_count; i++)
        if (mounted_path(mounted_targets[i]) &&
            umount2(mounted_targets[i], MNT_DETACH))
            rc = -1;
    mounted_count = 0;
    /* 兜底：进程重启前残留的挂载 */
    if (mounted_path(PATCH_SOURCE) && umount2(PATCH_SOURCE, MNT_DETACH))
        rc = -1;
    if (mounted_path(STATUS_SOURCE) && umount2(STATUS_SOURCE, MNT_DETACH))
        rc = -1;
    /* 旧版注入在 device_info.js，升级后要一起还原 */
    if (mounted_path(STATUS_SOURCE_OLD) && umount2(STATUS_SOURCE_OLD, MNT_DETACH))
        rc = -1;
    return rc;
}

static int apply_patch(const char *source, const char *copy, const char *marker,
                       const char *script, const char *token,
                       unsigned short port)
{
    FILE *file;
    long length;
    char *data, *output;
    int written, tail;

    if (mounted_path(source)) {
        remember_target(source);
        return 0;
    }
    file = fopen(source, "rb");
    if (!file) return -1;
    if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
        length > 1024 * 1024 || fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return -1;
    }
    data = malloc((size_t)length + strlen(script) + 256);
    if (!data) {
        fclose(file);
        return -1;
    }
    if (fread(data, 1, (size_t)length, file) != (size_t)length) {
        fclose(file);
        free(data);
        return -1;
    }
    fclose(file);
    data[length] = 0;
    if (strstr(data, marker)) goto overlay;
    output = data + length;
    tail = snprintf(output, strlen(script) + 256, script, port, token ? token : "");
    if (tail < 0) {
        free(data);
        return -1;
    }
    (void)mkdir(PATCH_DIR, 0755);
    file = fopen(copy, "wb");
    if (!file) {
        free(data);
        return -1;
    }
    written = fwrite(data, 1, (size_t)length + (size_t)tail, file) ==
              (size_t)length + (size_t)tail ? 0 : -1;
    fclose(file);
    if (written) {
        free(data);
        return -1;
    }
overlay:
    free(data);
    if (mount(copy, source, NULL, MS_BIND, NULL)) return -1;
    remember_target(source);
    return 0;
}

int webpatch_apply(const char *token, unsigned short port, int enabled,
                   const char *source)
{
    int rc = 0;

    if (!enabled) return webpatch_restore();
    if (!source || source[0] != '/') source = PATCH_SOURCE;
    if (apply_patch(source, PATCH_COPY, PATCH_MARKER, patch_script, token, port))
        rc = -1;
    if (apply_patch(STATUS_SOURCE, STATUS_COPY, STATUS_MARKER, status_script,
                    token, port))
        rc = -1;
    return rc;
}
