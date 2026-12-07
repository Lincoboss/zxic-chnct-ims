(function (api, sms, status) {
    var token = '';
    var tokenExpires = 0;
    function call(method, path, body, cb, password) {
        var x = new XMLHttpRequest();
        x.open(method, api + path, true);
        x.timeout = 5000;
        if (body) x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
        if (password) x.setRequestHeader('X-IMS-Password', encodeURIComponent(password));
        else if (token) x.setRequestHeader('X-Auth-Token', token);
        x.onreadystatechange = function () {
            if (x.readyState !== 4) return;
            var data = null;
            try { data = JSON.parse(x.responseText); } catch (e) { }
            cb(x.status, data);
        };
        x.send(body || null);
    }
    function login(action, success, fail) {
        var overlay = document.createElement('div');
        overlay.style.cssText = 'position:fixed;top:0;right:0;bottom:0;left:0;z-index:2147483647;display:flex;align-items:center;justify-content:center;background:rgba(0,0,0,.45)';
        var form = document.createElement('form');
        form.style.cssText = 'margin:16px;padding:20px;background:#fff;color:#222;border-radius:4px';
        form.setAttribute('role', 'dialog');
        form.setAttribute('aria-modal', 'true');
        form.setAttribute('aria-label', action);
        var label = document.createElement('label');
        label.textContent = '请输入原厂后台密码以' + action;
        var input = document.createElement('input');
        input.type = 'password';
        input.required = true;
        input.autocomplete = 'current-password';
        input.style.cssText = 'display:block;margin:8px 0 16px';
        label.appendChild(input);
        var submit = document.createElement('button');
        submit.type = 'submit';
        submit.textContent = '确定';
        var cancel = document.createElement('button');
        cancel.type = 'button';
        cancel.style.marginLeft = '8px';
        cancel.textContent = '取消';
        cancel.onclick = function () { document.body.removeChild(overlay); fail(); };
        form.onkeydown = function (event) { if (event.key === 'Escape') cancel.click(); };
        form.onsubmit = function (event) {
            event.preventDefault();
            var password = input.value;
            document.body.removeChild(overlay);
            call('POST', '/auth', null, function (code, res) {
                if (code !== 200 || !res || !res.token) { fail(); return; }
                token = res.token;
                tokenExpires = Date.now() + 60000;
                success();
            }, password);
        };
        form.appendChild(label);
        form.appendChild(submit);
        form.appendChild(cancel);
        overlay.appendChild(form);
        document.body.appendChild(overlay);
        input.focus();
    }
    function installSms() {
        if (!require.defined('service')) return false;
        require(['service'], function (svc) {
            if (!svc || typeof svc.sendSMS !== 'function' || svc.__imsSendPatched) return;
            var vendorSend = svc.sendSMS;
            svc.__imsSendPatched = true;
            svc.sendSMS = function (opts, ok, fail) {
                var args = arguments, self = this;
                function stop() {
                    var cb = fail || ok;
                    if (cb) cb({errorType: 'sendFail', errorText: 'send_fail_try_again'});
                }
                function authorize() { login('发送 IMS 短信', send, stop); }
                function send() {
                    var body = 'number=' + encodeURIComponent(opts.number) + '&text=' + encodeURIComponent(opts.message);
                    call('POST', '/send', body, function (code, res) {
                        if (code === 401) { token = ''; authorize(); return; }
                        if (code === 409 && res && res.error === 'not_registered') { vendorSend.apply(self, args); return; }
                        if (code !== 200 || !res || !res.id) { stop(); return; }
                        var until = Date.now() + (res.segments || 1) * 95000;
                        function poll() {
                            if (Date.now() > until) { stop(); return; }
                            call('GET', '/send/' + res.id, null, function (status, r) {
                                if (status === 401 || (r && r.state === 'failed')) stop();
                                else if (r && r.state === 'sent') { if (ok) ok({result: 'success'}); }
                                else setTimeout(poll, 500);
                            });
                        }
                        setTimeout(poll, 500);
                    });
                }
                if (!opts || !opts.number || !opts.message) return vendorSend.apply(self, args);
                call('GET', '/status', null, function (code, st) {
                    if (code !== 200 || !st || !st.use_ims) vendorSend.apply(self, args);
                    else if (Date.now() < tokenExpires) send();
                    else authorize();
                });
            };
        }, function () {});
        return true;
    }
    function updateStatus() {
        var bar = document.getElementById('statusBar') || document.querySelector('.device_info_container');
        var el = document.getElementById('zxct-ims-status');
        if (!bar) return;
        if (!el) {
            el = document.createElement('button');
            el.id = 'zxct-ims-status';
            el.type = 'button';
            el.textContent = 'IMS';
            el.title = '重新注册 IMS';
            el.style.cssText = 'margin-left:4px;padding:0 3px;font-size:12px;border:1px solid;border-radius:3px';
            el.onclick = function () {
                login('重新注册 IMS', function () {
                    call('POST', '/reregister', null, function (code) {
                        if (code !== 200) window.alert('无法重新注册 IMS，请检查设备状态。');
                    });
                }, function () {});
            };
            bar.appendChild(el);
        }
        call('GET', '/status', null, function (code, st) {
            el.style.color = code === 200 && st && st.ims_registered ? '#1f9d55' : '#9aa5b1';
        });
    }
    function init() {
        if (sms && typeof require === 'function' && typeof require.defined === 'function' && !installSms()) {
            var waitForService = setInterval(function () {
                if (installSms()) clearInterval(waitForService);
            }, 500);
        }
        if (status) {
            updateStatus();
            setInterval(updateStatus, 5000);
        }
    }
    if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', init);
    else init();
})
