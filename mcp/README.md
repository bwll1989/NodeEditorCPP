# mergelink-mcp — MergeLink 节点图 MCP 服务器

把 MergeLink / MergeLink Runtime 的节点图能力通过 MCP（Model Context Protocol）暴露给 AI 客户端
（WorkBuddy、Claude Desktop 等），实现"对话搭节点图"。

> **只是想用？看 [USER-GUIDE.md](USER-GUIDE.md)**（安装步骤、对话用法、故障排查）。
> 本 README 面向开发者：架构与实现。

架构：`MCP 客户端（任意模型） → mergelink-mcp（本服务） → MergeLink HTTP :8992`

增量图编辑（2026-12 起）走软件内置 REST v1 接口 `/api/v1/graph/*`：
节点/连线级原子操作，节点 ID 稳定，界面实时刷新，详见
`src/Widget/ExternalControl/protocol.md`。整图生成与上传（`apply_graph`）保留作为兜底。

> **使能开关（2026-12-16）**：REST v1 已拆分为独立服务（`RestApiService`），默认**关闭**。
> 使用前需在 MergeLink **设置 → WEB 设置 → REST API (MCP/外部工具)** 打开（即时生效）。
> **MergeLink Runtime（headless）不装配该服务**——`/api/v1/*` 恒返回 404
> `rest_api_disabled`，增量编辑类工具只在 GUI 上可用（`apply_graph` 整图上传不受影响）。

## 工具清单

| 工具 | 作用 |
|---|---|
| `get_graph_format_spec` | 读 .flow JSON 格式规范（改图前必读） |
| `get_app_info` | 探活：确认 MergeLink 在线 |
| `get_current_graph` | 读当前节点图（默认剥离 internal-data） |
| `backup_current_project` | 备份当前工程到 `mcp/backups/` |
| `apply_graph` | 校验 + 自动备份 + 应用新图（上传后 MergeLink 就地加载生效） |
| `graph_state` | 读编辑器当前实时图（REST v1 轻量版，增量改图推荐） |
| `graph_add_node` | 增量创建节点（界面实时出现，返回稳定 node_id） |
| `graph_connect` / `graph_disconnect` | 建立 / 删除连线 |
| `graph_delete_node` | 删除节点 |
| `graph_patch_node` | 增量改节点属性/位置（internal-data 顶层键合并） |
| `tasks_list` / `tasks_add` | 列出 / 新建计划任务（once / loop） |
| `tasks_update` / `tasks_delete` | 修改 / 删除计划任务 |
| `send_command` | 运行时调参数（OSC 地址树 `/dataflow/{别名}/{节点ID}/{参数}`） |
| `search_nodes` | 按关键词检索节点知识库（173 节点：端口/属性/边界语义） |
| `get_node_doc` | 取单节点完整知识（支持别名归一化） |
| `list_all_nodes` | 列出全部规范注册名 |

## 环境变量

| 变量 | 默认 | 说明 |
|---|---|---|
| `MERGELINK_HOST` | 127.0.0.1 | MergeLink 所在主机（兼容旧名 `FLOW_HOST`） |
| `MERGELINK_PORT` | 8992 | MergeLink HTTP 端口（兼容旧名 `FLOW_PORT`） |
| `MERGELINK_KNOWLEDGE_PATH` | `<项目>/docs/html/ai-knowledge.json` | 节点知识库路径（兼容旧名 `FLOW_KNOWLEDGE_PATH`） |
| `MERGELINK_BACKUP_DIR` | `<项目>/mcp/backups` | 备份目录（兼容旧名 `FLOW_BACKUP_DIR`） |

> 环境变量读取顺序：`MERGELINK_*` 优先，未设置时回退旧名 `FLOW_*`——老配置无需立即迁移。

## 运行

```bash
# 依赖：Python 3.10+，pip install mcp
cd mcp
python -m mergelink_mcp.server        # stdio 模式，供 MCP 客户端拉起
```

## 接入 WorkBuddy（`~/.workbuddy/mcp.json`）

**不要用 `-m` + `cwd` 写法**（部分客户端不支持 `cwd` 字段，会导致启动失败、连接器不可见）。
用自包含启动器 `run_server.py`（绝对路径 + PYTHONPATH，与工作目录无关）：

```json
{
  "mcpServers": {
    "mergelink": {
      "command": "python",
      "args": ["D:/19_NodeEditorCPP/NodeEditorCPP/mcp/run_server.py"],
      "env": {
        "PYTHONPATH": "D:/19_NodeEditorCPP/NodeEditorCPP/mcp",
        "PYTHONUTF8": "1"
      }
    }
  }
}
```

写入后需在 WorkBuddy「连接器管理」页对 mergelink 服务点一次「信任」才会启用；
**修改 mcp.json 后必须重启 WorkBuddy（或重开会话）才会重新拉起连接器**。

## 接入 Claude Desktop（`claude_desktop_config.json`）

```json
{
  "mcpServers": {
    "mergelink": {
      "command": "python",
      "args": ["D:/19_NodeEditorCPP/NodeEditorCPP/mcp/run_server.py"],
      "env": {
        "PYTHONPATH": "D:/19_NodeEditorCPP/NodeEditorCPP/mcp",
        "PYTHONUTF8": "1"
      }
    }
  }
}
```

## 使用前提与注意

- **MergeLink.exe 或 MergeLink Runtime.exe 必须正在运行**（8992 端口可达）。Headless 支持 `apply_graph`/`send_command` 等页面 API 工具；**REST v1 增量编辑（graph_* / tasks_*）仅在 GUI 可用**，且需先在设置中开启 REST API。
- `apply_graph` 的落地方式：合并新 `DataFlow` 后经 `/api/upload/flow` 上传，MergeLink **就地加载**（无需重启）；上传副本存放在 MergeLink 媒体库 flow 目录，**用户原工程文件不会自动更新**——需要固化时在 MergeLink 里 Ctrl+S。
- `apply_graph` 自带：JSON 结构校验、节点 type 别名归一化、id 重复检查、连接索引越界检查、internal-data 捏造警告、当前工程自动备份。
- M2 计划把校验/备份下沉到 MergeLink 侧（`/api/ai/*` 端点），本服务的工具签名保持不变。
