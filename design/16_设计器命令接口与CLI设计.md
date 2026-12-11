# 设计器命令接口与 CLI 设计

> 状态：调研/待评审（2026-12-10）
> 结论：第一阶段优先建设 **Designer Command API + 最小 CLI**；MCP 仅作为后续可选适配层，不进入第一阶段。命令层是设计器的机器接口，CLI 是它的第一个客户端。
> 边界：设计器侧命令层/CLI；UICornerstone 只提供 C ABI，不内置命令协议。

## 1. 背景与必要性

### 1.1 当前工作流的问题

设计器目前主要面向人工 GUI：

- 点选控件、拖拽、改属性、绑事件、导出，全部依赖鼠标/键盘；
- AI/CI 缺少稳定的机器接口，只能靠截图、UI 自动化或直接改布局 JSON；
- 直接改 JSON 会绕过 schema 校验、控件联动、撤销和引用检查；
- 截图、校验、导出、测试是分离的手工步骤，难以批量和复现。

真正缺的不是“另一个协议”，而是**设计器能力的机器可调用层**。

### 1.2 为什么先做 Command API + CLI，而不是 MCP

| 维度 | Command API + CLI | MCP |
|---|---|---|
| 确定性 | 命令明确、结果可复现 | 依赖 AI 客户端行为，非确定 |
| 成本 | 低：JSON + 进程内命令层 | 高：协议、传输、权限、会话、多客户端 |
| 调试 | CLI 可直接跑、可进 CI | 需要 MCP Inspector/客户端 |
| 复用 | CI、脚本、AI、后续 HTTP/MCP 都能用 | 只服务 MCP 客户端 |
| 安全面 | 本地命令/文件权限 | 长连接、工具授权、审计、Prompt injection |
| 现状匹配 | 与当前“仓库 + 构建 + 测试”工作流一致 | 更适合多客户端/外部用户 |

**MCP 是协议适配，不是能力本身。** 没有 Command API，MCP 只能包一层脆弱的 UI/JSON 操作；有了 Command API，MCP 只是很薄的适配层。

### 1.3 替代方案对比

| 方案 | 优点 | 缺点 | 结论 |
|---|---|---|---|
| **CLI/headless** | 简单、可脚本、可 CI、AI 可通过 shell 调用 | 需要定义命令协议 | **第一优先** |
| **本地 HTTP/JSON** | 可操作运行中的设计器、易调试 | 需要端口/鉴权/并发 | 可选，P2 |
| **MCP** | 标准工具发现、多客户端 | 协议/权限/维护成本高 | 后续可选 |
| **UI 自动化** | 不改代码 | 脆弱、慢、依赖 DPI/焦点 | 不推荐 |
| **直接改布局 JSON** | 实现最快 | 绕过校验/撤销/联动 | 仅辅助 |
| **自定义插件** | 深度集成 | 每个 IDE/客户端一套 | 不推荐 |

### 1.4 结论与范围

- 现在做 **Designer Command API + 最小 CLI**；
- 先覆盖“打开/查询/校验/导出/测试”，再覆盖“编辑/事件/撤销”；
- MCP、HTTP 都建立在同一命令层上，后续按需增加；
- 引擎核心不内置命令协议/MCP。

## 2. 目标与非目标

**目标**

- 提供稳定的 JSON 命令协议，覆盖工程、控件、属性、事件、校验、导出、截图、测试。
- 提供最小 CLI：一次性命令、批量脚本、JSON 输出、明确退出码。
- 支持 headless（无 GUI）与 attach（附着运行中设计器）两种模式。
- 所有修改走设计器命令层，保留撤销、校验、联动、序列化语义。
- 命令层可被 CLI、CI、AI、未来 HTTP/MCP 复用。
- 默认只读/安全，写操作显式授权。

**非目标**

- 第一阶段不做完整 MCP Server。
- 不在 UICornerstone 核心内置命令协议。
- 不提供任意 Shell/脚本执行。
- 不做通用 UI 自动化（点击/拖拽/识别屏幕）。
- 不做远程多用户/云服务。
- 不追求第一版覆盖所有控件/所有属性；按使用频率迭代。

## 3. 角色与边界

| 角色 | 位置 | 职责 |
|---|---|---|
| **Designer Command API** | 设计器进程内 | 命令解析、校验、执行、撤销、结果 |
| **CLI** | 独立进程/设计器 `--cli` 模式 | 参数解析、JSON 输入输出、退出码、脚本 |
| **Attach Server** | 运行中的设计器 | 命名管道/本地 socket，接收命令并回到 UI 线程 |
| **Engine C ABI** | UICornerstone | 运行时控件/属性/事件；不感知命令协议 |
| **MCP Adapter** | 后续可选 | 把命令映射成 MCP tools/resources |
| **AI/CI/脚本** | 外部 | 调用 CLI 或 attach 接口 |

原则：

- CLI 不直接操作引擎控件；它调用 Command API。
- Command API 不绕过设计器文档模型和撤销栈。
- 引擎只负责运行时控件，不承担设计期 schema/工程语义。

## 4. 使用场景

### 4.1 AI 辅助设计

```text
AI → CLI/attach → 查询控件 → 添加 Dialog → 设置 button-order
   → 绑定事件 → 校验 → 截图 → 导出
```

AI 不需要理解整个工程文件格式，也不需要模拟鼠标。

### 4.2 CI/回归

```bash
cornerstone-designer-cli project open samples/dialog.csd --json
cornerstone-designer-cli layout validate --strict
cornerstone-designer-cli layout export --out build/layout.json
cornerstone-designer-cli test run --filter dialog
```

### 4.3 批量修改/迁移

- 批量改属性、字体、颜色、事件；
- 控件重命名/移动/替换；
- 旧工程迁移（camelCase → kebab-case 等）；
- 一次性脚本 + `--dry-run` 预览。

### 4.4 设计审查

- 按控件/画布截图；
- 导出布局/报告；
- 对比修改前后的控件树/属性。

### 4.5 未来 MCP/HTTP

同一命令层加 MCP/HTTP 适配，不需要重写业务逻辑。

## 5. 架构

```text
AI / CI / 脚本
      │  CLI 参数 / JSON 脚本 / attach 管道
      ▼
CLI Client
      │  JSON-RPC 2.0 风格请求
      ▼
Designer Command API
      │  校验 / 事务 / 撤销 / 权限
      ▼
Document Model / CanvasPane / Schema / Export / Test
      │
      ▼
UICornerstone (C ABI)
      │
      ▼
SDL3 / SFML / raylib
```

### 5.1 两种运行模式

| 模式 | 说明 | 适用 |
|---|---|---|
| **Headless** | 不启动可见 GUI；加载工程、执行命令、保存/导出/校验 | CI、批量、导出 |
| **Attach** | 附着到运行中的设计器；可读当前选中、实时截图、用户可见 | AI 辅助设计、调试 |

Headless 的截图/渲染依赖离屏后端；第一版可先不做 headless 截图，截图走 attach。校验/导出/测试不依赖窗口。

### 5.2 命令层位置

- 命令层是设计器内部模块，不是引擎模块；
- CLI 可以是独立可执行文件，也可以是 `CornerstoneDesigner.exe --cli`；
- attach server 可选，默认关闭；
- 命令层不依赖 MCP/HTTP 类型。

## 6. 命令协议

### 6.1 请求/响应

建议采用 **JSON-RPC 2.0 风格**，便于未来映射 MCP：

```json
{
  "jsonrpc": "2.0",
  "id": "req-1",
  "method": "control.set-property",
  "params": {
    "id": "dlg",
    "property": "button-order",
    "value": "confirm-cancel"
  }
}
```

成功：

```json
{
  "jsonrpc": "2.0",
  "id": "req-1",
  "result": {
    "ok": true,
    "undoGroup": "mcp-42",
    "warnings": []
  }
}
```

失败：

```json
{
  "jsonrpc": "2.0",
  "id": "req-1",
  "error": {
    "code": "CONTROL_NOT_FOUND",
    "message": "control not found: dlg",
    "data": { "id": "dlg" }
  }
}
```

约定：

- `id` 由客户端生成，响应原样返回；
- `method` 使用 `领域.动作` 命名；
- `params` 必须是对象；
- 所有写命令返回 `undoGroup`；
- 可选 `dryRun: true` 只校验不落盘；
- 协议版本通过 `protocolVersion` 字段/握手声明。

### 6.2 错误码

| 错误码 | 含义 |
|---|---|
| `INVALID_REQUEST` | JSON/字段不合法 |
| `UNKNOWN_METHOD` | 命令不存在 |
| `INVALID_PARAMS` | 参数类型/范围错误 |
| `PROJECT_NOT_OPEN` | 未打开工程 |
| `CONTROL_NOT_FOUND` | 控件不存在 |
| `PROPERTY_NOT_FOUND` | 属性不存在/只读 |
| `VALIDATION_FAILED` | schema/引用/布局校验失败 |
| `PERMISSION_DENIED` | 未授权写/破坏性操作 |
| `BUSY` | 设计器正在拖拽/模态/编辑 |
| `TIMEOUT` | 命令超时 |
| `IO_ERROR` | 文件读写失败 |
| `INTERNAL_ERROR` | 未预期错误 |

### 6.3 命令目录

#### 工程

| 命令 | 说明 |
|---|---|
| `project.open` | 打开工程（path，可选 readonly） |
| `project.save` | 保存（原子写） |
| `project.save-as` | 另存为 |
| `project.info` | 路径、标题、控件数、修改状态 |
| `project.close` | 关闭工程 |
| `project.list-controls` | 控件树/扁平列表 |

#### 查询

| 命令 | 说明 |
|---|---|
| `control.get` | 类型、rect、属性、扩展属性、事件、子控件 |
| `schema.get` | 某类型/全部 schema、枚举、默认值 |
| `docs.search` | 搜索用户手册/设计文档 |
| `layout.validate` | schema/引用/事件/布局校验 |
| `selection.get` | 当前选中（attach 模式） |

#### 编辑

| 命令 | 说明 |
|---|---|
| `control.add` | 类型、id、父容器、rect、初始属性 |
| `control.remove` | 删除控件（可选 cascade） |
| `control.move` | 移动 |
| `control.resize` | 缩放 |
| `control.set-rect` | 设置 rect |
| `control.set-property` | 设置 schema 属性（含枚举/颜色/字体） |
| `control.set-properties` | 批量设置 |
| `event.bind` | 绑定事件/handler |
| `event.unbind` | 解绑 |
| `theme.set` | 设置主题 token（可选） |

#### 事务/撤销

| 命令 | 说明 |
|---|---|
| `transaction.begin` | 开启事务 |
| `transaction.commit` | 提交（合并撤销点） |
| `transaction.rollback` | 回滚 |
| `undo` / `redo` | 撤销/重做（可选步数） |

#### 输出

| 命令 | 说明 |
|---|---|
| `layout.export` | 导出布局 JSON |
| `code.export` | 导出 C/C++ 工程 |
| `screenshot.capture` | 画布/控件/窗口截图（attach 优先） |
| `report.export` | 导出报告/截图集 |

#### 测试/脚本

| 命令 | 说明 |
|---|---|
| `test.list` | 列出测试 |
| `test.run` | 运行测试（filter/timeout） |
| `script.run` | 执行命令数组/JSONL |

### 6.4 属性值模型

- 标量：string/number/boolean/null；
- 枚举：字符串，必须命中 schema enum；
- 颜色：`#RRGGBB` 或 `#RRGGBBAA`；
- rect：`{ "x":0, "y":0, "w":100, "h":40 }`；
- 字体：`{ "name":"...", "size":14 }` 或 schema 允许的简写；
- 引用：控件 id 字符串；`null` 表示清空；
- 模板表达式：保留原字符串（如 `{{value}}`），由设计器校验；
- 未声明/只读属性返回 `PROPERTY_NOT_FOUND`；
- 多选可用 `targets: ["id1","id2"]`，失败时整体回滚。

### 6.5 事务与撤销

- 单条写命令默认生成一个撤销点；
- `script.run` / `transaction.*` 可合并为一个撤销点；
- `dryRun` 只做校验，不修改工程；
- 事务失败自动回滚；
- 写命令返回 `undoGroup`，便于客户端关联；
- attach 模式下用户手动撤销/重做与命令共用同一撤销栈。

### 6.6 批量脚本

```json
[
  { "method": "project.open", "params": { "path": "demo.csd" } },
  { "method": "control.set-property", "params": {
      "id": "dlg", "property": "button-order", "value": "confirm-cancel" } },
  { "method": "layout.validate", "params": { "strict": true } },
  { "method": "layout.export", "params": { "path": "out/layout.json" } }
]
```

- 支持数组或 JSONL；
- `stopOnError` 默认 true；
- 可用 `transaction.begin/commit` 包裹；
- 每步输出结果，最后输出汇总。

## 7. CLI 设计

### 7.1 调用方式

```bash
# 一次性命令
cornerstone-designer-cli project open demo.csd --json
cornerstone-designer-cli project list-controls --json
cornerstone-designer-cli control get --id dlg --json
cornerstone-designer-cli control set-property --id dlg \
    --property button-order --value confirm-cancel
cornerstone-designer-cli layout validate --strict
cornerstone-designer-cli layout export --out out/layout.json
cornerstone-designer-cli screenshot --control dlg --out out/dlg.png
cornerstone-designer-cli test run --filter dialog

# 通用入口：命令层新增能力时不必先加子命令
cornerstone-designer-cli call control.get --params '{"id":"dlg"}'

# 脚本
cornerstone-designer-cli script run commands.json --allow-write
```

### 7.2 全局参数

| 参数 | 说明 |
|---|---|
| `--project <path>` | 工程路径（也可用 `project.open`） |
| `--attach <pipe>` | 附着运行中的设计器 |
| `--json` | stdout 只输出 JSON |
| `--out <path>` | 输出文件 |
| `--dry-run` | 只校验，不修改 |
| `--allow-write` | 允许写操作 |
| `--allow-destructive` | 允许删除/覆盖 |
| `--timeout <ms>` | 命令超时 |
| `--quiet` | 减少日志 |

### 7.3 退出码

| 退出码 | 含义 |
|---|---|
| 0 | 成功 |
| 2 | 参数/用法错误 |
| 3 | 校验失败 |
| 4 | 控件/属性/工程不存在 |
| 5 | 权限拒绝 |
| 6 | IO 错误 |
| 7 | 超时 |
| 8 | 内部错误 |
| 9 | 忙碌（attach） |

### 7.4 输出约定

- `--json`：stdout 只有一个 JSON 对象/数组；日志走 stderr；
- 非 `--json`：人类可读摘要；
- 错误也输出结构化 JSON；
- 文件输出只写 `--out` 指定路径/工程目录；
- 退出码与错误码稳定，便于 CI 判断。

## 8. 线程、生命周期与一致性

### 8.1 Headless

- 单线程命令循环；
- 不启动可见窗口；
- 打开工程 → 执行 → 保存/导出 → 退出；
- 渲染相关命令返回 `UNSUPPORTED`，或走离屏后端（后续）。

### 8.2 Attach

- 传输线程收包 → 命令队列 → UI 线程执行 → 结果回传；
- 所有控件/文档操作只在 UI 线程；
- 设计器拖拽/模态/文本编辑时返回 `BUSY` 或排队；
- 支持取消/超时；
- 一个工程只允许一个写客户端；只读可并发；
- 设计器退出/切换工程时取消未完成命令。

### 8.3 文件一致性

- 保存采用临时文件 + 原子替换；
- 写前备份/版本检查（可选）；
- 外部修改检测：文件 mtime/hash 变化时提示冲突；
- 崩溃后不留下半写工程。

## 9. 安全与权限

- 默认只读；写命令需要 `--allow-write`；
- 删除/覆盖保存/批量替换需要 `--allow-destructive` 或确认；
- 路径沙箱：只允许工程目录、导出目录；拒绝 `..`/绝对路径逃逸；
- 禁止 Shell/任意代码执行；只允许命令白名单；
- attach 管道仅本机，使用用户级 ACL；
- 如未来 HTTP：只绑 `127.0.0.1`，token，限流；
- 审计日志：时间、命令、目标、结果、耗时；
- 日志/截图脱敏，不回传密钥；
- 请求体上限、超时、并发上限；
- AI 场景下工程内容视为不可信输入，不能自动触发删除/覆盖。

## 10. 实施阶段

### P0：Command API + 最小 headless CLI（只读）

- `project.open/info/list-controls`、`control.get`、`schema.get`、`layout.validate`、`layout.export`、`test.run`；
- CLI `call` + 少量便捷子命令；`--json`、退出码；
- 不启动 GUI；不做截图。

**验收**

- 打开示例工程、查询控件、校验、导出；
- 非法参数/未知控件返回结构化错误；
- 导出 JSON 可被引擎重新加载；
- CLI 可进 CI，退出码正确。

### P1：可编辑

- `control.add/remove/move/resize/set-rect/set-property`、`event.bind`、`undo/redo`；
- `transaction.*`、`dry-run`、`project.save`；
- 写权限/审计日志。

**验收**

- 添加 Dialog → 设置 `button-order=confirm-cancel` → 绑定事件 → 一次撤销；
- 保存/重开/导出保留属性；
- 失败事务整体回滚；
- 批量脚本可重复执行。

### P2：Attach + 截图/报告

- attach 管道、`selection.get`、`screenshot.capture`、`report.export`；
- 批量脚本、超时/取消/`BUSY`；
- 设计器设置页开关。

**验收**

- 附着运行中设计器，读取当前选中，截图；
- 写操作不阻塞 UI，冲突返回 `BUSY`；
- 设计器退出后 CLI 正常报错，不悬挂。

### P3：HTTP / MCP 适配（可选）

- 本地 HTTP/JSON（如需远程/多客户端）；
- MCP 只读适配（tools/resources）→ 写工具；
- 全部复用 Command API，不重写业务逻辑。

## 11. 测试与验收

**协议/单元**

- 请求/响应/错误码/退出码；
- schema 校验、属性类型、枚举值；
- 事务提交/回滚、撤销分组；
- 路径沙箱、权限拒绝。

**集成**

- 打开真实工程 → 查询 → 修改 → 校验 → 导出 → 重新加载；
- `button-order` 等新属性保存/重开/导出；
- 批量脚本幂等/失败回滚；
- 截图/报告文件存在且可读。

**CLI 契约**

- `--json` 输出稳定；
- 成功/失败退出码；
- `--dry-run` 不写文件；
- `--allow-write` 未提供时写命令被拒绝。

**并发/生命周期**

- attach 单写者、只读并发；
- 命令超时/取消；
- 设计器关闭/工程切换无悬挂；
- 外部文件修改冲突检测。

**回归**

- GUI 手动操作不受影响；
- 现有自测/全量回归通过；
- 引擎 C ABI 不变。

## 12. 与 MCP 的关系（可选，后置）

- MCP 是 Command API 的一个适配器，不是第一优先级；
- 映射方式：`method` → MCP tool，schema → `inputSchema`，结果 → content；
- 先做只读 tools/resources，再考虑写工具；
- 需要权限/审计/事务时，直接复用命令层；
- 不在 UICornerstone 核心内置 MCP；
- 只有在出现真实 MCP 客户端/多用户需求时才投入。

判断标准：

- 需要 Claude/Cursor 等客户端自动发现工具并直播操作设计器；
- 有外部用户/多客户端接入；
- Command API 已稳定，适配成本低；
- 愿意承担 MCP 协议演进和安全维护。

## 13. 待确认

- Headless 是否需要离屏渲染/截图？还是截图只走 attach？
- CLI 是独立 exe，还是 `CornerstoneDesigner.exe --cli`？
- attach 用 Windows 命名管道还是本地 TCP/Unix socket？
- 命令协议是否直接采用 JSON-RPC 2.0（推荐）？
- 命令/属性的版本兼容策略？
- 多工程/多实例如何隔离？
- 权限是全局开关还是按命令授权？
- 是否需要命令录制/回放（用于回归）？

## 14. 结论

- **先做 Designer Command API + 最小 CLI**：确定性、可脚本、可 CI、AI 可通过 shell 调用。
- **CLI 先只读，再编辑，再 attach/截图**；不要一上来做完整协议栈。
- **MCP/HTTP 后续作为命令层适配器**，不重写业务逻辑，不进入引擎核心。
- **没有真实需求时，连 MCP 都可以不做**；先把命令层和现有 GUI/测试做好。
