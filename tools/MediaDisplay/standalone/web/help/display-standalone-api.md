# MergePlayer 独立模式 HTTP 接口文档（v1.8.06）

> 适用对象：display 独立程序 `MergePlayer.exe`（Android 同源包 `com.flow.display`）的
> standalone HTTP 控制面（StandaloneBase）。
> 网页编排台（`bin/display/web/`）本身也只消费这组 REST API——第三方集成（运营平台、自动化脚本、
> 集中管控）按本文档直接调用即可，与网页能力完全同源。
> 注：程序早期由 `media_display` 更名为 **FlowDisplay**（exe/CMake target/包名；
> 文档旧称同义）；2026-12-11 品牌统一再次更名为 **MergePlayer**（exe/数据目录
> `<文档>\MergePlayer\`，本文化同步；API 端点与 JSON 结构不变）。版本以
> `GET /api/v1/status` 返回的 `version` 为准（当前 `1.8.06`）。

---

## 1. 概述

| 项 | 说明 |
|---|---|
| 基础地址 | `http://<display主机>:<端口>/api/v1/...` |
| 默认端口 | `8995`（config.ini `[standalone] http_port`，`0 = 禁用 HTTP 控制面`） |
| 程序版本 | `1.8.06`（`GET /api/v1/status` 的 `version` 字段返回，源码 `DISPLAY_VERSION`） |
| 传输格式 | JSON（UTF-8）；文件上传支持 `multipart/form-data` 与 raw 二进制两路 |
| CORS | 预检 `OPTIONS` 全放行，允许任意来源（`Access-Control-Allow-Origin: *`） |
| 端口独占 | Windows：监听 socket 禁用 `SO_REUSEADDR`，同端口双绑必然失败（防静默双实例分流）；Linux/Android：开 `SO_REUSEADDR` 但 POSIX 语义仅放行 TIME_WAIT 段重绑（Activity 重建场景），LISTENING 仍独占——两平台的「再绑必须失败」独占自检均成立 |

### 1.1 响应信封（所有 API 统一）

成功：

```json
{ "ok": true,  "data": <业务载荷>, "error": null }
```

失败：

```json
{ "ok": false, "data": null, "error": { "code": "NOT_FOUND", "message": "时间轴不存在: tl-1" } }
```

### 1.2 模式门禁（重要）

节点有两种运行模式（config.ini `[node] mode`，网页设置页可切换）：

| 模式 | 可用 API |
|---|---|
| **standalone（独立模式）** | 全部接口 |
| **sync（同步模式，Editor 受控）** | 仅：`GET /status`、设置读写、MPCDI 组、`POST /system/restart`、`GET /logs`、静态页 |

sync 模式下访问时间轴/播放/媒体库接口一律返回：

```
409 { "error": { "code": "MODE_FORBIDDEN", "message": "当前为同步模式（Editor 受控）——…" } }
```

> MPCDI 与 system/restart 刻意放在门禁**之前**：sync 受控下 display 仍有本机输出校准能力，
> 且「同步切回独立」正是靠 restart 接口，收进门禁会形成死锁。
> 授权端点（`/api/v1/license*`）与日志同在门禁之前——授权页自己不能再被授权状态挡住。

### 1.3 时间单位

所有时间字段一律 **微秒（μs）**，int64。`duration_us=1500000` 即 1.5 秒。

### 1.4 静态资源

非 `/api/v1/` 路径按 `web/` 目录静态托管（`/` → `index.html` 即网页编排台）；含 `..` 的路径 400 拒绝。
网页图标：`favicon.png`（32px，安卓浏览器 PNG 优先）→ `favicon.ico`（旧内核 fallback）→
`apple-touch-icon.png`（iOS 主屏，180px）——与 exe/任务栏/待机卡同一图标源。

### 1.5 待机画面（显示行为，与 API 无关但便于排障）

节点待机（无场景，或场景/时间轴无任何可画内容）且**从未播放过内容**时，输出屏居中显示待机卡：
Flow 播放图标 + 控制面地址行（`http://<本机IP>:<http_port>/`；HTTP 控制面禁用时显示 player_id）。
排障时屏幕上的地址即本 API 的入口；首次播放后待机卡永久撤下，回黑屏。

### 1.6 运行日志分级（`GET /api/v1/logs`）

display 进程全部 stdout/stderr（含三方库输出）重定向进环形缓冲，按行给出 `level`：

| 级别 | 含义 | 典型场景 |
|---|---|---|
| `info` | 常规运行信息 | 启动参数、配置读取、状态心跳、正常路径切换 |
| `warn` | 影响内容呈现、但进程仍在运行 | 无场景/无帧可画（`scene=null`）、丢帧、素材缺失、解码/渲染回退（`falling back`）、失联超时（`timeout`/`OFFLINE`）、断线重连 |
| `error` | 硬失败，通常需人工介入 | `failed`/`error`/`exception`（shader 编译失败、startup failed、场景加载失败） |

判序为 `error` → `warn` → `info`：同时含失败与告警措辞的行按 `error` 计。网页「运行日志」窗口
据此给三档不同底色，关键字过滤仍针对日志正文。

---

## 2. 状态

### `GET /api/v1/status`

运行状态快照（网页 250ms 轮询；两模式可用）。

**data 字段：**

| 字段 | 类型 | 说明 |
|---|---|---|
| `version` | string | display 程序版本号，如 `"1.8.06"` |
| `mode` | string | `"standalone"` \| `"sync"`（当前**生效**模式） |
| `player_id` | string | 本机节点 id |
| `active_timeline` | string | 当前激活（播放中）时间轴 id，空 = 待机 |
| `default_timeline` | string | 开机默认时间轴 id |
| `state` | int | 0=Idle 待机 1=Playing 播放中 2=Paused 已暂停 |
| `state_name` | string | `"Idle"` / `"Playing"` / `"Paused"` |
| `playhead_us` | int64 | 当前播放头（μs） |
| `timeline_count` | int | 已注册时间轴数 |

示例：

```bash
curl http://127.0.0.1:8995/api/v1/status
```

```json
{ "ok": true, "data": { "version": "1.8.06", "mode": "standalone", "player_id": "vertest",
  "active_timeline": "", "default_timeline": "", "state": 0, "state_name": "Idle",
  "playhead_us": 0, "timeline_count": 0 }, "error": null }
```

---

## 3. 设置

### `GET /api/v1/settings`

config.ini 已知键快照（缺文件/缺键 = 内置默认）。两模式可用。

**data 字段：**

| 字段 | 说明 |
|---|---|
| `mode` | 顶层：当前生效模式（同 status.mode） |
| `screens` | 本机显示器枚举数组：`[{index, w, h, primary}]`（序 = EnumDisplayMonitors，与 `--screen=N` 同源） |
| `lan_ifaces` | 本机网卡枚举数组：`[{ip, name}]`（网页「组播网卡」下拉数据源） |
| `node` | `{ mode }`（ini 侧登记值；当前生效值见顶层 `mode`） |
| `display` | 显示端参数（见下表） |
| `standalone` | 独立模式参数（见下表） |

**display 分组键：** `player_id`、`listen_port`(默认17100)、`assets_root`、
`asset_workers`(3)、`render_fps`(60)、`render_backend`(gl/soft)、`hw_accel`(默认 auto)、`screen`(-1=主屏)、
`fullscreen`、`borderless`(1)、`topmost`(1)、`window_x/y/w/h`、`report_interval_ms`(250)、`diag_interval_ms`(5000)、
`pairing_code`、`audio_enable`(1)、`audio_device`、`audio_volume`(0~1)、`mcast_localaddr`(空=自动探测)

**standalone 分组键：** `http_port`(8995)、`max_upload_mb`(2048)、`timelines_dir`、`default_timeline`

> 数值键缺省值仅指 GET 兜底；config.ini 未写该键时运行时同样用此默认。

### `PUT /api/v1/settings`（POST 同义）

逐键白名单校验后落盘 config.ini。**body = 与 GET 同构的分组对象**，允许部分键。

**校验规则：**

- 白名单外分组 → `"<sec>:非法分组"`；白名单外键 → `"<sec>.<key>:未知键"`
- `node.mode` 仅 `standalone` / `sync`
- `render_backend` 仅 `gl` / `soft`；`hw_accel` ∈ d3d11va/cuda/nvdec/vaapi/mediacodec/auto/soft/off/none
- `audio_volume` 为 0~1 的小数，落盘后立即透传音频输出（无需重启）
- 整数键必须是整数；`*port*` 键值域 0~65535；其余 -1 ~ 1e8
- `display.screen` 专项校验：-1=主屏，0..N-1=本机显示器枚举序（越界报本机显示器数）
- 值含换行 → 拒绝

**data 字段：**

| 字段 | 说明 |
|---|---|
| `saved` | 成功落盘键数 |
| `need_restart` | 恒 `true`（提示端口/模式/渲染类改动需重启 display 进程生效，可调 `POST /system/restart`；`audio_volume` 例外，落盘同时已实时生效） |
| `errors` | 失败明细拼接（空串 = 全部成功） |

部分成功时 HTTP 状态码为 **207**（`errors` 非空），全成功 200。

```bash
curl -X PUT http://127.0.0.1:8995/api/v1/settings \
  -H "Content-Type: application/json" \
  -d '{"standalone":{"default_timeline":"tl-1"},"display":{"render_fps":30}}'
```

```json
{ "ok": true, "data": { "saved": 2, "need_restart": true, "errors": "" }, "error": null }
```

---

## 4. 系统

### `POST /api/v1/system/restart`

优雅重启 display 进程（置退出标志 → 主循环走完整析构链 → CreateProcess 拉起新实例接力，端口零冲突）。
两模式可用。**POST 返回即重启已触发**，连接随后中断属预期，客户端应以轮询 `/status` 恢复为准。

宿主未装配重启能力（单测/嵌入式）时返回 `503 RESTART_UNSUPPORTED`。

```json
{ "ok": true, "data": { "restarting": true }, "error": null }
```

---

## 5. 输出校准 MPCDI（两模式可用）

单槽存储：上传的校准包替换 `current`（新包顶旧包）。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/mpcdi` | 当前状态 |
| GET | `/api/v1/mpcdi/packages` | 已上传包列表 |
| GET | `/api/v1/mpcdi/packages/{id}/regions` | 包内 region 目录 |
| GET | `/api/v1/mpcdi/packages/{id}/metadata` | viewer metadata 面板数据 |
| POST | `/api/v1/mpcdi/upload` | 上传包（multipart `name=file` 优先 / raw 兜底）；接受 `.mpcdi`/`.zip` |
| POST | `/api/v1/mpcdi/enable` | 启用变形融合 |
| POST | `/api/v1/mpcdi/disable` | 停用（撤几何 + 会话落盘，重启后恢复关闭态） |

**GET /api/v1/mpcdi → data：**

```json
{
  "enabled": false,
  "package_id": null,        // 启用中的包 id
  "region": null,            // 主 region（展示用）
  "baker": "native",
  "cache_dir": "<文档>\\MergePlayer\\mpcdi_cache",
  "manifest": null,          // 最近构建 manifest（JSON 或 null）
  "session": null            // 持久化会话（重启恢复用）
}
```

**GET /packages → data：** `{ "packages": [{ "id", "name", "path", "size" }] }`

**POST /upload → data：** `{ "uploaded": true, "package_id": "current" }`

**POST /enable 请求体：**

```json
{
  "package_id": "current",
  "regions": "r1,r2",              // 参与 region（逗号分隔）；自定义摆放时 = 摆入格子的 region 去重集
  "layout": {                      // 自动排列 = 预设 mode；自定义摆放 = grid + slots
    "mode": "grid",                // grid | row | column | cols2 | cols3 | cols4
    "cols": 2, "rows": 1,          // 自定义摆放网格（mode=grid 时有效）
    "slots": ["r1", "", "r2", ""]  // 行优先逐格摆放；空串 = 该格留白不投影；slots 优先于 regions csv
  },
  "options": {
    "alpha_linearize": true,       // alphaMap 按 gamma 2.2 线性化（包标注 gammaEmbedded 时）
    "flip_y": false,               // 源内容上下镜像（warp 输出 uv.y 取反）
    "flip_screen_y": false,        // 变形整体上下翻转（warp 查表 y 镜像）
    "blend_enabled": true          // false 时不乘 alphaMap（全 1 占位）
  }
}
```

成功 → data = 启用后的 status（`enabled:true`）。失败 → `400 MPCDI_ENABLE_FAILED`（包不存在/渲染线程未就绪等）。

### 5.1 授权门禁（2026-12-24）

MPCDI **写操作**（`upload` / `enable` / `disable`）需要授权，未授权一律：

```
403 { "error": { "code": "LICENSE_REQUIRED",
      "message": "投影校正需要授权：请在 设置 → 授权 中完成激活（扫码 → 下载 license.lic → 导入），或联系运维放置授权文件" } }
```

> 仅「输出校准（MPCDI 投影校正）」需要授权；播放/编排/媒体库全链不受影响。
> 授权文件两处候选（校验优先序）：① `<文档>\MergePlayer\license.lic`（网页导入落盘目标）
> ② exe 旁 `license.lic`（运维放置的部署形态）。授权状态每次校验实时重读授权文件。
> GET 类端点不受门禁限制（`/mpcdi` 状态查询恒可用）。

### 5.2 授权端点（两模式均开放，不受模式门禁与授权状态限制）

**GET /api/v1/license** → data：

| 字段 | 说明 |
|---|---|
| `authorized` | 当前是否已授权（实时校验授权文件） |
| `available` | 授权组件是否可用（`false` = 本机缺 licensingclient.dll，fail-closed 恒未授权，网页提示「部署缺授权组件」） |
| `machine_code` | 本机机器码（16 位 Crockford Base32，如 `4JAV-CSM2-5G0P-Q8T9`） |
| `product_code` / `edition` | 产品编码 `mergeplayer` / 版本编码（= 程序版本 `1.8.06`，签发 .lic 时须逐字一致） |
| `activation_url` | 激活页自拼 URL（`https://technology.fangte.com/?m=<机器码>&n=<产品>&v=<版本>`；未授权时网页授权区直接内嵌此 URL 的二维码，激活链接需微信扫码打开） |
| `license_path` | 数据区授权文件路径（网页导入落盘目标） |
| `lic_type` / `expires_at` / `customer_code` | 授权类型 / 到期日（截到日期）/ 客户编码——来自授权文件载荷摘要，**仅已授权时有值** |

```json
{ "ok": true, "data": { "authorized": false, "available": true,
  "machine_code": "4JAV-CSM2-5G0P-Q8T9", "product_code": "mergeplayer", "edition": "1.8.06",
  "activation_url": "https://technology.fangte.com/?m=…&n=mergeplayer&v=1.8.06",
  "license_path": "C:\\Users\\…\\Documents\\MergePlayer\\license.lic",
  "lic_type": "", "expires_at": "", "customer_code": "" }, "error": null }
```

**POST /api/v1/license/import** —— 导入授权。body = `.lic` 文件文本（raw 直传，网页 FileReader 用这路）
或 `{"token":"LP1.…"}`（脚本便利路）。流程：验签预检（机器码绑定 + 产品/版本逐字比对 + 有效期）→
临时文件 + rename 原子落盘到数据区 → 落盘后整文件回验。成功 `{ "authorized": true }`；
失败 `400 LICENSE_INVALID`（message = SDK 拒绝原因，如「机器码不匹配」「产品不匹配」「授权已过期」）。

**POST /api/v1/license/clear** —— 删除数据区 `license.lic`（网页「清除授权」按钮；exe 旁运维放置的
授权文件不受影响）。成功 `{ "authorized": false }`；无授权文件可删 → `400 LICENSE_CLEAR_FAILED`。

---

## 6. 时间轴（仅独立模式）

### 时间轴文档结构（编辑态真相，整文档读写）

```json
{
  "id": "tl-1",                    // = 文档文件名（<timelines_dir>/<id>.json）；创建时可显式指定
  "name": "开场视频",              // 必填非空
  "loop": false,
  "stop_position_us": 0,           // 出点；0 = 用场景末尾
  "rev": 3,                        // 乐观锁版本号（见 PUT）
  "scene": {
    "canvas_w": 1920, "canvas_h": 1080,
    "tracks": [
      {
        "name": "轨 1",
        "clips": [
          {
            "file": "assets/intro.mp4",   // 媒体片段：相对 assets_root 的路径；文本片段用 text
            "text": "",                   // 字幕内容（file 与 text 二选一）
            "start_us": 0,                // 片段起点（时间轴时间）
            "duration_us": 5000000,
            "in_us": 0,                   // 素材入点
            "x": 0, "y": 0,               // 画布像素，左上原点
            "w": 0, "h": 0,               // 绘制尺寸；0/缺省 = 素材自然尺寸
            "opacity": 1.0,
            "z": 0,                       // 轨内层级 0~999，大者在上
            "rotation": 0,                // 度，顺时针，绕中心
            "crop_l": 0, "crop_r": 0, "crop_t": 0, "crop_b": 0,
            "fade_in_us": 0, "fade_out_us": 0
          }
        ]
      }
    ]
  }
}
```

素材路径相对 `assets_root` 解析；`assets_root` 为空时默认 `<文档>\MergePlayer\assets`（不是 exe 目录）。

**id 规则**（S2-1 路径穿越防线）：非空且 ≤128 字节；拒绝路径分隔符 `/ \`、盘符冒号、`..` 分量、
Windows 文件名非法字符 `< > : " | ? *` 与控制字符；中文放行。id 即文档文件名——静默改名会破坏
id↔文件一致性，故非法 id 一律 `400 ID_INVALID`。

### `GET /api/v1/timelines`

列表（含活跃/默认标记与时长概要）：

```json
[{ "id": "tl-1", "name": "开场", "loop": true, "stop_position_us": 0,
   "duration_us": 62000000, "is_active": true, "is_default": true,
   "note": "" }]
```

`note` 非空 = 装配降级/不可直接播放（如素材未就位），列表据此显示失效标记。

### `POST /api/v1/timelines`

创建。body = 时间轴文档（`id` 可选，缺省自动生成 `tl-N`）。

| 场景 | 响应 |
|---|---|
| 成功 | 200 `{ "created": true, "id": "tl-3", "note": "", "rev": 0 }` |
| 文档 > 上限（默认 256KB） | 413 `PAYLOAD_TOO_LARGE`（媒体文件请走 /library 上传） |
| 解析失败 | 400 `BAD_REQUEST` |
| name 为空 | 400 `NAME_INVALID` |
| 显式 id 非法 | 400 `ID_INVALID` |
| id 冲突 / 大小写折叠冲突（NTFS） | 409 `CONFLICT` |

装配为 best-effort：空时间轴、素材未就位均可创建（`note` 提示），播放时才校验场景。

### `POST /api/v1/timelines/import`

导入编辑器 `.show` 工程（M5 工程互通）。multipart `name=file` 优先，raw body（即 .show JSON 文本）兜底。
ShowFileIO 校验（pb + 引用完整性）→ 逆向映射网页文档（Live 片段/自定义 tween 跳过并写进 `note`；
name 取文件名去扩展名）。

成功 → `{ "imported": true, "id", "name", "note" }`。

### `GET /api/v1/timelines/{id}`

读文档。网页编排的条目返回完整文档（含 `rev`）；`.show`/ini 装配的只读条目返回
`{ id, name, loop, stop_position_us, "scene": null, "readonly": true }`。

### `PUT /api/v1/timelines/{id}`

整体替换更新（装配 + 活跃时间轴场景热更新，播放头连续推进不回锚）。

**乐观锁**：body 携带 `rev`，与磁盘现行 rev 不等 → `409 CONFLICT`（文档已被其他窗口修改，刷新重取）。
兼容：双方 rev=0（旧文档/旧客户端）放行，首次保存后 bump。响应回传新 rev。

| 场景 | 响应 |
|---|---|
| 成功 | 200 `{ "updated": true, "id", "note", "rev": 4 }`（活跃条目即时热换场景） |
| rev 冲突 | 409 `CONFLICT` |
| 不存在 | 404 `NOT_FOUND` |
| 超 256KB | 413 `PAYLOAD_TOO_LARGE` |

### `DELETE /api/v1/timelines/{id}`

删除（活跃时间轴先自动停播）。`{ "deleted": true, "id" }`。

### `POST /api/v1/timelines/{id}/play`

启动播放（唯一活跃仲裁；启动即激活）。

| 场景 | 响应 |
|---|---|
| 成功 | 200 `{ "playing": true, "id" }` |
| 不存在 | 404 `NOT_FOUND` |
| 存在但播不了（未装配场景等） | 500 `ASSEMBLE_FAILED` |

### `POST /api/v1/timelines/{id}/set-default`

设为开机自动播放（config.ini `[standalone] default_timeline` 落盘持久）。不存在 → 404。

```json
{ "ok": true, "data": { "default": "tl-1", "note": "" }, "error": null }
```

### `GET /api/v1/timelines/{id}/export`

导出 `.show` 工程文件（`Content-Disposition: attachment; filename="<id>.show"`）。
混合轨道按素材类型拆分 + z 层级重编（保证导入回环保序）。

---

## 7. 播放控制（仅独立模式）

统一 `POST /api/v1/playback/<action>`：

| 动作 | 请求体 | 响应 data |
|---|---|---|
| `/playback/pause` | — | `{ "paused": true }`（冻结于当前播放头） |
| `/playback/resume` | — | `{ "playing": true }`（从当前播放头重锚起播；Playing 态幂等） |
| `/playback/seek` | `{"to_us": 1500000}`（必填，≥0） | `{ "seeked": true }` |
| `/playback/stop` | — | `{ "stopped": true }`（回待机，播放头归零） |

缺 `to_us` / 越界 → `400 BAD_REQUEST: missing to_us`。

---

## 8. 媒体库（仅独立模式）

素材根目录 = config.ini `[display] assets_root`（空 = `<文档>\MergePlayer\assets`）；上传落盘拍平到根目录。

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/v1/library(?q=<关键词>)` | 列表（按 id/name 大小写不敏感子串过滤） |
| POST | `/api/v1/library/refresh` | 重扫素材目录，返回最新列表 |
| POST | `/api/v1/library/upload` | 上传素材（两路） |
| GET | `/api/v1/library/{id}` | 素材详情 |
| DELETE | `/api/v1/library/{id}` | 删除素材 |

**GET /library → data：**

```json
{
  "root": "…/display/assets",
  "scanned_at": 1763168000,
  "count": 3,
  "items": [
    { "id": "intro.mp4", "name": "intro.mp4", "path": "…/assets/intro.mp4",
      "size": 10485760, "mtime": 1763160000, "duration_us": 62000000, "kind": "video" }
  ]
}
```

`kind` 按扩展名判定：图片（jpg/png/webp/bmp/gif/tif/tiff/jxl/avif）= `image`；
音频（mp3/wav/flac/aac/m4a/ogg/opus/wma）= `audio`；其余 = `video`。

**上传两路：**

1. `multipart/form-data`，文件部件名 `file`（网页用这路）；
2. raw 二进制直发 body，文件名经 `X-Filename` 请求头或 `?filename=` 查询参数。

响应：`{ "uploaded": true, "id", "name", "size", "kind", "count" }`。
超上限（`[standalone] max_upload_mb`，0=不限）→ `413`；非法文件名（路径穿越）→ `400 PATH_DENIED`。

DELETE 响应：`{ "deleted": true, "id", "count" }`；不存在 → 404。

---

## 9. 错误码汇总

| HTTP | code | 触发场景 |
|---|---|---|
| 400 | `BAD_REQUEST` | JSON 解析失败 / 缺必填字段 / 文件名非法 |
| 400 | `ID_INVALID` | 时间轴 id 含路径穿越或非法字符 |
| 400 | `NAME_INVALID` | 时间轴名称为空 |
| 400 | `PATH_DENIED` | 上传文件名路径穿越 / 静态路径含 `..` |
| 400 | `LICENSE_INVALID` | 授权导入被拒（验签/机器码/产品/版本/有效期，message=SDK 原因） |
| 400 | `LICENSE_CLEAR_FAILED` | 清除授权失败（数据区无授权文件 / 删除失败） |
| 403 | `LICENSE_REQUIRED` | MPCDI 写操作（upload/enable/disable）在未授权时被拒 |
| 400 | `MPCDI_ENABLE_FAILED` | 包不存在 / 渲染线程未就绪 / 构建失败 |
| 404 | `NOT_FOUND` | 时间轴 / 素材 / MPCDI 包不存在 |
| 404 | `NOT_FOUND`（api 级） | 未知 API 路径 |
| 405/404 | — | 路径存在但方法不匹配（落到 404） |
| 409 | `MODE_FORBIDDEN` | sync 模式下访问编排面（时间轴/播放/媒体库） |
| 409 | `CONFLICT` | id 冲突（含大小写折叠） / PUT 乐观锁 rev 冲突 |
| 413 | `PAYLOAD_TOO_LARGE` | 时间轴文档超 256KB / 上传超 max_upload_mb |
| 500 | `INTERNAL` | 落盘失败 / 序列化异常（服务端内部错误） |
| 500 | `ASSEMBLE_FAILED` | 时间轴存在但无法装配播放 |
| 503 | `RESTART_UNSUPPORTED` | 宿主未装配重启能力 |
| 207 | —（ok:true） | PUT /settings 部分键失败（明细在 `data.errors`） |

---

## 10. 快速上手（curl 示例）

```bash
BASE=http://127.0.0.1:8995/api/v1

# 1. 确认状态与版本
curl $BASE/status

# 2. 上传素材
curl -F "file=@intro.mp4" $BASE/library/upload

# 3. 新建时间轴并播放
curl -X POST $BASE/timelines -H "Content-Type: application/json" -d '{
  "name": "开场",
  "scene": {
    "canvas_w": 1920, "canvas_h": 1080,
    "tracks": [{ "name": "主轨", "clips": [
      { "file": "intro.mp4", "start_us": 0, "duration_us": 62000000 } ] }]
  }
}'
# → {"created":true,"id":"tl-1","rev":0}

curl -X POST $BASE/timelines/tl-1/play

# 4. 播放控制
curl -X POST $BASE/playback/seek -d '{"to_us": 5000000}'
curl -X POST $BASE/playback/pause
curl -X POST $BASE/playback/stop

# 5. 导出 / 导入编辑器工程
curl $BASE/timelines/tl-1/export -o tl-1.show
curl -F "file=@myproject.show" $BASE/timelines/import

# 6. 修改设置并重启生效
curl -X PUT $BASE/settings -d '{"standalone":{"default_timeline":"tl-1"}}'
curl -X POST $BASE/system/restart
```
