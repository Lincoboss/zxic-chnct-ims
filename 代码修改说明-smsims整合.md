# 代码修改说明（smsims 能力整合）

本文说明本次从 `smsims` 合并到本项目的源码改动、配套的构建/部署调整，以及验证结果。

- 对比基线：`dev` 分支提交 `cf608ab`（Update README compatibility and startup details）
- 来源工程：`短信转发\smsims\src\ims`（基于本项目分叉演进）
- 整合原则：保留本项目原有 SIP/注册/鉴权/IPSec 主体，只把新增能力和设备兼容修复合并进来；构建、部署、测试同步适配。

## 1. 改动总览

| 类别 | 内容 |
|---|---|
| 新增 | `operator_plmn.c`、`sms_api.c/.h`、`sms_submit.c/.h`、`webpatch.c/.h` |
| 删除 | `ui_server.c/.h`（旧 HTML 状态页） |
| 修改 | `ims_runtime.c`、`main.c`、`sms_store.c/.h`、`ims_identity.c`、`usim.c`、`ims_pdn.c`、`at_http.c`、`ims_activate.c`、`sms_pdu.c/.h`、`operator_plmn.h`、`ims_digest.c` |
| 构建 | `Makefile` 目标与链接参数、`compat/dlfcn.h` |
| 部署 | `deploy/global.sh`、`deploy/hook.sh`、`install.sh`、`deploy/install-autostart.sh`、`deploy/host-windows.ps1`、`tools/package-release.py`；删除 `deploy/webui.sh`、`deploy/webui.js` |
| 测试 | 更新 `test_usim`、`test_ims_pdn`、`test_modem_info`、`test_ims_identity`、`test_ims_app` |

## 2. 新增功能

### 2.1 多运营商（`operator_plmn.c` / `operator_plmn.h`）

- 从“只判断是否支持 IMSI”升级为“运营商种类 + 启用列表”：
  - 电信 `46003/46005/46011/46012`
  - 联通 `46001/46006/46009`
  - 移动 `46000/46002/46004/46007/46008`
  - 广电 `46015`
- `operators=` 配置整体覆盖启用列表。未配置或无法识别时默认启用电信、联通、移动和广电。
- 短信接收回执按当前连接的结果选择路径，主路径被拒绝或超时后尝试原有路径。
- 提供 `operator_default_plmn()`，用于身份域名回退。

### 2.2 IMS 发短信（`sms_submit.c/.h`、`sms_pdu.c`、`sms_store.c`）

- 新增 MO 发送链路：号码 BCD、GSM7/UCS2 编码、8-bit UDH 长短信拆分、RP-DATA 组包、SIP MESSAGE 构造（带 `+g.3gpp.smsip`）。
- `ims_runtime.c` 新增 `mo_slot` 状态机，按序发送每段。SIP `2xx` 后等待 `RP-ACK`，收到后才推进到下一段。SIP 拒绝、`RP-ERROR`、超时或连接中断会结束此次发送并记录失败。
- 发送记录写入 `sms` 表：`Tag=0` 发送中、`2` 成功、`3` 失败；`GET /send/<id>` 可查询状态。
- 短信中心依次读取 `smsims.conf` 的 `smsc=`、NV 的 `sms_center_num` 和调制解调器的 `AT+CSCA?`。
- 新增离线编码工具：`zxct-ims --encode <sca> <number> <text>`。

### 2.3 JSON API（`sms_api.c/.h`）

- 监听 `br0` 的 IPv4 地址。默认端口 `18765` 被占时依次尝试到 `18772`：
  - `GET /status`：注册状态、运营商、短信能力
  - `POST /send`：提交发送
  - `GET /send/<id>`：查询发送状态
  - `POST /reregister`：触发重新注册
- 写操作与发送状态查询通过 `X-Auth-Token` 鉴权。持久令牌可在 `smsims.conf` 配置，网页通过 `POST /auth` 使用原厂后台密码换取短期令牌。
- 配置项：`api_port`、`api_token`、`webinject`、`web_sms_js`、`sms_db`。

### 2.4 页面注入（`webpatch.c/.h`）

- 运行时通过 bind mount 覆盖原厂页面，优先使用独立脚本：
  - `/etc_ro/web/js/sms/smslist.js`：短信页发送入口
  - `/etc_ro/web/js/status/statusBar.js`：IMS 状态徽标，点击重新注册
- 独立脚本不可用时使用原厂 `index.html`。等原厂页面加载短信服务后检查发送接口。IMS 不可用时沿用原厂发送。进程退出时卸载本次创建的页面挂载。
- 安装和启动时识别并移除旧版首页挂载，恢复过程可在无 SIM 时完成。
- 替代原 `ui_server` 的独立状态页和“重试注册”按钮。

## 3. 设备兼容修复

### 3.1 `usim.c`

- 固件不支持 `AT+CCHO` 时不再放弃 ZSIM，改用基本通道继续。
- ZSIM 优先探测原有 CLA 逻辑通道格式，失败时尝试通过第 3 个参数传入通道，再降到基本通道。
- SELECT MF 接受 `9000`、`61xx` 和 `9Fxx`，`6B00` 不作为成功。
- U15 只接受 `P2=0x0C`：`P2=0x04` 失败后重试 `0x0C`。
- 重试前重置响应缓冲区容量；`+ZSIM/+CSIM` 第 3 个参数接受 `0` 或回显的通道号。

### 3.2 `ims_identity.c`

- SELECT MF、选 AID、选文件在 `P2=0x04` 失败后用 `P2=0x0C` 重试。
- `P2=0x0C` 不返回 FCI 时改用 `AT+CRSM=192,<id>` 读取。
- ISIM 身份不可用时，先确认可切回 USIM，再用 IMSI 推导身份。
- 身份生成前校验运营商是否启用。

### 3.3 `at_http.c`

- IPC AT 回复事件兼容 `0x152f / 0x1530 / 0x1531`。
- 优先内部 IPC，命令失败时再尝试原厂 Web AT。NV 中的 64 位十六进制哈希不会作为登录密码提交给原厂后台。
- 消息队列 key 从高到低扫描（`4659 → 4402`）。

### 3.4 `ims_pdn.c` / `ims_activate.c`

- PDP 探测/激活失败时记录模组原始回复。
- 激活重试间隔为 20 秒。IPC 激活在多轮探测间保留同一队列，最长等待 90 秒。仅在没有现成或状态不明的活跃 IMS 上下文时，IPC 不能完成激活后才尝试 Web AT。
- `ZPDPACT` 事件兼容 `0x1530 / 0x1531`。

## 4. 其他源码改动

### 4.1 `ims_runtime.c`

- 集成 MO 状态机、HTTP API、页面注入、发送记录、短信中心加载。
- 后台模式日志写入 `/tmp/zxct-ims.log`（带时间戳，超 256 KB 清空）。
- 数据库路径改为读取配置 `sms_db`，不再硬编码 `/etc_rw/sms.db`。
- 手动重注册返回 2 后 1 秒重连；连接失败重试 15 秒；PDP 不可用等待 5 秒。

### 4.2 `main.c`

- 移除 `--webui`。
- 新增 `--encode`、`--send`、`--check-sim`。
- 启动时调用 `operator_load_config()` 加载 `operators=`。
- 退出码保持：`1` 通道不可用、`2` 无卡、`3` 运营商未启用。

### 4.3 `sms_store.c/.h`

新增 `sms_store_outgoing()`、`sms_store_outgoing_tag()`、`sms_store_tag()`，用于发送记录入库和状态查询。

### 4.4 `sms_pdu.c/.h`

新增 `sms_gsm7_septets()`：Unicode 码点反向编码为 GSM7 七位组（含扩展表），供发送使用。

### 4.5 `ims_digest.c`

- 兼容两代 Mbed TLS：2.x 使用 `mbedtls_md5_ret()`，3.x 使用 `mbedtls_md5()`（通过 `MBEDTLS_VERSION_MAJOR` 判断）。
- 本项目子模块是 Mbed TLS 3.6；`smsims` 内置的是 2.28.10，两套都能编译。

## 5. 删除 `ui_server` 及部署调整

`ui_server` 的独立 HTML 状态页被 JSON API + 页面注入取代，相关入口一并清理：

- `deploy/global.sh`、`deploy/hook.sh`：移除 `--webui` 启动块和 `webui.sh` 调用，只保留 `--daemon` 启动逻辑。
- `install.sh`、`deploy/install-autostart.sh`、`deploy/host-windows.ps1`、`tools/package-release.py`：不再推送/打包 `webui.sh`、`webui.js`。
- 删除 `deploy/webui.sh`、`deploy/webui.js`。
- `deploy/uninstall-autostart.sh` 保留 `umount /etc_ro/web/index.html` 和清理旧文件，用于老版本升级兜底。
- `tools/build-http-arm.sh` 改用 `make arm-http`，沿用相同 IMS 实现，通过原厂 Web 发送 AT 命令。

## 6. 构建适配

`Makefile`：

- 新增 `operator_plmn.o`、`sms_api.o`、`sms_submit.o`、`webpatch.o`，加入静态库与最终链接；移除 `ui_server.o`。
- 主机编译增加 `-Wno-unused-result`：新版 glibc 给 `write()` 加了 `warn_unused_result`，源码统一 `(void)write()`，与 `-Werror` 冲突。
- ARM 编译：
  - `-Icompat` 引入 `compat/dlfcn.h`（该工具链 sysroot 缺此头文件）。
  - `-fno-use-linker-plugin`、`-fno-lto`：规避工具链自带 `liblto_plugin.so` 损坏。
  - `-nodefaultlibs` + 显式 `-l:libc.so.0 -l:libgcc_s.so.1 -l:libdl.so.0 -l:libpthread.so.0 -l:libsqlite.so` + `--dynamic-linker=/lib/ld-uClibc.so.0`：工具链 sysroot 只有静态 `libc.a`，必须显式使用设备同款动态库。
- `ARM_SOURCES` 同步新增/删除的源文件。

新增 `compat/dlfcn.h`：最小 `dlopen/dlsym/dlclose/dlerror` 声明，供缺少该头文件的 uClibc 工具链使用。

## 7. 测试更新

| 测试 | 调整原因 |
|---|---|
| `test_usim.c` | 覆盖逻辑通道编码探测、基本通道及 `P2=0x0C` 回退。 |
| `test_ims_pdn.c` | 覆盖跨轮询保留队列、活跃上下文探测和 Web 激活回退。 |
| `test_ims_sms_fallback.c` | 覆盖 SIP `202`、匹配 RP 回执、发送失败和超时。 |
| `test_modem_info.c` / `test_ims_identity.c` / `test_ims_app.c` | 覆盖四网默认启用、显式限制和未知运营商。 |

## 8. 验证结果

在 WSL + 项目工具链下执行：

- `make`：主机版本编译通过。
- `make test`：全部用例通过（含 usim、ims_pdn、modem_info、ims_identity、ims_app、registration、transport 等）。
- `make arm`：交叉编译通过，产物：
  - `build/zxct-ims.arm` 约 100 KB
  - `build/zxct-ims.arm.gz` 约 52 KB
- `sh -n`：`install.sh` 与 `deploy/*.sh` 语法检查通过（去除工作区 CRLF 后检查）。

无 SIM 棒子已验证两种 ARM 构建的无卡预检、离线 UCS2 编码、API 端口回退和鉴权，以及原厂首页的注入和恢复。IMS 注册、网络收发和重启自启动仍需实机验证。

## 9. 兼容性与风险

1. 本项目的 SQLite 仍是动态链接（`-l:libsqlite.so`），与 `smsims` 的内置/随包/精简三模式打包不同；如果需要静态 SQLite 产物，应继续使用 `smsims/build-ims.sh`。
2. 发送功能是新增链路，依赖网络接受 `RP-DATA over IMS`；失败会记录在 `/tmp/zxct-ims.log`。
3. 中国移动已有实卡 IMS 注册记录，中国广电仍需实卡验证。
4. 页面注入依赖固件页面结构（`smslist.js`、`statusBar.js`）；页面改版时注入会失效，但不影响 IMS 收短信。
5. 旧版本可能残留 `/etc_ro/web/index.html` 挂载和 `webui.sh/js`；卸载脚本已保留兜底清理。

## 10. 文件清单

- 新增：`src/operator_plmn.c`、`src/sms_api.c`、`src/sms_api.h`、`src/sms_submit.c`、`src/sms_submit.h`、`src/webpatch.c`、`src/webpatch.h`、`compat/dlfcn.h`
- 删除：`src/ui_server.c`、`src/ui_server.h`、`deploy/webui.sh`、`deploy/webui.js`
- 修改：`src/ims_runtime.c`、`src/main.c`、`src/sms_store.c`、`src/sms_store.h`、`src/ims_identity.c`、`src/usim.c`、`src/ims_pdn.c`、`src/at_http.c`、`src/ims_activate.c`、`src/sms_pdu.c`、`src/sms_pdu.h`、`src/operator_plmn.h`、`src/ims_digest.c`、`Makefile`、`install.sh`、`deploy/global.sh`、`deploy/hook.sh`、`deploy/install-autostart.sh`、`deploy/host-windows.ps1`、`compat/http-at/main.c`、`tools/package-release.py`、`tests/test_usim.c`、`tests/test_ims_pdn.c`、`tests/test_modem_info.c`、`tests/test_ims_identity.c`、`tests/test_ims_app.c`
