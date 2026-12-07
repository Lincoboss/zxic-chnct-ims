# zxic-chnct-ims

让中兴微随身 Wi-Fi 支持 IMS 短信收发，短信记录保存在原厂数据库中。

支持页面注入的原厂后台会显示 IMS 状态按钮。自定义面板也可以通过本地状态文件或 HTTP API 查询注册状态。

**叠甲：只在 友猫/讯优/新讯4g棒子、格行快充充电宝、纽曼电池机 上测试通过；我手上没有其他的中兴微方案的机器了，不保证中兴微方案通杀**

感谢 damonto 的 [ims-go](https://github.com/damonto/ims-go)，本项目参考了其 ims 实现，也因此选择了 GPLv3 许可证。

警告：本项目大量使用 AI 生成代码，仅在部分实机上验证通过，且代码未经过完整人工 Review。自行承担使用风险。

下面是 AI 生成的 Readme。

---

项目默认启用中国电信、中国联通、中国移动和中国广电。可用 `operators=` 缩小启用范围，例如 `operators=telecom,unicom`。

SIM 命令优先尝试 ZSIM，再尝试 CSIM。每种格式依次尝试设备内部 AT 和原厂 Web AT，身份读取成功后固定使用选中的通路。AKA 鉴权遇到接口故障时，程序会结束当前注册并用下一候选等待新的网络挑战。明确的鉴权拒绝和同步失败不会触发切换。无线驻网和频段选择由调制解调器处理。

## 状态与限制

- 电信卡已在部分设备上验证 IMS 注册、重启自启动和普通短信接收；收到的短信可在原厂界面显示为未读。不同固件的兼容性仍需验证。
- 移动卡已在一台棒子上通过安装版启动脚本完成 IMS 注册，并通过原厂短信页向 10086 发送短信，收到 `RP-ACK` 和运营商回复。该设备在本次验证中只重启了 IMS 服务。
- 已在原厂空短信库设备上创建短信表并写入模拟短信，原厂界面显示正常。
- 短信按设备原有格式明文保存在设备数据库中。IMS 注册和报文完整性按运营商协商实现；当前仅支持 `null` 加密的 ESP，实际协商由网络决定。
- 联通已有早期版本的普通短信验证记录。此次整合后的联通、广电和长短信收发仍需实卡验证。
- 接收短信时，回执路径被拒绝或超时后会尝试原有路径。发送支持 GSM7、UCS2 和最多 5 个分段，每个分段都收到网络的 `RP-ACK` 后才会标记为发送成功。
- 程序确认 SIM 属于已启用的运营商后才访问短信库和 IMS。若 SIM 在启动时尚未就绪，进程可能退出。
- 鉴权前会将最近一次挑战和候选状态保存在 `/mnt/userdata/zxct-ims-start/aka.state`，文件权限为 0600；无法可靠写入时不会发送鉴权命令。运行期间会记住所有已发送的挑战，重启后只保留最近一次，不能识别更早的历史挑战。注册成功后优先使用该次成功的候选。

## 构建

获取源码时初始化 Mbed TLS 子模块：

```sh
git submodule update --init --recursive
```

主机需要 C 编译器、SQLite 开发头文件和 `make`：

```sh
make
make test
```

针对设备构建需要 Linux 构建环境（Windows 可使用 WSL）、ARMv7 软浮点 uClibc 交叉工具链，以及与目标固件兼容的 SQLite、pthread、dl 和 libc 运行库。请自行从目标设备准备这些库；本仓库不包含原厂固件或运行库。

```sh
make arm \
  ARM_CC=/path/to/arm-buildroot-linux-uclibcgnueabi-gcc \
  ARM_STRIP=/path/to/arm-buildroot-linux-uclibcgnueabi-strip \
  ARM_SYSROOT_LIB=/path/to/target-libraries
```

构建得到 `build/zxct-ims.arm` 和默认安装用的 `build/zxct-ims.arm.gz`。对需要通过原厂 Web 使用常规 AT 和 SIM 命令的设备，可用相同参数运行 `make arm-http`，生成 `build/zxct-ims-http.arm`。两种构建都优先通过 IPC 激活 IMS 数据连接。如果目标 SQLite 头文件不在 `/usr/include/sqlite3.h`，可通过 `SQLITE_HEADER` 指定。

## 安装与运行

从项目 Releases 下载适合电脑系统的部署包并解压，具体运营商支持以对应版本说明为准。通过 USB 连接插有 SIM 卡的设备，确保 ADB 已授权、设备有足够的可写空间。Windows 可能需要安装设备的 ADB 驱动；部署包已包含 ADB 程序。

Windows 双击 `install.cmd` 安装，双击 `uninstall.cmd` 卸载。Linux 部署包内的 ADB 适用于 x86-64 电脑；在解压后的目录打开终端，执行 `./install.sh` 安装，执行 `./uninstall.sh` 卸载。如果解压工具没有保留可执行权限，先执行 `chmod +x install.sh uninstall.sh platform-tools/adb`。

脚本在电脑上运行，通过 ADB 将所需文件传入设备并执行设备端安装或卸载脚本。安装程序保留已有的可写启动脚本，并在原厂短信开关为 `no` 时将其设为 `yes`。对于使用 `sms_nv_capability` 的固件，安装程序在该值缺失或为 `0` 时将设备侧短信容量设为 100。安装后需重启设备，重启会短暂断网；启动脚本会将压缩程序解压到内存中的 `/tmp/zxct-ims`，等待网络默认路由后启动。最多等待 180 秒，之后仍会尝试启动；注册未成功时会进行有限次数的重试。

卸载会移除程序、启动入口和鉴权状态文件，并尝试停止正在运行的程序；如果设备不支持停止命令，重启后程序会停止。设备短信数据库、短信功能开关和容量修正会保留。

从源码构建后，也可在仓库根目录使用这些脚本；此时需要在电脑 PATH 中准备 ADB。脚本使用 `build/zxct-ims.arm.gz` 作为程序文件。ADB shell 需要能够写入 `/mnt/userdata` 并执行设备上的 `nv` 命令。

## 原厂后台

点击 IMS 状态按钮可请求重新注册。IMS 已注册且短信中心可用时，兼容的短信页通过 IMS 发送，IMS 不可用时交还原厂发送流程。重新注册和 IMS 发送均通过页面内表单验证原厂后台密码。连续输错五次后需等待五分钟。部分固件隐藏首页的短信入口，可直接访问原厂后台的 `/index.html#msg_main`。

补丁优先加载到独立的原厂脚本，其次使用首页。升级时会移除确认属于旧版的首页挂载，这一步支持无 SIM 设备。

## 配置与 HTTP API

设备配置位于 `/mnt/userdata/smsims/smsims.conf`，每行一个 `键=值`。

| 配置项 | 用途 |
| --- | --- |
| `operators` | 用逗号分隔启用的运营商。可选 `telecom`、`unicom`、`mobile`、`broadnet`。 |
| `smsc` | 短信中心号码。未配置有效号码时依次读取 NV 的 `sms_center_num` 和调制解调器的 `AT+CSCA?`。 |
| `sms_db` | 原厂短信数据库的绝对路径，默认为 `/etc_rw/sms.db`。 |
| `api_port` | 固定 API 端口。默认从 `18765` 至 `18772` 查找可用端口。 |
| `api_token` | API 持久令牌。首启时在配置未提供令牌的情况下尝试生成并写入。 |
| `webinject` | 设为 `0` 可关闭原厂页面注入。 |
| `web_sms_js` | 指定原厂短信脚本的绝对路径，用于适配布局不同的固件。 |

API 使用 HTTP，仅监听设备 `br0` 的 IPv4 地址。发送、查询发送状态和重新注册请求需要 `X-Auth-Token`。集成程序可使用配置中的持久令牌，原厂网页使用 `POST /auth` 将设备后台密码换成短期令牌。

| 请求 | 参数和结果 |
| --- | --- |
| `GET /status` | 查询当前运营商、IMS 注册和短信发送能力。 |
| `POST /send` | 以表单提交 `number` 和 `text`，返回用于查询的短信 `id`。 |
| `GET /send/<id>` | 查询状态 `sending`、`sent` 或 `failed`。 |
| `POST /reregister` | 请求重新注册。发送进行中时返回忙。 |

## 排查

- `/tmp/zxct-ims-autostart.log` 记录自启和 SIM 预检结果。`/tmp/zxct-ims.log` 记录注册、连接和短信回执。
- `/tmp/zxct-ims.status` 中的 `registered` 表示本程序已注册，`starting` 和 `waiting` 表示尚未就绪。应同时确认进程状态。
- `zxct-ims --check-sim` 检查 SIM，仍从标准输入读取原厂后台密码。前台调试也可直接运行解压后的程序，设备管理终端可能回显密码，应使用可信终端。
- `zxct-ims --encode <sca> <number> <text>` 在本地检查短信编码和分段。设备上的 `zxct-ims --send <number> <text>` 可向后台进程排队一条单行短信，发送结果以设备日志和短信库为准。

## 许可证

项目代码采用 [GPL-3.0](LICENSE)，参考 ims-go 进行重写。

## 致谢

- [ims-go](https://github.com/damonto/ims-go)
- [alice-pusher-bot-zxic](https://github.com/Amamiyashi0n/alice-pusher-bot-zxic)
- 酷安 @马水 的联通测试、华正 761B 测试。
