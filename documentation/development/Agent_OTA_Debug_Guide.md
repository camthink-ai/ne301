# NE301 自动 OTA 升级与调试指南（Agent 用）

> 本文档面向在本仓库工作的自动化 Agent，总结已实测的 OTA 升级、串口/网络调试、MQTT/低功耗验证与 BLU926 供电/功耗分析全流程。
> **每台设备的 IP、串口 COM 号与自定义密码可能不同**——先核对第 1 节的设备登记表，再执行后续命令。
> 所有命令中的 `<DEV_IP>` `<ADMIN_PW>` `<COMx>` 均为占位符（未改密设备可直接用出厂默认密码 `hicamthink`）。

---

## 1. 设备登记表与默认凭据（先核对这个）

### 1.1 出厂默认凭据与地址

| 项目 | 出厂默认值 | 说明 |
|---|---|---|
| Web / API 管理员账号 | `admin` | HTTP Basic Auth |
| Web / API 默认密码 | `hicamthink` | 源码默认见 `Custom/Core/Security/auth_mgr.h`（`AUTH_MGR_CONFIG_DEFAULT`）及 `Custom/Core/System/json_config_mgr.c` |
| AP / USB RNDIS 默认 IP | `192.168.10.10` | AP 默认 SSID 形如 `NE301_<MAC后6位>`，SSID 与密码可在 UART 串口执行 `ifconfig ap info` 查看 |

### 1.2 常见测试设备登记

| 设备别名 | IP | admin 密码 | UART COM（优先） | USB CDC COM（备用） | 备注 |
|---|---|---|---|---|---|
| lab-93.90 | 192.168.93.90 | 默认 `hicamthink`（改密则问操作者） | （问操作者） | （插 USB 后枚举，见 §5） | PoE 上行，静态地址 |
| （AP / 新设备） | 192.168.10.10 | 默认 `hicamthink`（改密则问操作者） | 115200 bps | — | 出厂默认：AP 热点 / USB RNDIS 共用此地址 |

要点：

- **默认地址** `192.168.10.10` 仅适用于 AP 热点与 USB RNDIS 两种接入；配置了 PoE/Wi-Fi 上行的设备用自己的地址。**不要猜 IP**，不确定时向操作者确认或从串口查看。
- `hicamthink` 为公开固件出厂默认密码；如果实机被操作者改过自定义密码，或使用测试路由器/MQTT 服务器凭据，**私有凭据勿写入任何会提交或外发的文件**（可单独放临时本地笔记）。
- 通过 AP 调试时，若 `192.168.10.10` 突然无法访问，大概率是宿主机与设备 AP 断开（或设备重启/STA 切信道导致 AP 瞬断，或设备已进入休眠）：Windows 下可用 `netsh wlan connect name="<WLAN配置名>" interface="WLAN"` 重连；休眠设备请先用 §6 的 BLU926 断电上电方式拉回配置模式。

---

## 2. 构建产物

在仓库根目录（如 `E:\stm_workspace\ne301`）执行，产物输出在 `build/`：

```bash
make pkg-app    # APP 固件 → build/ne301_App_signed_v<版本>_pkg.bin（约 4MB，增量约 15s）
make pkg-web    # Web 界面 → build/ne301_Web_v<版本>_pkg.bin（约 290–310KB，含 npm/vite 构建）
```

**Windows PowerShell 5.1 构建必看**：直接执行 `make` 可能因缺少 GNU 工具链（`mkdir`/`rm`/`cp` 等）或命令冲突报错，需先将 Git `usr\bin` 前置到当前会话的 `PATH`：

```powershell
$gitBin = (Get-Command git).Source | Split-Path | Split-Path
$env:PATH = "$gitBin\usr\bin;$env:PATH"
make pkg-app VERSION_BUILD=200
```

版本号形如 `4.3.x.<build>`，**build 号由分支提交数派生**：

- 切分支后版本号可能**变小**（如 197 → 160）。HTTP OTA **无降级校验**，照常可刷，仅固件页面显示的版本号变小，不是故障。
- 需要显式控制版本（便于在连续多轮测试中清晰区分固件包）：`make pkg-app VERSION_BUILD=200`。
- 打包脚本会自动写入设备型号（NE301 为 `0x3010`）与分区表 CRC；跨机型包会被设备端拒绝。

---

## 3. OTA 升级流程（核心）

### 3.1 上传 + 重启 + 等待上线

```bash
DEV_IP=<DEV_IP>; ADMIN_PW=hicamthink   # 若设备已改密则替换

# 1. 上传（firmwareType: app | web | ai）
curl -s -m 300 -u admin:$ADMIN_PW -X POST \
  "http://$DEV_IP/api/v1/system/ota/upload?firmwareType=app" \
  -H "Content-Type: application/octet-stream" \
  --data-binary @build/ne301_App_signed_v4.3.2.53_pkg.bin
# 期望: {"success":true,"message":"Upgrade successful"}

# 2. 重启（响应含 delay_seconds；设备约 10–12 秒回来）
curl -s -m 10 -u admin:$ADMIN_PW -X POST "http://$DEV_IP/api/v1/system/restart" \
  -H "Content-Type: application/json" -d '{}'

# 3. 轮询等待上线（AP 接入时如失败需重试 netsh wlan connect）
sleep 10
for i in 1 2 3 4 5 6; do
  V=$(curl -s -m 5 -u admin:$ADMIN_PW "http://$DEV_IP/api/v1/device/info" | grep -o '"software_version":"[^"]*"')
  [ -n "$V" ] && echo "上线: $V" && break
  sleep 10
done
```

### 3.2 各固件类型的重启语义（重要）

| 类型 | firmwareType | 上传后是否需重启 | 说明 |
|---|---|---|---|
| APP | `app` | **必须** | 写入非活动分区并激活，重启后运行新版（经 AP 传 ~4MB 实测约 30s） |
| Web | `web` | **必须** | **Web OTA 必须重启，没有热加载**——上传响应成功 ≠ 生效，界面重启后才换；新界面还依赖配套 APP 的 API |
| AI 检测模型 | `ai` | **必须** | 自动提升为活动模型，运行中的检测模型无法热切（标准固件只有这一个模型槽，**没有模型 B**） |

配套升级（APP+WEB 一起）的推荐顺序：**传 APP → 传 WEB → 重启一次（三类包都必须重启）→ 浏览器 Ctrl+F5 强刷**。

---

## 4. 验证与调试 API 工具箱

**约定：HTTP 状态码恒为 200，错误看响应体** `{"success":false,"error_code":"NOT_FOUND",...}`（未知路径也是这样，不要用 404 判断端点存在性）。

| 用途 | 端点 |
|---|---|
| 固件版本 / 存活探测 | `GET /api/v1/device/info` → `data.software_version`、`data.mac_address` |
| AI 状态 / 参数 / 管线 | `GET /api/v1/ai/status`；`GET`/`POST /api/v1/ai/params`；`POST /api/v1/ai/pipeline/start` & `stop` |
| 图像参数 | `GET` / `POST /api/v1/device/image/config` |
| 网络与通信类型 | `GET /api/v1/system/network/status`；`GET /api/v1/system/network/comm/types` |
| 蜂窝状态与详情 / AT | `GET /api/v1/system/network/cellular/status`；`GET /api/v1/system/network/cellular/info` |
| MQTT 配置与连接状态 | `GET` / `POST /api/v1/apps/mqtt/config` → `data.status.connected`、`data.advanced`、`data.topics` |
| 功耗模式查询 / 切换 | `GET /api/v1/power-mode/config`；`POST /api/v1/power-mode/switch`（`{"mode":"low_power"\|"full_speed"}`） |
| 主动休眠 / 重启 | `POST /api/v1/system/sleep`（空体 `{}`，可能立即断连）；`POST /api/v1/system/restart` |
| 定时抓拍触发器 | `GET /api/v1/work-mode/triggers`；`POST /api/v1/work-mode/timer-trigger` |
| 抓拍上传配置与队列 | `GET`/`POST /api/v1/capture/upload-config`；`GET /api/v1/capture/queue`；`GET /api/v1/capture/records` |
| 全量配置导出 / 导入 | `GET /api/v1/device/config/export`；`POST /api/v1/device/config/import`（导入本身会触发重启） |
| USB 开关与寻址 | `GET /api/v1/device/usb`；`POST /api/v1/device/usb/config`（`enabled`/`follow_ap`/`ip_address`/`netmask`） |
| NTP 配置 | `GET` / `POST /api/v1/system/ntp/config` |
| 日夜模式 / IR 亮度 | `GET` / `POST /api/v1/device/day-night/config`（`ir_brightness: 0` = 夜间 IR 关） |

调试技巧：

- **假死检测**：已知故障模式是"NPU 互斥锁卡死后 API 冻结但看门狗不复位"——用 15 秒间隔连续轮询 `device/info` 2 分钟（8 次），全部 200 才算稳。
- **Web 换包验证**：`curl -H "Cache-Control: no-cache" http://$DEV_IP/` 取 `assets/index-<hash>.js`，哈希变了才算真的换了。
- **配置持久化验证**：改配置 → `POST /system/restart` → 回读确认（曾有过"RAM 钳制覆盖用户设定"的 bug，重启回读是唯一可信验证）。
- **低功耗唤醒上传前置核对**：测 Wi-Fi 低功耗唤醒上传前，先查 `GET /api/v1/capture/upload-config` 的 `upload_network`——若为 `cellular` 且未接 4G 模组，设备唤醒后会因缺蜂窝硬件约 8s 直接回睡、不连 Wi-Fi；测试时先切 `"wifi"`，测完还原原值。
- **定时抓拍 `capture_mode` 枚举值**：在配置 JSON（导入/远程 `config_update`）中 `timer_trigger.capture_mode` 遵循 `aicam_timer_capture_mode_t`：**`0 = NONE`**（会报错 `Unsupported timer capture mode: 0`）、**`1 = interval`**、**`2 = absolute`**；Web API `/work-mode/timer-trigger` 使用字符串 `"interval"` / `"absolute"`。

---

## 5. 串口控制台（看日志 / 断言 / CLI 用）

设备有两种串口，**UART COM 优先**（波特率 `115200`）：

- **UART COM（优先）**：从复位起就有输出，**能捕获完整启动与休眠唤醒日志**；不依赖 USB 功能状态。看开机崩溃、早期断言、低功耗唤醒流程必用这个。
- **USB CDC COM（备用）**：随 USB 枚举才出现，最早的启动日志会丢；且 main ≥ 4.3.1.163 **USB 默认关闭**（省电，NVS 记忆用户选择），新设备/恢复出厂后 CDC 不可用，需先经网络打开 USB 开关（§4 的 `POST /device/usb/config`）。

COM 号每台设备、每次插拔都可能变，先发现再打开：

```bash
python -m serial.tools.list_ports   # 需要 pyserial；或设备管理器里看
```

关键启动 / 唤醒串口里程碑（快速判读当前运行路径）：

- **全速 / 配置模式启动**：`FSBL:` → `BOOT:` → `ap init:` / `wl init:` → `ap up:` → `MAIN:`（约 10–12s）→ `wl up:` → `MQ_START:` → `MQ_CNT:`。
- **低功耗 RTC 快速唤醒**：`FSBL:` → `SNAP:` → `BOOT:` → `wl init:` → `wl up:` → `MQ_START:` → `MQ_CNT:` → `MAIN:` → `SLEEP:`（此路径不启动 `ap init` 与 `web_service`，完整周期约 15s）。

常用串口命令：

- `ifconfig ap info`：查看设备 AP 热点 SSID 与密码。
- `ifconfig cell info` / `ifconfig un info`：查看当前蜂窝网卡状态、IP、模组与射频信息。
- `sleep`：立即按当前定时触发配置对齐进入低功耗休眠。
- 断言格式：`[ASSERT] <相对路径>:<行号> (<函数>): <条件>`——直接按文件行号回源码定位。

---

## 6. BLU926 程控供电与功耗监测（低功耗免人工调试）

当测试台由 **BLU926 USB 源表**（[wicevi/BLU926_PM_TOOL](https://github.com/wicevi/BLU926_PM_TOOL)，USB `VID 0x15A2 / PID 0x300A`）给 NE301 供电时，Agent 可直接完成 **程控开关电源、低功耗休眠唤醒后免人工拉回配置模式、以及 nA～mA 级电流/电量分析**。

### 6.1 安装与安全约束

- 获取工具：`git clone https://github.com/wicevi/BLU926_PM_TOOL.git`（依赖 `pyserial`，MCP 模式需 `mcp`）。
- **电压安全上限**：NE301 电池口供电请使用 **`5000 mV`**（硬件上限 5000 mV，**严禁超压**）。
- **串口互斥**：BLU926 只有一个 CDC 串口，**禁止多进程并发打开**；若通过 MCP 常驻使用，启动 `python -m blu926 serve` 即可在长连接中复用同一会话。

### 6.2 关键硬件陷阱：重新打开串口会复位输出

- **现象**：每次新进程打开 BLU926 串口并执行初始化时，仪器输出会复位为 OFF。因此连续运行独立 CLI 命令（如先 `python -m blu926 voltage 5000`、再 `python -m blu926 on`、再 `python -m blu926 read`）会导致后一条命令把 DUT 断电并读出 ~33 nA。
- **正确做法**：
  1. **只控电源（上电后保持运行）**：在**同一个 Python 进程**中依次调用 `s.set_voltage(5000)` → `s.set_power(True)` → `s.dispose()`。调用 `dispose()` 关闭串口后**输出会保持 ON**，此后**不要**另起进程执行 `blu926 read` / `blu926 doctor`。
  2. **边供电边测功耗**：保持同一个 `Blu926Service` 实例不退出，启动 `s.monitor_start(max_buffer_s=300, log=True)` 持续录制 1 ms 桶 JSONL 日志，期间通过 `monitor_read()` 抽查瞬时窗口，结束后 `monitor_stop()` + `analyze()` 统计休眠/唤醒均流、峰值与电量（`uAh`）。**收尾若需保持设备在线，不要调 `set_power(False)`**，直接 `dispose()` 即可维持 5000 mV 输出。

### 6.3 免人工断电进入配置模式（低功耗测试必看）

NE301 切到 `low_power` 模式并进入 U0 深度休眠后，AP 与 Web 会关闭；通过 BLU926 断电再上电可以让 U0 冷复位（`WAKEUP_SOURCE_OTHER`），自动拉起 AP 进入配置模式执行改配置和 OTA，无需人工按按键。

**重要物理特性**：NE301 在 U0 Standby 深睡时整机仅耗电 **~7.5–9.5 µA**（实测中位数 ~7.6 µA），板载供电电容在深睡态下可支撑 U0 维持几十秒不掉电——若在深睡期间仅断电 15s（甚至未跨越定时唤醒点的 50s），重新上电后 U0 仍保留休眠状态，**不会**进入配置模式。

**推荐恢复策略（按效率排序）**：

1. **唤醒态带载断电（最快、最可靠）**：
   - 保持 5V 供电等待设备下一次 RTC 唤醒（串口看到 `FSBL:` 或 BLU926 电流升至 `> 20 mA`，此时整机带载 ~130–200 mA，Wi-Fi 发射峰值可达 ~450 mA）；
   - 立即 `set_power(False)` 断电 **≥15s**（建议 16s，大负载在毫秒级拉低并放空电源轨电容，确保 U0 彻底掉电复位）；
   - 执行 `set_voltage(5000)` + `set_power(True)`，设备约 **6–12s 内 `ap up`** 进入配置模式。
2. **跨唤醒周期长断电**：
   - 若不监听唤醒时刻，将断电时长设至覆盖至少一次 RTC 定时唤醒（或数分钟），U0 唤醒试图给主控上电时会瞬间放空残余电荷，随后重新 5V 上电即可进入配置模式。

### 6.4 最小可用 Python 片段

```python
import sys, time
sys.path.insert(0, r"<BLU926_PM_TOOL_PATH>")
from blu926.service import Blu926Service

# 1) 仅上电 / 断电重启并保持运行（单进程完成，dispose 后保持 5V 输出）
s = Blu926Service()            # 可传 port="COM16"，省略则自动按 VID/PID 发现
s.set_power(False)
time.sleep(16.0)               # 唤醒态下 ≥15s 即可彻底放电；深睡态请先等唤醒或延长断电
s.set_voltage(5000)
s.set_power(True)
s.dispose()                    # 之后切勿另起进程跑 `blu926 read`，否则会再次断电

# 2) 单会话持续功耗录制 + 休眠/活动分析
s = Blu926Service()
try:
    s.set_voltage(5000)
    s.set_power(True)
    mon = s.monitor_start(max_buffer_s=360.0, log=True)
    time.sleep(180.0)          # 覆盖完整休眠 + RTC 唤醒抓拍上传 + 回睡周期
    stop = s.monitor_stop()
    an = s.analyze("jsonl", stop["log"], sleep_threshold_ua=5000.0)
    print("sleep:", an["sleep_current"], "peak:", an["active_peak"], "charge_uAh:", an["charge_uAh"])
finally:
    s.dispose()                # 保持 5000 mV 供电在线
```

---

## 7. 已知坑清单

1. **commitlint**：提交 subject 必须全小写（husky 钩子，含大写如 "IR" 会被拒）。被拒会中断链式命令——检查后续命令是否真的执行了。
2. **多 Agent 并发工作区与 `lint-staged` 钩子**：本仓库 `core.hooksPath = Web/.husky/_`，`pre-commit` 会触发 `lint-staged` 自动 stash 所有未暂存文件。多 Agent 共用工作区时，切勿粗暴执行整仓 `git commit` 或无路径 `git stash`，隔离储藏务必使用 `git stash push -u -m "..." -- <显式文件清单>`。
3. **版本号跨分支回退**是正常现象（见 §2），OTA 不会被拒。
4. **WEB 上传不会热加载**：上传响应成功后界面仍是旧的，必须重启设备 + 浏览器 Ctrl+F5，再以 bundle 哈希确认换包（即便串口日志打出 assets reloaded 也不算数）。
5. **API 文档同步**：改动 API 相关文件（如 `Custom/Services/Web/api/`）后，必须同步更新 API 文档，否则 GitHub 检查（CI）过不了。
6. **AI 断言卡死**：`pp_*` 后处理 assert 发生在 NPU 互斥锁内，设备假死不复位；网络侧识别方法见 §4，根因定位走 UART 串口（§5）。
7. **AP + STA 共存信道切换瞬断与偶发 SiWx917 CE 池耗尽**：
   - AP 开启同时 STA 关联外部路由器切信道时，串口会出现 1–2 次 `[DHCPS] stopped, lease table cleared` 并导致宿主机 WLAN 瞬断，自动化脚本应自动 `netsh wlan connect` 重试。
   - 极少数软复位场景下，若并发 AP 客户端重连 + STA 切信道导致串口刷屏 `[command_engine] Failed to allocate metadata for CE async response : 25` 且 AP 不可达，直接用 §6 BLU926 5000 mV 断电 ≥15s 冷启即可恢复。
8. **宿主机双网卡路由竞争（AP WLAN + 有线以太网）**：
   - 当宿主机同时连接设备 AP（WLAN `192.168.10.x`）与有线局域网/公网网卡时，WLAN 重连瞬间连接外部 MQTT Broker 可能偶发超时——自动化脚本在重试 MQTT `connect()` 时显式指定有线网卡出口 IP（`bind_address`）可彻底规避。
   - 本地拉起云端管理/OTA 下载服务供设备 STA 拉包时，`PUBLIC_BASE_URL` 必须填宿主机**设备 STA 可达的网卡 IP**（如以太网 IP），不要填 `127.0.0.1` 或仅本机 AP 网段的 `192.168.10.x`。
9. **低功耗配置模式超时自动回睡**：`power_mode=low_power` 时通过断电冷启动进入配置模式，若连续 **90s** 无 Web/HTTP 请求（见 `web_server.c` 的 `web_server_ap_sleep_timer_check()`）会自动重新休眠；执行 OTA 上传期间会自动抑制休眠。
   - 若想主动立即回睡而不等 90s，可调用 `POST /api/v1/system/sleep`（请求可能被直接断连，属正常现象）或在串口执行 `sleep`。
10. **MQTT `retain` 指令防残留**：通过 MQTT `retain` 下发 `reboot`/`ota_update`/`config_update` 测试时，异常中断后务必向控制下行主题发布空 payload 的 retained 消息清空残留，避免设备重启后反复重放指令。
11. **Windows PowerShell 5.1 语法差异**：不支持 `&&` / `||`（用 `;` 并检查 `$LASTEXITCODE`）；向 `git` 传 `stash@{0}` 需加单引号 `'stash@{0}'` 防被解析为脚本块；传给 `python -c` 的嵌套双引号易被剥离，多行脚本建议落临时 `.py` 文件执行。

---

## 8. 命令速查（填好变量即可整段复制）

### 8.1 OTA 升级（bash / Git Bash）

```bash
DEV_IP=192.168.10.10; ADMIN_PW=hicamthink; FW=build/ne301_App_signed_v4.3.2.53_pkg.bin

curl -s -m 300 -u admin:$ADMIN_PW -X POST "http://$DEV_IP/api/v1/system/ota/upload?firmwareType=app" -H "Content-Type: application/octet-stream" --data-binary @$FW
curl -s -m 10 -u admin:$ADMIN_PW -X POST "http://$DEV_IP/api/v1/system/restart" -H "Content-Type: application/json" -d '{}'
sleep 10
curl -s -m 5 -u admin:$ADMIN_PW "http://$DEV_IP/api/v1/device/info" | grep -o '"software_version":"[^"]*"'
```

### 8.2 BLU926 5V 断电重启（PowerShell）

```powershell
$env:PYTHONPATH='<BLU926_PM_TOOL_PATH>'
python -c "import time; from blu926.service import Blu926Service; s=Blu926Service(); s.set_power(False); time.sleep(16); s.set_voltage(5000); s.set_power(True); s.dispose()"
```

### 8.3 Windows 增量构建 APP 并重连 AP（PowerShell）

```powershell
$gitBin = (Get-Command git).Source | Split-Path | Split-Path
$env:PATH = "$gitBin\usr\bin;$env:PATH"
make pkg-app VERSION_BUILD=200

netsh wlan connect name="<WLAN配置名>" interface="WLAN"
```
