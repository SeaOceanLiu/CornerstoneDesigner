# 控件视觉与交互测试参考

适用控件：工具箱 27 个标准控件（基础控件、容器、列表/树、高级控件；2026-12-25 新增 CodeEditor）。

> 说明（2026-12-25）：旧版独立 C/C++ 工程导出菜单已废弃并从界面移除，以下历史用例标题/“导出工程”字样中的 handler 代码现均在工程目录 `src/events.c(pp)` / `src/main.c(pp)` 中编写，并通过 `CMakeLists.txt` / `build_debug.bat` / `build_release.bat` 构建运行；`g_inst`/`g_ui` 由工程模板提供，不再调用旧导出入口。

测试分三层：

1. **设计期**：工具箱放置、属性面板、层级/裁剪、保存重开。
2. **预览**：`F5` 独立预览窗口，验证运行时绘制与原生交互；绑定事件会打印 `[Events]` 日志。
3. **构建运行**：通过工程目录 `CMakeLists.txt` / `build_*.bat` 构建运行，验证自定义 handler、弹窗打开/关闭、事件结果（旧用户手册/菜单已不再提供独立 C/C++ 工程导出入口；`ExportCode*` 仅保留内部历史/自动化接口）。

> 设计画布会对 `ContextMenu`、`WinFrame`、`Dialog`、`Popup` 等使用编辑态强制显示；不能只凭画布可见判断运行时行为。预览/工程运行以模型 `visible` 为准。
>
> 代码示例中的 `ui` / `inst` 不是全局变量：工程模板在 `src/events.c(pp)` 中定义 `UIInstance g_inst`（C ABI）/ `UICornerstone::UICornerstone* g_ui`（Binding），二者都由 `main` 创建实例后赋值。自写 C++ Binding 宿主才需要 lambda 捕获实例。以下代码块只展示 handler 主体/关键片段，公共 include 与 `main` 初始化由工程模板提供。

## 控件索引

| 节 | 控件 | 类型 |
|---|---|---|
| 1 | ContextMenu | `context-menu` |
| 2 | WinFrame | `win-frame` |
| 3 | Dialog | `dialog` |
| 4 | Popup | `popup` |
| 5 | ConfirmPopup | `confirm-popup` |
| 6 | Splitter | `splitter` |
| 7 | ScrollBar | `scroll-bar` |
| 8 | Button | `button` |
| 9 | Label | `label` |
| 10 | Image | `image` |
| 11 | CheckBox | `check-box` |
| 12 | EditBox | `edit-box` |
| 13 | TextArea | `text-area` |
| 14 | ProgressBar | `progress-bar` |
| 15 | Slider | `slider` |
| 16 | Shape | `shape` |
| 17 | Panel | `panel` |
| 18 | TabControl | `tab-control` |
| 19 | ComboBox | `combo-box` |
| 20 | ListView | `list-view` |
| 21 | TreeView | `tree-view` |
| 22 | NumericUpDown | `numeric-up-down` |
| 23 | ColorPicker | `color-picker` |
| 24 | MenuBar | `menu-bar` |
| 25 | StatusBar | `status-bar` |
| 26 | Animation | `animation` |
| — | CodeEditor（见 §29.8/§29.9） | `code-editor` |
| 27 | 组件实例与嵌套组件部件 | component instance（ComponentPart v4 + 根/Panel part + 11 类叶 part 扩展 + 运行期重放，已实施） |
| 28 | 通用回归清单 | — |

## 0. 通用准备

- 新建一个空白工程，画布建议 1280×800。
- 放置一个辅助 Button：`btnOpen`，用于后续代码打开弹窗/窗体。
- 需要事件验证时，优先用事件页签；事件页未列出的自定义/引擎扩展事件，再按各节的直接 Binding 示例注册。直接 Binding 示例都应在 `LoadLayout` 之后执行（此时控件已创建）。预览看 `[Events]` 日志，完整业务代码在导出工程验证。
- 每个用例结束保存 `.csd`，重新打开再预览一次，确认模型往返。

## 1. ContextMenu

### 1.1 用途与结构速查

ContextMenu 是右键菜单浮层：独立的 `context-menu` 控件通过“目标控件 id”绑定到目标控件，目标上右键时弹出。菜单项由 `items` 维护，支持快捷键和分隔线。

| 项 | 说明 |
|---|---|
| 控件类型 | `context-menu`（Popup → Panel 浮层） |
| 目标绑定 | 属性面板“目标控件 id”；可选画布根或任意控件 |
| 菜单项 | `items` 文本：每行 `标题@快捷键`，分隔线单独 `--` |
| 关闭方式 | Esc / 点击外部 / 点击菜单项后自动关闭 |
| 事件 | 菜单项 `onClick`（`items[].events.onClick`） |
| 设计期 | 画布强制显示；运行时由目标右键或代码 `ContextMenuShow` 弹出 |

### 1.2 结构图

![ContextMenu 结构](../assets/context-menu-structure.svg)

### 1.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 目标控件 | `btn_ctx_box` | `x=120, y=120, w=180, h=36` | Button，caption `右键目标` |
| 菜单 | `ctx_menu` | `x=200, y=180, w=160, h=100` | type `context-menu`；目标 id=`btn_ctx_box`；items 见下方 |

`ctx_menu` 的 items 文本：

```text
复制@Ctrl+C
--
删除
```

操作：

1. 放目标 Button 和 `context-menu`。
2. 选中 `ctx_menu`，在“目标控件 id”行选择 `btn_ctx_box`。
3. 在“常规 → items”填上面的文本；确认属性面板显示三项（含分隔线）。
4. 选中 `ctx_menu`，事件页菜单树选中“复制”，事件类型 `onClick`，handler 填 `onCtxCopy`，添加绑定；对“删除”绑定 `onCtxDelete`。
5. 保存/重开，预览中在 `btn_ctx_box` 上右键。
6. 预期：菜单出现在鼠标附近；点“复制/删除”日志出现对应 handler，菜单关闭；Esc/外部点击关闭。

### 1.4 属性/语义检查

- [ ] 目标 id 为空：右键不弹出；删除目标后绑定清理。
- [ ] items 为空：不弹出或保持空菜单（按当前实现），不崩溃。
- [ ] items 的 `@快捷键`、`--` 分隔线、增删/重排后事件路径仍正确。
- [ ] 目标隐藏/禁用：不弹出。
- [ ] `close-on-esc` / `close-on-click-outside` 生效。
- [ ] 菜单宽高贴合内容；靠近窗口边缘时被钳制。
- [ ] 保存/重开后目标 id、items、事件都保留。

### 1.5 视觉检查

- [ ] 菜单层级高于普通控件；设计画布只用于编辑。
- [ ] 切换控件后，属性面板标签列/编辑器列 splitter 跟随新标签列宽，不压住类型/目标控件等顶层动态行。
- [ ] 菜单自动宽高贴合内容，长文本不溢出；边框/阴影来自 MenuPanel。
- [ ] 快捷键列对齐；分隔线不响应点击。

### 1.6 交互检查

- [ ] 预览中在目标控件上右键，菜单出现在鼠标附近。
- [ ] 点击条目：菜单关闭，`[Events]` 打印对应 handler。
- [ ] 按 Esc 或点击菜单外：菜单关闭。
- [ ] 目标控件隐藏/禁用时：不弹出。
- [ ] 目标 ID 不存在、items 为空：不弹出或给出明确提示。
- [ ] 删除目标控件后：目标绑定被清理或不再生效。
- [ ] 条目增删/重排后，事件树仍对应正确条目。
- [ ] 保存重开后目标 ID、items、事件都保留。

### 1.7 事件与导出检查

- [ ] 事件页菜单树能显示条目路径；`event_list.json` 含对应 `menuPath`。
- [ ] 导出 C++ handler 的 `ctl` 非空，能读取菜单项 caption/id。
- [ ] 导出 C handler 的 `ctl` 非空；C 用 `g_inst`，C++ 用 `g_ui`。
- [ ] 代码打开菜单（`ContextMenuShow`）和右键目标两条路径都可弹出。

### 1.8 事件绑定与代码打开示例

**设计器事件页**

选中 `ctx_menu` → 事件页 → 菜单树选中条目 → 事件类型 `onClick` → 填 handler 名 → 添加绑定。

**导出 C++ 工程**

```cpp
void onCtxCopy_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    Control item = g_ui->FromHandle(ctl);
    printf("menu item: %s\n", item.GetString(PropertyNames::kCaption).c_str());
}
```

**导出 C 工程**

```c
void onCtxCopy_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    char caption[128] = {0};
    int len = 0;
    UICornerstone_GetString(g_inst, ctl, "caption", caption, sizeof caption, &len);
    printf("menu item: %s\n", caption);
}
```

**代码打开菜单**

```cpp
Control menu = g_ui->FindControl("ctx_menu");
if (menu.IsValid())
    g_ui->ContextMenuShow(menu, 240, 160);
```

```c
UIControlHandle menu = UICornerstone_FindControl(g_inst, "ctx_menu");
if (menu)
    UICornerstone_ContextMenuShow(g_inst, menu, 240, 160);
```

> 目标右键由“目标控件 id”绑定自动触发；`ContextMenuShow` 使用屏幕坐标，并会按视口钳制。

### 1.9 已知限制 / 失败排查

- 第一次弹出被普通控件遮挡、第二次正常：**已修复（CR20261202001，`Popup::open` 对已挂 bench 的弹层重排到末尾；引擎专项 15/15、设计器 auto=2/3 联调通过）**。回归时确认首次弹出位于普通控件之上；若仍被遮挡，先检查是否使用旧版引擎运行库。
- 右键无菜单：先确认当前是预览/导出运行，不是设计画布；再查目标 ID、items、控件 visible/enabled。
- 点不中或选不中：优先用控件树；设计画布点击选不中时记录鼠标位置、缩放档位和控件 rect（窗口坐标→画布坐标换算）。
- 菜单项事件不触发：确认事件页菜单树绑定的是条目而不是 ContextMenu 本体；`event_list.json` 应带 `menuPath`。
- items 行不能输入：先确认只选中 ContextMenu 本体；多选时专用行按多选规则隐藏或只读，这是预期；items 位于“常规”组，需手动展开。

### 1.10 标准加载 context-menu-id 与旧工程迁移（CR20261211005，已交付并闭环）

> 状态：引擎 CR20261211005 已交付（DLL `80cffe78…`、validator `5b0cbe7a…`、schema `0387cb5c…`、PropertyNames `dfdf356c…`；`test_cr_context_menu_id` 107/107、全量 113 OK、validator 67/67）；设计器侧迁移/导出/属性行过滤/预览/C/C++ 兼容兜底已实现并复验（Debug/Release 零警告，auto=2 **925/0**，auto=3 `preview context-menu-id bind OK` + REPORT-OK，导出 fixture 与 `layouts/main_layout.json` strict PASS），2026-12-20 用户人工视觉验收通过，设计器项 closed。

#### 1.10.1 契约速览

- 控件节点可写 `"context-menu-id": "<ContextMenu id>"`（仅 JSON 键，不是运行时属性键，无新增 C ABI/Binding 函数）。标准加载在全部控件创建后延迟绑定，目标与菜单创建顺序无关；同一菜单允许被多个目标节点引用（手写多目标）。
- 设计器属性面板的“目标控件 id”行是唯一编辑入口，通用属性区跳过 `context-menu-id`，不会显示裸键行。一个目标控件只保存一个 `context-menu-id`：改选菜单/目标会清理旧目标字段与旧绑定；一个菜单的多个手写目标在导入/保存/导出/预览中原样保留，属性行显示其中第一个。
- 画布根（bench）不是控件 JSON 节点，无承载字段：目标选画布根时继续保存到 `.csd metadata.contextMenuTargets`，预览与 C/C++ 导出宿主初始化代码用 `SetPtr("context-menu", ...)` 绑定；普通目标在布局节点携带 `context-menu-id`，预览由引擎标准加载延迟绑定，不再依赖 metadata/SetPtr。
- 打开旧 `.csd`：旧 metadata 中仍能对应到现存普通控件/菜单的条目自动迁移为目标节点 `context-menu-id`；若目标已有显式字段或对应菜单已有新字段映射，则新字段优先不覆盖。再次保存后 metadata 只保留画布根兼容项。
- 目标/菜单改名同步更新字段、内存映射与名称；删除目标/菜单子树清理对应字段、映射与设计画布/根绑定；撤销/重做恢复字段、画布根 metadata 映射与绑定。
- C/C++ 导出宿主代码保留所有映射目标的 `SetPtr("context-menu", ...)` 作为旧 DLL 兼容兜底；新引擎以布局 `context-menu-id` 弱绑定为主，`SetPtr` 强绑定仅覆盖兼容场景。导出布局优先携带节点字段，画布根仍靠宿主 `SetPtr`。
- 组件模板：模板内局部 ContextMenu id 由引擎按实例前缀隔离，模板内目标可引用本模板局部菜单或顶层全局菜单（同名局部优先）；不支持跨组件模板引用外层局部菜单；组件实例节点上的 `context-menu-id` 仅解析顶层/全局 id（边界与引擎手册 4.7.4.2 一致）。

#### 1.10.2 设计器手工验收步骤

1. 新建工程，放一个目标 Button 和 ContextMenu，选中 ContextMenu 在“目标控件 id”选择该 Button。分别选中 Button 与 ContextMenu：属性面板不出现通用 `context-menu-id` 文本行；ContextMenu 专用目标行显示目标 id。
2. 保存 `.csd` 并导出布局 JSON：目标 Button 节点包含 `"context-menu-id": "<菜单 id>"`，`.csd metadata` 不含该普通控件目标；重新打开工程后目标关系保留，F5 预览右键目标弹出菜单、点击条目触发事件。
3. 准备一个旧 `.csd`（仅 `metadata.contextMenuTargets` 中有普通控件目标、无节点字段）打开：目标节点应自动出现 `context-menu-id`，预览右键可弹出；再次保存后 metadata 中普通项消失（仅保留画布根兼容项）。
4. 选中 ContextMenu 将目标改为“画布：`<bench id>`”：导出 `.csd` 时 `metadata.contextMenuTargets` 保留该画布根目标，目标节点不写字段；预览右键画布空白处可弹出菜单。改回普通控件后 metadata 配对项清理。
5. 在布局 JSON 中给两个 Button 节点手写同一个 `"context-menu-id": "<共享菜单 id>"` 并导入：两目标字段保留，导出布局仍保留两个字段；属性面板选中菜单改选其中一个目标后旧目标字段被清理，只保留新目标字段。预览中两个目标右键均可弹出共享菜单。
6. 对目标/菜单执行改名、删除，及对目标映射执行撤销/重做：字段、映射、设计画布绑定同步更新/清理，无残留或错绑。
7. 对导出布局与 `.csd` 中的 `layout` 运行 `subModules/UICornerstone/tools/validate_layout.exe --strict <json>`，应 PASS；生成的 C/C++ 宿主 `main` 中对普通目标及画布根目标仍带 `SetPtr("context-menu", ...)` 兼容绑定。

#### 1.10.3 自动断言与 fixture

- 引擎回归：`test_cr_context_menu_id` T1~T16（107/107），覆盖顺序无关、共享多目标、缺失/重复/非菜单/自引用、显式优先不回退、销毁/reload 失效、组件局部前缀与跨模板边界、`SetPtr` 清强/弱、强覆盖弱等。
- 设计器 `auto=2`：`cr11005:` 断言 40 项（字段写入/导出/保存、旧 metadata 迁移、普通目标撤销/重做、画布根 metadata/SetPtr 与撤销/重做、根菜单删除清理、手写多目标导入/导出、属性行改目标清旧字段、菜单/目标改名与删除清理、C/C++ 宿主 `SetPtr` 兼容文本）；基线 885 + 40 = **925/0**。
- 设计器 `auto=3`：预览实例右键 `context-menu-id` 目标弹出/关闭菜单，输出 `[AUTO3] preview context-menu-id bind OK`。
- 本地验证 fixture（`build/<config>/Temp/`，未入库）：`selftest_cr11005_context_menu_export.json`、`selftest_cr11005_multi_export.json`、`selftest_cr11005_migrated.csd`、`selftest_cr11005_bench.csd`。

## 2. WinFrame

### 2.1 用途与结构速查

WinFrame 是应用内窗口容器：标题栏拖动、边缘八方向缩放、点击置顶、关闭按钮和内容区。业务子控件必须挂在 ClientPanel 下。

| 项 | 说明 |
|---|---|
| 控件类型 | `win-frame` |
| 结构 | WinFrame → title-bar / title-label / close-button / client-panel |
| 子控件父级 | `client-panel`，不是 WinFrame 本体 |
| 主要事件 | `onClose`（点击关闭按钮，默认 hide） |
| 打开方式 | `visible=1`；`resizable=false` 禁止缩放 |
| 设计期 | 画布可见；运行时按模型 `visible` |

### 2.2 结构图

![WinFrame 结构](../assets/win-frame-structure.svg)

### 2.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 打开按钮 | `btn_win_open` | `x=120, y=520, w=120, h=36` | Button，caption `打开窗口` |
| 窗口 | `win_test` | `x=260, y=140, w=360, h=240` | title `测试窗口`、`edge-margin=4`、`resizable=true` |
| 内容 Label | `win_label` | `x=20, y=20, w=220, h=28` | caption `WinFrame 内容` |

操作：

1. 放 `btn_win_open` 和 `win_test`；把 `win_label` 挂到 `win_test` 的 client-panel。
2. 选中 `win_test`，设置 title、edge-margin、resizable=1。
3. 选中 `btn_win_open`，事件页绑定 `onClick` → `onBtnWinOpen`。
4. 选中 `win_test`，事件页绑定 `onClose` → `onWinClosed`。
5. 保存/重开，预览中点击“打开窗口”，再拖标题栏/缩放/点关闭。
6. 预期：窗口显示；拖动/缩放正常；关闭后隐藏，`onClose` 日志出现。

### 2.4 属性/语义检查

- [ ] `title`、`edge-margin`、`resizable`、`visible` 修改后设计画布/预览一致。
- [ ] 标题字体/字号/文字色在画布、预览、导出一致；重开不丢失（CR20261203003）。
- [ ] 关闭按钮 `close-button` 四态色可编辑；只改 normal 时其余状态保持默认（CR20261203004）。
- [ ] 子控件坐标相对 client-panel，不进入标题栏。
- [ ] 内容超出窗口时按预期裁剪，不溢出窗口外。
- [ ] 最小尺寸约 `100×60`；标题栏拖动/缩放不破坏布局。

### 2.5 视觉检查

- [ ] 标题栏、边框、背景、阴影显示正常。
- [ ] 关闭按钮图标/悬停/按下状态正常，不被透明色遮挡。
- [ ] 缩放边缘命中热区与 `edge-margin` 一致。
- [ ] 窗口层级高于普通控件。

### 2.6 交互检查

- [ ] 拖标题栏：窗口移动。
- [ ] 拖四边/四角：八方向缩放；边缘光标正确，移出恢复。
- [ ] `resizable=false`：不能缩放。
- [ ] 点击窗口：置顶到同级控件前面。
- [ ] 点击关闭按钮：窗口隐藏，`onClose` 触发。
- [ ] 缩放后子控件位置/尺寸符合锚点或绝对坐标预期。
- [ ] 设计画布“可见”复选框控制模型 `visible`；预览按该值显示/隐藏。
- [ ] 保存重开后标题、可见性、子控件层级保留。

### 2.7 事件绑定与打开/关闭示例

设计器事件页：选中 `win_test` → 事件类型 `onClose` → handler `onWinClosed` → 添加绑定；导出时自动注册。

**导出 C++ 工程**

```cpp
void onBtnWinOpen_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    auto wf = g_ui->FindControl("win_test");
    if (wf.IsValid())
        wf.SetBool(PropertyNames::kVisible, true);
}

void onWinClosed(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    const bool visible = g_ui->FromHandle(ctl).GetBool(PropertyNames::kVisible);
    printf("win-frame visible=%d\n", visible ? 1 : 0);
}
```

**导出 C 工程**

```c
void onBtnWinOpen_Click(UIControlHandle ctl, void* user) {
    (void)ctl; (void)user;
    UIControlHandle wf = UICornerstone_FindControl(g_inst, "win_test");
    if (wf) UICornerstone_SetBool(g_inst, wf, "visible", 1);
}

void onWinClosed(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    int visible = 0;
    UICornerstone_GetBool(g_inst, ctl, "visible", &visible);
    printf("win-frame visible=%d\n", visible);
}
```

> 导出工程由设计器完成注册；用户只实现 handler。C 用 `g_inst` + C ABI，C++ 用 `g_ui` + Binding，混用会编译失败。

### 2.8 获取 WinFrame 内部控件实例

WinFrame 是复合控件，业务子控件挂在 **ClientPanel** 下。分两类获取：

1. **有 id 的业务子控件**（例如 JSON 中 `id:"edit_5"`）：直接 `FindControl("edit_5")`。`FindControl` 查实例级 id 表，WinFrame/容器内的子控件也会注册。
2. **WinFrame 固定内部件**（`title-bar` / `title-label` / `close-button` / `client-panel`）：它们没有用户 id，必须用 `GetPtr`。

C++ Binding：

```cpp
auto wf = g_ui->FindControl("win_test");
if (!wf.IsValid()) return;

// 1) 业务子控件：按 id 直接查
auto edit = g_ui->FindControl("win_edit");
if (edit.IsValid())
    edit.SetString(PropertyNames::kTextContent, "hello");

// 2) 固定内部件：GetPtr 取裸句柄，再包装成 Control
void* ch = wf.GetPtr(PropertyNames::kClientPanel);   // "client-panel"
if (ch) {
    auto client = g_ui->FromHandle(ch);
    // 往 WinFrame 添加子控件必须挂 client，不要直接 wf.AddChild(...)
    // client.AddChild(child);
}
```

C ABI：

```c
UIControlHandle wf = UICornerstone_FindControl(g_inst, "win_test");
UIControlHandle edit = UICornerstone_FindControl(g_inst, "win_edit");

void* ch = NULL;
if (wf && UICornerstone_GetPtr(g_inst, wf, "client-panel", &ch) && ch) {
    UIControlHandle client = (UIControlHandle)ch;
    // UICornerstone_AddChildControl(g_inst, client, child);
}
```

注意事项：

- `FindControl` 返回空/无效表示 id 不存在或未注册；使用前必须 `IsValid()`（C ABI 判 `NULL`）。
- **没有 `WinFrame::FindControl()` / 子树作用域版本**：两个 `FindControl` 都是实例级平铺 id 表，也不提供公开的子控件枚举。设计器工程要求 id 全局唯一，按 id 直接查即可。
- 业务子控件有 id 才能被 `FindControl` 找到；编程式 `CreateXxx` 默认不注册 id，需要时调用 `SetControlId`，或保留创建返回的 Control/句柄。
- **向 WinFrame 添加子控件时，父级必须是 `client-panel`**，不能用 WinFrame 本体。
- 标题建议用 `wf.SetString(PropertyNames::kTitle, "...")`（C ABI `UICornerstone_SetString(g_inst, wf, "title", ...)`），不要只改 `title-label` 的 caption。
- 事件回调里的 `ctl` 是触发事件的控件句柄；其它兄弟/子控件按 id `FindControl` 查找。

### 2.9 已知限制 / 失败排查

- 窗口首次打开层级不对：先确认预览/导出运行，再检查窗口是否在弹层池中；记录首次/第二次差异。
- 子控件看不见/被裁剪：确认父级是 `client-panel`，且 rect 在内容区内。
- 标题字体/颜色重开丢失：确认使用 `title`/`colors.title-text`，不要只改内部 `title-label` 的 caption。
- 关闭按钮颜色/命中异常：检查 `close-button` 四态色与透明色；透明色仍应保留图标命中。
- 设计画布看到的可见性与运行不一致：画布是编辑态强制显示；以模型 `visible` 为准。

## 3. Dialog

### 3.1 用途与结构速查

Dialog 是带“确定/取消”的弹窗：Popup + ConfirmPopup + 取消按钮。非模态，事件驱动，不阻塞主循环。

| 项 | 说明 |
|---|---|
| 控件类型 | `dialog` |
| 结构 | Popup 容器 + 内容区 + confirm-button / cancel-button |
| 打开 | `visible=1`（`open()` 语义） |
| 关闭 | 确定/取消/ESC/点击外部（按配置） |
| 事件 | 引擎 `confirm` / `cancel` / `close` |
| 关键属性 | `confirm-text`、`cancel-text`、`confirm-visible`、`close-on-esc`、`close-on-click-outside` |

### 3.2 结构图

![Dialog 结构](../assets/dialog-structure.svg)

### 3.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 打开按钮 | `btn_dlg_open` | `x=120, y=520, w=120, h=36` | Button，caption `打开 Dialog` |
| 弹窗 | `dlg_test` | `x=420, y=200, w=360, h=220` | type `dialog`；`centered=true`；确认文本 `确定`、取消文本 `取消` |
| 内容 Label | `dlg_label` | `x=20, y=20, w=280, h=28` | caption `Dialog 内容` |

操作：

1. 放 `btn_dlg_open` 和 `dlg_test`；把 `dlg_label` 放进 Dialog 内容区。
2. 设置 `confirm-text=确定`、`cancel-text=取消`、`close-on-esc=1`、`close-on-click-outside=1`。
3. 选中 `btn_dlg_open`，事件页绑定 `onClick` → `onBtnDlgOpen`。
4. 保存/重开，预览中点“打开 Dialog”，分别点确定、取消、Esc、外部。
5. 预期：弹窗显示/关闭正常；确定/取消/关闭事件按引擎语义触发；下层控件不穿透。

### 3.4 属性/语义检查

- [ ] 确认/取消按钮文本修改后设计画布立即更新。
- [ ] `confirm-visible=false` 时确定按钮隐藏。
- [ ] `close-on-esc` / `close-on-click-outside` 按配置生效。
- [ ] 内容子控件在内容区布局，按钮不遮挡内容。
- [ ] `centered` / rect / 尺寸符合设置；层级高于普通控件。
- [ ] 保存重开按钮文本、可见性、内容、事件保留。

### 3.5 视觉检查

- [ ] 居中/尺寸/背景/边框/阴影正常。
- [ ] 内容区与按钮区间距合理；长内容不溢出。
- [ ] 弹窗打开时下层控件不可交互；是否绘制遮罩按主题实现。
- [ ] 两个按钮对齐、文本不截断。

### 3.6 交互检查

- [ ] 通过 `visible=1` 或代码打开。
- [ ] 点确定：`onConfirm` 触发，弹窗关闭。
- [ ] 点取消：`onCancel` 触发，弹窗关闭。
- [ ] Esc / 点击外部：按配置关闭。
- [ ] 弹窗打开时点击下层控件不穿透；关闭后恢复。
- [ ] 一次只打开一个 Dialog；重复打开无残留。
- [ ] 保存重开后按钮文本、可见性、内容、事件保留。

### 3.7 事件绑定与值读取示例

> 设计器事件页已支持 Dialog 的 `onConfirm` / `onCancel` / `onClose`，导出链路按 `events.onConfirm` / `onCancel` / `onClose` 注册；下面的直接 Binding 仅用于自写宿主。

**直接 Binding（C++）**

```cpp
#include "Event.h"

Control dlg = g_ui->FindControl("dlg_test");
if (dlg.IsValid()) {
    dlg.SetCallback("confirm", [](const Event& e) {
        if (e.IsConfirm()) { /* 确定 */ }
    });
    dlg.SetCallback("cancel", [](const Event& e) {
        if (e.IsCancel()) { /* 取消 */ }
    });
    dlg.SetCallback("close", [](const Event& e) {
        if (!e.IsClose()) return;
        const int result = e.GetCloseResult();   // DialogResult
        (void)result;
    });
}
```

**打开/关闭**

```cpp
dlg.SetBool(PropertyNames::kVisible, true);    // open
dlg.SetBool(PropertyNames::kVisible, false);   // close
```

```c
UIControlHandle dlg = UICornerstone_FindControl(g_inst, "dlg_test");
if (dlg) UICornerstone_SetBool(g_inst, dlg, "visible", 1);
```

**C ABI 事件**

```c
static void onDlgConfirm(UIControlHandle ctl, const UIEventData* event, void* user) {
    (void)ctl; (void)event; (void)user;
}

UICornerstone_SetCallback(g_inst, dlg, "confirm", onDlgConfirm, NULL);
UICornerstone_SetCallback(g_inst, dlg, "cancel",  onDlgConfirm, NULL);
UICornerstone_SetCallback(g_inst, dlg, "close",   onDlgConfirm, NULL);
```

> 导出 C/C++ 工程的 handler 不要混用 `g_inst`/`g_ui`；若用设计器事件页绑定，先确认导出 `layout.json` 的 `events` 键与引擎事件名一致。

### 3.8 已知限制 / 失败排查

- 事件页已支持 Dialog 的确认/取消/关闭；若自写宿主直接注册，使用 `SetCallback("confirm"/"cancel"/"close", ...)`。
- 点确定/取消没反应：检查按钮是否被内容控件遮挡、`confirm-visible`、弹窗 `visible`，以及是否注册了对应回调。
- 点击外部不关闭：检查 `close-on-click-outside`，并确认点击位置不在子控件上。
- 弹窗打开时下层仍响应：检查是否走了非模态弹窗池、弹窗 rect 是否覆盖点击区域。
- 重复打开有残留：先关闭旧实例，再打开；记录重复打开次数和 `visible` 状态。导出工程若报 `control handle ... NOT owned by instance`，先检查 `layout.json` 的根级 Dialog/Popup/ConfirmPopup 是否在顶层 `dialogs` 数组（CR20261211001）。
- `button-order`（`cancel-confirm`/`confirm-cancel`）**CR20261210001 已修复并交付**：Dialog 动态区“按钮顺序”行、模型写回、导出、保存重开均已接通；`auto=2` 658/0 覆盖属性行/选中值/导出/重开，引擎 D12/D12b 覆盖 `removeAllControls()+recreateButtons()` 与 ColorPicker 打开态。默认 `cancel-confirm` 保持旧工程外观；仅在两个按钮都未显式 rect 时由 order 自动布局。
- 按钮顺序复测：在属性面板切换两种值，画布按钮左右互换；保存重开/导出 JSON 保留 `button-order`；显式 rect 时 order 不覆盖；`confirm-visible=false` 时取消落右下且内容区保留按钮行高度。

## 4. Popup

### 4.1 用途与结构速查

Popup 是无按钮浮层：用于“关于/帮助”、自定义浮层、下拉容器等。非模态，内容由子控件组成。

| 项 | 说明 |
|---|---|
| 控件类型 | `popup` |
| 结构 | Popup 容器 + 内容子控件 |
| 打开 | `visible=1` |
| 关闭 | 点击外部 / Esc（按配置）/ 代码 |
| 事件 | 引擎 `close` |
| 关键属性 | `close-on-esc`、`close-on-click-outside`、`centered`、`visible` |

### 4.2 结构图

![Popup 结构](../assets/popup-structure.svg)

### 4.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 打开按钮 | `btn_popup_open` | `x=120, y=520, w=120, h=36` | Button，caption `打开 Popup` |
| 浮层 | `popup_test` | `x=420, y=200, w=320, h=180` | type `popup`；`centered=true`；`close-on-esc=1`、`close-on-click-outside=1` |
| 内容 Label | `popup_label` | `x=20, y=20, w=240, h=28` | caption `Popup 内容` |

操作：

1. 放 `btn_popup_open` 和 `popup_test`；把 `popup_label` 放进内容区。
2. 设置关闭策略；保存/重开。
3. 预览中点“打开 Popup”，点击浮层空白、外部、按 Esc。
4. 预期：浮层显示/关闭正常；空白区吸收点击，不穿透；关闭后下层恢复交互。

### 4.4 属性/语义检查

- [ ] `close-on-esc` / `close-on-click-outside` 按配置生效。
- [ ] `centered` / rect / 尺寸符合设置。
- [ ] 内容子控件不被裁剪；靠近边缘时被钳制。
- [ ] `visible` 保存/重开保持。
- [ ] 浮层层级高于普通控件。

### 4.5 视觉检查

- [ ] 位置/居中、宽高、背景、边框、阴影正常。
- [ ] 内容不被裁剪；长文本不溢出。
- [ ] 关闭后无残留 hover/焦点框（已知 220：hover 可能保留到鼠标再次移动，不属于穿透）。

### 4.6 交互检查

- [ ] 通过 `visible=1` 或代码打开。
- [ ] 点击浮层空白区：事件被吸收，不穿透下层。
- [ ] 点击外部/按 Esc：按配置关闭。
- [ ] 关闭后下层控件恢复交互。
- [ ] 调整窗口大小后居中浮层重新居中。
- [ ] 重复打开/关闭无残留。

### 4.7 事件绑定与值读取示例

> 设计器事件页已支持 Popup 的 `onClose`（引擎事件名 `close`），导出链路按 `events.onClose` 注册；下面的直接 Binding 仅用于自写宿主。

```cpp
#include "Event.h"

Control popup = g_ui->FindControl("popup_test");
if (popup.IsValid()) {
    popup.SetCallback("close", [](const Event& e) {
        if (e.IsClose()) {
            const int result = e.GetCloseResult();
            (void)result;
        }
    });
}
```

```c
static void onPopupClose(UIControlHandle ctl, const UIEventData* event, void* user) {
    (void)event; (void)user;
    if (!ctl) return;
    int visible = 0;
    UICornerstone_GetBool(g_inst, ctl, "visible", &visible);
    (void)visible;
}

UIControlHandle popup = UICornerstone_FindControl(g_inst, "popup_test");
if (popup) {
    UICornerstone_SetBool(g_inst, popup, "visible", 1);
    UICornerstone_SetCallback(g_inst, popup, "close", onPopupClose, NULL);
}
```

### 4.8 已知限制 / 失败排查

- 事件页已支持 Popup 的 `onClose`；若自写宿主直接注册，使用 `SetCallback("close", ...)`。
- 点击浮层空白仍穿透：确认浮层可见且 rect 命中；空白区应吸收 MouseDown/Up/Move/Wheel。
- 点击外部不关闭：检查 `close-on-click-outside` 和点击位置是否在子控件上。
- 关闭后 hover 残留：已知视觉残留，鼠标再次移动后恢复，不属于穿透。
- 浮层居中偏移：确认 `centered` 与窗口尺寸；resize 后重新居中。

## 5. ConfirmPopup

### 5.1 用途与结构速查

ConfirmPopup 是带单个确认按钮的浮层：用于“知道了/确认”提示。非模态，Enter 或点击确认关闭。

| 项 | 说明 |
|---|---|
| 控件类型 | `confirm-popup` |
| 结构 | Popup 容器 + 内容区 + confirm-button |
| 打开 | `visible=1` |
| 关闭 | 确认 / Esc / 点击外部（按配置） |
| 事件 | 引擎 `confirm` / `close` |
| 关键属性 | `confirm-text`、`confirm-visible`、`close-on-esc`、`close-on-click-outside` |

### 5.2 结构图

![ConfirmPopup 结构](../assets/confirm-popup-structure.svg)

### 5.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 打开按钮 | `btn_confirm_open` | `x=120, y=520, w=140, h=36` | Button，caption `打开 ConfirmPopup` |
| 浮层 | `confirm_test` | `x=420, y=200, w=320, h=160` | type `confirm-popup`；确认文本 `知道了`；`confirm-visible=1` |
| 内容 Label | `confirm_label` | `x=20, y=20, w=240, h=28` | caption `操作完成` |

操作：

1. 放 `btn_confirm_open` 和 `confirm_test`；把 `confirm_label` 放进内容区。
2. 设置确认文本/可见性和关闭策略；保存/重开。
3. 预览中打开，点确认、按 Enter、按 Esc、点击外部。
4. 预期：只有一个确认按钮；确认/关闭事件触发；空白区吸收点击。

### 5.4 属性/语义检查

- [ ] 只有确认按钮，没有取消按钮；按钮文本/可见性正确。
- [ ] `confirm-visible=false` 时确认按钮隐藏。
- [ ] `close-on-esc` / `close-on-click-outside` 按配置生效。
- [ ] 内容区布局、居中、层级正常。
- [ ] 保存/重开确认文本、可见性、内容、事件保留。

### 5.5 视觉检查

- [ ] 位置/居中、尺寸、背景、边框、阴影正常。
- [ ] 内容不被按钮遮挡；长文本不溢出。
- [ ] 确认按钮对齐、文本不截断。

### 5.6 交互检查

- [ ] 点击确认或按 Enter：`onConfirm` 触发，浮层关闭。
- [ ] 按 Esc/点击外部：按配置关闭。
- [ ] `confirm-visible=false` 时确认按钮隐藏。
- [ ] 空白区吸收点击，不穿透。
- [ ] 重复打开/关闭无残留。

### 5.7 事件绑定与值读取示例

> 设计器事件页已支持 ConfirmPopup 的 `onConfirm` / `onClose`（引擎事件名 `confirm` / `close`），导出链路按 `events.onConfirm` / `onClose` 注册；下面的直接 Binding 仅用于自写宿主。

```cpp
#include "Event.h"

Control cp = g_ui->FindControl("confirm_test");
if (cp.IsValid()) {
    cp.SetCallback("confirm", [](const Event& e) {
        if (e.IsConfirm()) { /* 确认 */ }
    });
    cp.SetCallback("close", [](const Event& e) {
        if (e.IsClose()) {
            const int result = e.GetCloseResult();
            (void)result;
        }
    });
}
```

```c
static void onConfirmPopupEvent(UIControlHandle ctl, const UIEventData* event, void* user) {
    (void)event; (void)user;
    if (!ctl) return;
    int visible = 0;
    UICornerstone_GetBool(g_inst, ctl, "visible", &visible);
    (void)visible;
}

UIControlHandle cp = UICornerstone_FindControl(g_inst, "confirm_test");
if (cp) {
    UICornerstone_SetBool(g_inst, cp, "visible", 1);
    UICornerstone_SetCallback(g_inst, cp, "confirm", onConfirmPopupEvent, NULL);
    UICornerstone_SetCallback(g_inst, cp, "close", onConfirmPopupEvent, NULL);
}
```

### 5.8 已知限制 / 失败排查

- 事件页已支持 ConfirmPopup 的 `onConfirm` / `onClose`；若自写宿主直接注册，使用 `SetCallback("confirm"/"close", ...)`。
- 确认按钮不可见：检查 `confirm-visible`、按钮 rect 和内容遮挡。
- Enter 不确认：确认弹窗有焦点、`confirm-visible=1`，且没有被其他控件截获键盘。
- 点击外部不关闭：检查 `close-on-click-outside`；点击位置在子控件上时属正常。

## 6. Splitter

### 6.1 五种模式速查

`linked-layout-mode` 是只读属性，返回引擎判定的链接布局类别（`manual` / `flow` / `priority`）。结合是否有 links 与 anchor 配置，可区分下列五种用法：

| 模式 | 父容器 | 子控件关系 | 拖拽行为 | `moved` | 典型场景 |
|---|---|---|---|---|---|
| **Manual linked** | 普通/绝对父容器（无布局引擎） | Splitter + first/second 直接兄弟，写 `first-linked`/`second-linked` | 沿分割轴改两侧尺寸；组位置/尺寸固定 | 拖动中实际比例变化即触发，松开同值不重复 | 固定画布、固定尺寸弹窗、游戏 HUD 内的左右/上下分栏 |
| **Flow** | h-flow / v-flow | Splitter 作为流内邻居；不写 linked；至少一侧邻居 `flow-weight > 0` | 引擎按流权重/固定宽重排整链 | 同上（可能多次） | 主窗口自适应、多面板共享剩余空间、多级分栏 |
| **Anchor 跨轴-only（Manual）** | anchor | Splitter + first/second 三者同 `stretch-y`（竖条）或 `stretch-x`（横条），跨轴 offset 一致 | 跨轴跟随父容器；分割轴由 ratio 改两侧尺寸 | 同上（可能多次） | 高度跟随窗口的左右分栏；宽度跟随窗口的上下分栏 |
| **Handle** | 普通/绝对父容器；或 anchor 父容器但 Splitter 未设 anchor | 无 first/second linked | 只移动 Splitter 自身；开发者在 `onSplitterMoved` 回调中按 ratio 维护两侧布局 | 拖动中实际比例变化即触发 | 属性面板标签列、应用自定义布局、纯拖拽手柄 |
| **Priority** | anchor/grid 等布局引擎 | links 可缺席；有 links 但 anchor 组合/方向不满足 Manual | 布局优先；linked 几何不改 | **0** | 9 宫格/固定网格中只作分隔视觉，或明确禁用 linked 拖拽 |

统一说明：

- `linked-layout-mode` 只有 `manual` / `flow` / `priority` 三个值；上表的 **Anchor 跨轴-only** 与 **Handle** 都返回 `manual`，靠“三者 anchor 是否同跨轴”与“是否有 linked”区分。
- **Manual linked / Anchor 跨轴-only / Flow / Handle** 的 `moved` 频率已统一为“拖动中每次实际 ratio 变化触发；松开最终值不同补一次、同值不重复”。
- **Priority** 拖动/程序化 setter 都不触发 linked moved。
- 程序化 `setSplitRatio`：Manual linked（两侧齐全）与 Handle（无 linked）在实际 ratio 变化时触发；半链接、Flow、Priority 只读回、不 moved。
- 竖条（`orientation:"vertical"`）是左右分栏；横条（`orientation:"horizontal"`）是上下分栏。

### 6.2 图例

以下结构图按五种用法绘制，用于说明布局关系与拖拽时各边的变化。

**Manual linked（固定组）**

![Manual linked](../assets/splitter-mode-manual.svg)

**Flow（流布局，至少一侧弹性）**

![Flow](../assets/splitter-mode-flow.svg)

**Anchor 跨轴-only：竖条（左右分栏）**

![Anchor 竖条](../assets/splitter-mode-anchor-vertical.svg)

**Anchor 跨轴-only：横条（上下分栏）**

![Anchor 横条](../assets/splitter-mode-anchor-horizontal.svg)

**Handle（无 linked，纯手柄）**

![Handle](../assets/splitter-mode-handle.svg)

**Priority（布局优先，不可 linked 拖拽）**

![Priority](../assets/splitter-mode-priority.svg)

### 6.3 Manual linked

在画布左侧空白区新建 4 个控件（示例按 1280×800 画布两列三行排布，位于左上；全新 ID）：

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `manual_group` | `x=80, y=84, w=400, h=200` | 普通 Panel，layout 保持 `absolute`/无布局 |
| 第一侧 | `manual_first` | `x=0, y=0, w=197, h=200` | 无 anchor |
| 分割条 | `manual_split` | `x=197, y=0, w=6, h=200` | `orientation=vertical`、`thickness=6`、`first-linked=manual_first`、`second-linked=manual_second` |
| 第二侧 | `manual_second` | `x=203, y=0, w=197, h=200` | 无 anchor |

操作：

1. 放 `manual_group`，布局模式保持普通/绝对。
2. 以 `manual_group` 为放置目标，放三个子控件，设置上表 rect。
3. `manual_split` 设置链接、方向、厚度。
4. 保存/重开，选中 `manual_split` 左右拖动。
5. 预期：`linked-layout-mode=manual`；两侧宽度变化；组整体位置/尺寸不变。

### 6.4 Flow

在右上空白区新建（与 6.3 同一排布）：

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `flow_group` | `x=700, y=84, w=400, h=200` | `layout={type:"h-flow"}` |
| 第一侧 | `flow_first` | `x=0, y=0, w=197, h=200` | 固定段；不写 flow-weight |
| 分割条 | `flow_split` | `x=197, y=0, w=6, h=200` | `orientation=vertical`、`thickness=6`；**不写 linked** |
| 第二侧 | `flow_second` | `x=203, y=0, w=197, h=200` | `flow-weight=1`（弹性段） |

操作：

1. `flow_group` 布局模式选 `h-flow`。
2. 以 `flow_group` 为目标放三个子控件；`flow_split` 不设置 `first-linked`/`second-linked`。
3. `flow_second` 的 `flow-weight` 设为 `1`；至少一侧弹性，否则两侧固定时拖动只改前段固定宽，容易溢出。
4. 保存/重开，拖动 `flow_split`。
5. 预期：`linked-layout-mode=flow`；前段/后段按流布局重排；`moved` 可能多次。

### 6.5 Anchor 跨轴-only（竖条）

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `anchor_group` | `x=80, y=334, w=400, h=200` | `layout={type:"anchor"}` |
| 第一侧 | `anchor_first` | `x=0, y=0, w=197, h=200` | `anchor=stretch-y`、`anchorOffset` left/top/right/bottom 全 0 |
| 分割条 | `anchor_split` | `x=197, y=0, w=6, h=200` | `orientation=vertical`、`thickness=6`、`first-linked=anchor_first`、`second-linked=anchor_second`、`anchor=stretch-y`、offset 全 0 |
| 第二侧 | `anchor_second` | `x=203, y=0, w=197, h=200` | `anchor=stretch-y`、offset 全 0 |

操作：

1. `anchor_group` 布局模式选 `anchor`。
2. 以 `anchor_group` 为目标放三个子控件。
3. 三个子控件都设置 `anchor=stretch-y`（属性面板显示“纵向拉伸（X 自由）”），偏移 X/Y 都设 0；`anchor_split` 不能漏。
4. `anchor_split` 设置链接、方向、厚度。
5. 保存/重开后，用探针确认 `linked-layout-mode=manual`。
6. 左右拖动 `anchor_split`：父容器尺寸不变时，三者 y=0、height=200 保持不变；两侧宽度按 ratio 变化，第二侧右边界保持组边界 400。把 `anchor_group` 拉高（如 260）后，三者 height 同步变为 260，宽度不变。

> 关键：父容器 anchor + 三者同 `stretch-y` + top/bottom offset 一致。少一个 anchor、anchor 不同或 offset 不同都会变成 priority。

### 6.6 Anchor 跨轴-only（横条）

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `anchor_h_group` | `x=700, y=334, w=400, h=200` | `layout={type:"anchor"}` |
| 第一侧 | `anchor_h_first` | `x=0, y=0, w=400, h=97` | `anchor=stretch-x`、offset 全 0 |
| 分割条 | `anchor_h_split` | `x=0, y=97, w=400, h=6` | `orientation=horizontal`、`thickness=6`、`first-linked=anchor_h_first`、`second-linked=anchor_h_second`、`anchor=stretch-x`、offset 全 0 |
| 第二侧 | `anchor_h_second` | `x=0, y=103, w=400, h=97` | `anchor=stretch-x`、offset 全 0 |

操作：

1. `anchor_h_group` 布局模式选 `anchor`。
2. 三者 `anchor=stretch-x`（属性面板显示“横向拉伸（Y 自由）”），偏移 X/Y 设 0。
3. `anchor_h_split` 设置 horizontal、链接、厚度。
4. 保存/重开，确认 `linked-layout-mode=manual`。
5. 上下拖动：父容器尺寸不变时，三者 x=0、width=400 保持不变，高度按 ratio 变化；第二侧下边界保持 200。把 `anchor_h_group` 拉宽（如 520）后，三者 width 同步变为 520，高度不变。

> 竖条不要配 `stretch-x`，横条不要配 `stretch-y`；方向与 anchor 必须匹配。

### 6.7 Handle

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `handle_group` | `x=80, y=584, w=400, h=200` | 普通 Panel，无布局引擎 |
| 分割条 | `handle_split` | `x=197, y=0, w=6, h=200` | `orientation=vertical`、`thickness=6`；**无 first/second-linked** |

操作：

1. 放 `handle_group`，再放 `handle_split`；不设置任何链接。
2. 左右拖动：Splitter 自身移动，`onSplitterMoved` 上报 ratio；两侧布局由开发者在回调中按 ratio 维护。
3. 预期：`linked-layout-mode=manual`（无 linked 时走手柄），拖动中比例变化即 moved。
4. 真实例子：属性面板标签列 Splitter；应用在 `onSplitterMoved` 中按 ratio 更新 label-width。绑定与读取示例见 6.15。

### 6.8 Priority（负向/布局优先）

| 控件 | id | rect（父内局部） | 关键属性 |
|---|---|---|---|
| 父容器 | `priority_group` | `x=700, y=584, w=400, h=200` | `layout={type:"anchor"}` |
| 第一侧 | `priority_first` | `x=0, y=0, w=197, h=200` | `anchor=mid-left` |
| 分割条 | `priority_split` | `x=197, y=0, w=6, h=200` | `orientation=vertical`、链接 first/second、**无 anchor 或 anchor 不同** |
| 第二侧 | `priority_second` | `x=203, y=0, w=197, h=200` | `anchor=mid-right` |

操作：

1. 按上表建组；`priority_split` 设置链接但不要设 `stretch-y`，或让三者 anchor 不同。
2. 预期：`linked-layout-mode=priority`；拖 `priority_split` 不会改变两侧 linked 尺寸。
3. 该模式只用于“布局引擎决定几何、Splitter 仅作分隔视觉/禁用”的场景；不要指望它做可拖分栏。
4. 反向测试完成后，把 anchor 改回三者一致的 `stretch-y`，确认恢复 manual。

### 6.9 如何判断当前模式

设计器属性面板不显示 `linked-layout-mode`，用导出工程或探针：

```cpp
auto sp = ui->FindControl("anchor_split");
printf("mode=%s\n", sp.GetEnum(PropertyNames::kLinkedLayoutMode).c_str());
```

C ABI：

```c
UIControlHandle sp = UICornerstone_FindControl(g_inst, "anchor_split");
char mode[16];
UICornerstone_GetEnum(g_inst, sp, "linked-layout-mode", mode, sizeof mode);
```

预期值：

- `manual`：Manual linked / Anchor 跨轴-only / Handle；
- `flow`：h-flow / v-flow；
- `priority`：anchor 组合不满足、grid 等布局优先。

若 `anchor_group` 的探针返回 `priority`，按顺序检查：

1. `anchor_split` 是否漏设 `stretch-y`；
2. 三个成员 anchor 是否完全相同；
3. 三个成员 top/bottom offset 是否完全相同；
4. 竖条是否误用 `stretch-x`（或横条误用 `stretch-y`）；
5. 父容器是否真的是 `anchor`，而不是 h-flow/v-flow；
6. 三者是否直接兄弟。

### 6.10 场景选择

![Splitter 模式选择](../assets/splitter-mode-decision.svg)

| 需求 | 选择 |
|---|---|
| 固定画布/固定尺寸弹窗/游戏 HUD，组位置和尺寸都不变 | Manual linked |
| 主窗口自适应；Splitter 与兄弟控件共享剩余空间；多级分栏 | Flow（h-flow/v-flow + `flow-weight`） |
| 竖条左右分栏，高度跟随窗口/父容器，宽度仍可拖 | Anchor 跨轴-only + `stretch-y` |
| 横条上下分栏，宽度跟随窗口/父容器，高度仍可拖 | Anchor 跨轴-only + `stretch-x` |
| 只想要一个拖拽手柄，由开发者在 `onSplitterMoved` 回调中按 ratio 维护两侧布局 | Handle（无 linked，且无布局约束） |
| anchor/grid 已决定几何，只做视觉分隔 | Priority（不要期待 linked 拖拽） |

更直白的判断顺序：

1. 父容器是 h-flow/v-flow？→ Flow。
2. 没有 first/second linked，且父容器没有布局约束？→ Handle。
3. anchor/grid 布局约束了分割轴？→ Priority。
4. 需要跨轴跟父容器、分割轴仍可拖？→ Anchor 跨轴-only。
5. 其余固定组 → Manual linked。

> “无布局约束”指父容器没有布局引擎，或 anchor 父容器但 Splitter 未设 anchor；grid/flow 均视为有约束。

### 6.11 属性/语义检查

- [ ] `orientation:"vertical"` = 竖条/左右分栏；`horizontal` = 横条/上下分栏。
- [ ] `ratio` 0~1；拖拽/`SetFloat` 后读回与实际分割一致。
- [ ] 显式 `thickness` 切换方向后保持；未显式设置时按方向默认（vertical=4、horizontal=6）。
- [ ] `first-min`/`second-min` 生效，拖到极限不把一侧拖没。
- [ ] `linked-layout-mode` 与配置一致：Manual linked / Anchor 跨轴-only / Handle = `manual`；h-flow/v-flow = `flow`；其他 anchor/grid = `priority`。
- [ ] Anchor 组：三者同 `stretch-y`/`stretch-x` 且跨轴 offset 一致；缺一个或方向不匹配会落 priority。
- [ ] Flow 组：至少一侧 `flow-weight > 0`；两侧都固定时拖动只改前段固定宽，后段不补偿。

### 6.12 视觉/交互检查

- [ ] `vertical` 为竖条、左右分栏；`horizontal` 为横条、上下分栏。
- [ ] 设置链接或切换方向后，second 按方向对齐到 first 右侧/下方；分割条落在两者之间；旧工程重开自动对齐。
- [ ] 方向切换保持新跨轴组尺寸：竖→横组宽不变、横→竖组高不变。
- [ ] 正常链接/打开路径 second 的轴向尺寸由 ratio 决定，不被 first-based align 钉回模型宽度。
- [ ] Manual 组位置/尺寸固定；Anchor 跨轴组只在跨轴跟随父容器；Flow 组与兄弟控件共享空间。
- [ ] 第二面板右侧/下侧留白时，拖 Splitter/设 ratio 后 second.right/bottom 保持原组边界，不被拉到画布边缘。
- [ ] 无 linked 手柄：`SetFloat(ratio)`/拖拽触发 moved；单侧 half-link 只读回 ratio、不 moved。
- [ ] 清空 linked：属性面板把 `first-linked`/`second-linked` 选为“（未设置）”后，`GetPtr` 立即为空；单侧清空保留另一侧；两侧清空回手柄模式；保存/重开不复活。
- [ ] thickness、线条 normal/hover/drag 色正常。
- [ ] 属性面板两侧链接行显示当前目标 ID。

### 6.13 拖动与撤销

- [ ] 编辑画布拖动 Splitter：不触发智能对齐/网格吸附，两侧 Panel 不因吸附错位；释放不回弹；保存重开保持。
- [ ] Manual linked：两侧面板实时变化，组边界保持；Flow：按引擎权重链重排；Priority：不自动改 linked 几何。
- [ ] Preview/导出中拖动：两侧面板实时变化。
- [ ] 拖到极限受 first-min/second-min 限制。
- [ ] 悬停/拖动颜色和光标变化，移出恢复。
- [ ] 松开最终值不同时补一次 moved；同值不重复。
- [ ] 方向切换后新跨轴组尺寸保持，轴向按父容器可用空间重算。
- [ ] 外层窗口缩放宽高：Manual 组保持，Anchor 跨轴组跨轴跟随，Flow 按流布局重排。
- [ ] 链接 ID 无效、两侧不同父：拖动不联动、不崩溃。
- [ ] 保存重开后链接、orientation、ratio、min size 保留。
- [ ] 撤销/重做：Splitter 的 rect/ratio/anchor/flow-weight 与两侧模型一致。

### 6.14 事件与导出检查

事件绑定和 ratio 读取的完整代码示例见 6.15；本节只列检查项。

- [ ] 事件面板：Splitter 选中后事件类型含 `onSplitterMoved`；绑定后设计期拖动/设 ratio 日志出现 handler；`event_list.json` 含该事件，保存/重开不丢。
- [ ] 导出 C++ 工程：handler 的 `ctl` 非空；用 `g_ui->FromHandle(ctl).GetFloat(PropertyNames::kRatio)` 读回 0~1。直接用 Binding `SetCallback("moved", ...)` 时，`Event::GetMovedPosition()` 返回同一比例。
- [ ] 导出 C 工程：handler 的 `ctl` 非空；用 `UICornerstone_GetFloat(g_inst, ctl, "ratio", &r)` 读回。
- [ ] handler 体按语言原样导出：C 用 `g_inst`，C++ 用 `g_ui`，不要混用。
- [ ] moved 频率：Manual linked / Anchor 跨轴-only / Flow / Handle 拖动中实际 ratio 变化可多次触发；Priority 0；程序化 `setSplitRatio` 仅 Manual linked / Anchor（两侧齐全）与 Handle 实际变化触发，半链接/Flow/Priority 只读回。
- [ ] handler 可能高频调用：保持轻量/幂等，必要时按最终 ratio 去抖/节流。
- [ ] 复验样本：同一 5 次 Move 轨迹，Manual linked / Anchor 跨轴-only / Flow / Handle 都应按实际 ratio 变化收到多次回调，松开不重复。

### 6.15 事件绑定与 ratio 读取

`onSplitterMoved` 上报的是本次拖动的实际 ratio（0~1，第一侧占可用跨度的比例）。Manual linked / Flow / Anchor 跨轴-only 的几何由引擎维护，回调通常只用于记录或联动其他控件；Handle 模式只移动 Splitter 自身，两侧布局需要开发者在回调中读取 ratio 后自行维护。

**设计器事件面板**

1. 选中 Splitter，打开“事件”页。
2. 事件类型选 `onSplitterMoved`，handler 名填 `onManualSplitMoved`，点“添加绑定”。
3. 保存/导出后，`layout.json` 中该控件会带 `events.onSplitterMoved`，并在导出工程生成对应的 handler 声明和空实现。

**导出 C++ 工程**

`events.cpp`：

```cpp
#include "events.h"
#include "UICornerstone.h"
#include "Control.h"
#include "PropertyNames.h"

void onManualSplitMoved(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;

    const float ratio =
        g_ui->FromHandle(ctl).GetFloat(PropertyNames::kRatio);   // 0~1
    // Handle 模式引擎不会自动移动两侧面板：
    // 按 ratio 更新两侧布局，例如 first 宽度 = ratio * 可用跨度，
    // second 的 x/宽度相应调整（记得减去 Splitter thickness）。
}
```

`main.cpp` 注册（必须在 `LoadLayout` 之前）：

```cpp
ui->RegisterAction("onManualSplitMoved", [](Control c) {
    onManualSplitMoved(c.Handle(), nullptr);
});
```

**导出 C 工程**

`events.c`：

```c
#include "events.h"

void onManualSplitMoved(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;

    float ratio = 0.0f;
    if (!UICornerstone_GetFloat(g_inst, ctl, "ratio", &ratio)) return;
    // ratio 0~1；按 ratio 更新两侧布局
}
```

`main.c` 注册（必须在加载布局之前）：

```c
UICornerstone_RegisterAction(g_inst, "onManualSplitMoved",
                             onManualSplitMoved, NULL);
```

**直接使用 Binding（不用事件面板）**

```cpp
#include "Event.h"

Control sp = ui->FindControl("manual_split");
sp.SetCallback("moved", [](const Event& e) {
    if (!e.IsMoved()) return;
    const float ratio = e.GetMovedPosition();   // 0~1
    // 按 ratio 更新两侧布局
});
```

`GetMovedPosition()` 与 `GetFloat("ratio")` 读取的是同一次拖动的实际比例；前者来自事件负载，后者是控件当前属性。

> C 导出工程用 `g_inst` + `UICornerstone_*`，C++ 导出工程用 `g_ui` + Binding；设计器会原样导出 handler 体，混用会编译失败。handler 可能高频触发，更新布局时保持幂等，必要时按最终 ratio 节流。

### 6.16 已知限制

- h-flow/v-flow 内不要写 `first-linked`/`second-linked`：Splitter 走 Flow，链接不参与；用邻居顺序并给至少一侧 `flow-weight`。
- Flow Splitter 不挂设计器 `HandleControl`（否则绕过引擎流布局）；Manual 家族（Manual linked / Anchor 跨轴-only / Handle）使用设计器手柄。
- Anchor 跨轴-only 要求三者同 anchor、同跨轴 offset、方向匹配；否则进入 Priority。
- 父容器 anchor 但三者都没有 anchor 时，引擎也可能返回 `manual`，但跨轴不会固定，不属于 Anchor 跨轴-only 用法。
- Priority 下 `setSplitRatio` 只读回、不 moved、不改几何；不要依赖 linked 拖拽。
- 普通容器保存/导出时，带 `first-linked`/`second-linked` 的 Splitter 会稳定排到两侧 Panel 之后；flow 容器保持原邻居顺序。手写/脚本生成 CSD 时同样要让两侧面板先于 Splitter 出现，否则加载时 `second-linked` 解析失败并退化为 priority。
- 链接目标不存在或 first/second 不同父：不联动、不崩溃；保存前应修正。
- 如果导出 `layout.json` 中链接存在但预览不联动：先确认父容器模式（Manual/Flow/Anchor/Priority）与 `linked-layout-mode`，保留最小布局定位。

## 7. ScrollBar

### 7.1 用途与结构速查

ScrollBar 是独立滚动条：滑块 + 轨道，支持垂直/水平、页大小、步长、拖拽和滚轮。独立 ScrollBar 只产生滚动值，不会自动滚动另一个控件。

| 项 | 说明 |
|---|---|
| 控件类型 | `scroll-bar` |
| 方向 | `vertical` / `horizontal` |
| 关键属性 | `value`、`range.min/max`、`page-size`、`step-size`、`thickness` |
| 事件 | 引擎 `position-changed`（value/pageSize/maxValue） |
| 交互 | 拖滑块、点击轨道翻页、滚轮按 step-size 步进 |
| 设计期 | 可拖动滑块，属性面板实时回填 |

### 7.2 结构图

![ScrollBar 结构](../assets/scroll-bar-structure.svg)

### 7.3 新建示例

| 控件 | id | rect | 关键属性 |
|---|---|---|---|
| 垂直滚动条 | `scroll_v` | `x=120, y=120, w=24, h=240` | `orientation=vertical`、`range=0..100`、`value=30`、`page-size=20`、`step-size=5`、`thickness=16` |
| 水平滚动条 | `scroll_h` | `x=260, y=400, w=240, h=24` | `orientation=horizontal`、`range=0..100`、`value=60`、`page-size=20`、`step-size=5`、`thickness=16` |

操作：

1. 放两个 ScrollBar，按上表设置 rect 和属性。
2. 保存/重开，预览中拖动滑块、点击轨道、滚轮上下。
3. 预期：滑块跟手；点击轨道按 `page-size` 翻页；滚轮按 `step-size` 步进；value 到达 min/max 后被钳制。
4. 导出工程中验证 `position-changed` 回调和 value 读取。

### 7.4 属性/语义检查

- [ ] `orientation` 切换后滑块方向/厚度正确。
- [ ] `range-min` / `range-max`、`value` 与属性面板一致；value 被 clamp。
- [ ] `page-size` 决定滑块长度；点击轨道翻一页。
- [ ] `step-size` 决定滚轮步进。
- [ ] `thickness` 与 rect 短边一致（垂直→宽、水平→高）。
- [ ] 保存/重开方向、范围、page-size、step-size、value 保留。

### 7.5 视觉检查

- [ ] 滑块长度随 page-size 变化；轨道/滑块 normal/hover/pressed 颜色正常。
- [ ] 垂直/水平方向与状态正确。
- [ ] 轨道两端不被裁剪；数值变化时滑块不越界。
- [ ] 内嵌 TextArea/ComboBox 的滚动条与独立 ScrollBar 样式区分。

### 7.6 交互检查

- [ ] 拖动滑块：value 实时变化，滑块跟手。
- [ ] 点击轨道：按 page-size 翻页。
- [ ] 滚轮落在滚动条上：按 step-size 步进（上减下增）。
- [ ] value 到达 min/max 后继续操作被钳制。
- [ ] 按 7.7 绑定后 `position-changed` 触发 `[Events]` 日志。
- [ ] 水平/垂直方向都测一遍。
- [ ] 保存重开后方向、范围、page-size、step-size、value 保留。

### 7.7 事件绑定与值读取示例

> 设计器事件页已把 ScrollBar 对齐为 `onPositionChanged`（引擎事件 `position-changed`，参数：value/pageSize/maxValue），导出链路按 `events.onPositionChanged` 注册；`onValueChanged` 不再用于 ScrollBar。

**直接 Binding（C++）**

```cpp
#include "Event.h"

Control sb = g_ui->FindControl("scroll_v");
if (sb.IsValid()) {
    sb.SetCallback("position-changed", [](const Event& e) {
        if (!e.IsPositionChanged()) return;
        const float value = e.GetPositionChanged();   // 当前 value
        // 按 value 更新目标控件滚动位置
    });
}
```

**导出 C++ handler（若使用事件页/JSON 绑定）**

```cpp
void onScrollChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    const float value = g_ui->FromHandle(ctl).GetFloat(PropertyNames::kValue);
    printf("scroll value=%f\n", value);
}
```

**导出 C 工程**

```c
void onScrollChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    float value = 0.0f;
    if (!UICornerstone_GetFloat(g_inst, ctl, "value", &value)) return;
    printf("scroll value=%f\n", value);
}
```

```c
// 导出事件（layout.json 的 events.onPositionChanged 指向 onScrollChanged）
UICornerstone_RegisterAction(g_inst, "onScrollChanged", onScrollChanged, NULL);

// 或直接绑定引擎事件
static void onScrollPositionChanged(UIControlHandle ctl, const UIEventData* event, void* user) {
    (void)event; (void)user;
    if (!ctl) return;
    float value = 0.0f;
    if (UICornerstone_GetFloat(g_inst, ctl, "value", &value))
        printf("scroll value=%f\n", value);
}

UIControlHandle scroll = UICornerstone_FindControl(g_inst, "scroll_v");
if (scroll)
    UICornerstone_SetCallback(g_inst, scroll, "position-changed",
                              onScrollPositionChanged, NULL);
```

> 独立 ScrollBar 只产生 value；要滚动 TextArea/ListView，需在回调中把 value 写回目标控件，或使用其内嵌滚动条。

### 7.8 已知限制 / 失败排查

- 事件页应显示 `onPositionChanged`；若仍是 `onValueChanged`，检查设计器版本/事件表，旧绑定需删除后重新绑定。
- 滑块不跟手：检查 `range`、`page-size`、`thickness` 与 rect 短边是否匹配。
- 点击轨道翻页异常：确认 `page-size` 不是 0，且 value 被 clamp。
- 滚轮不生效：确认鼠标落在滚动条上；滚轮在条外会交给 Panel。
- 独立 ScrollBar 不滚动其它控件：这是设计语义；需要在回调中写回目标。
- 内嵌滚动条与独立滚动条样式不一致：分别检查 TextArea/ComboBox 的内嵌属性。

## 8. Button

### 8.1 用途与结构速查

Button 是带文字和状态色的点击控件；caption 由内部 Label 承载。

| 项 | 说明 |
|---|---|
| 控件类型 | `button` |
| 主要内容 | `caption`、`font-size`、状态色 |
| 事件 | `onClick`（`click`） |
| 典型场景 | 命令触发、打开弹窗/窗口 |

### 8.2 结构图

![Button 结构](../assets/button-structure.svg)

### 8.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 按钮 | `btn_test` | `x=120, y=120, w=140, h=36`；caption=`点击我` |
| 显示文本 | 内部 Label | 由 caption 自动创建/复用 |

操作：

1. 放 `btn_test`，设置 caption、字号和状态色。
2. 事件页绑定 `onClick` → `onBtnTest`。
3. 预览点击、按 Enter/Space（焦点态）、禁用态点击。
4. 预期：点击/键盘触发一次；禁用不触发；文字不截断。

### 8.4 属性/语义检查

- [ ] `caption` 修改后画布/预览/导出一致。
- [ ] `font-size` 只影响标题文本；不改变控件 rect。
- [ ] `visible=false` 隐藏；`enabled=false` 不响应点击。
- [ ] 切换 normal/hover/pressed/disabled 状态色正常。

### 8.5 视觉检查

- [ ] 文字居中、不溢出；长文本按控件裁剪策略处理。
- [ ] 悬停/按下/禁用状态可区分。

### 8.6 交互检查

- [ ] 点击、Enter/Space 均触发 click。
- [ ] 禁用状态不触发；隐藏状态不命中。
- [ ] 快速连点不产生重复业务副作用（handler 自行幂等）。

### 8.7 事件与导出检查

- [ ] 事件页可绑定 `onClick`。
- [ ] 导出 C/C++ handler 的 ctl 非空。
- [ ] 预览 `[Events]` 与导出日志一致。

### 8.8 事件绑定与值读取示例

**导出 C++**

```cpp
void onBtnTest_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto b = g_ui->FromHandle(ctl);
    printf("button=%s\n", b.GetString(PropertyNames::kCaption).c_str());
}
```

**导出 C**

```c
void onBtnTest_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    char cap[128] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "caption", cap, sizeof cap, &len);
    printf("button=%s\n", cap);
}
```

### 8.9 已知限制 / 失败排查

- caption 为空时仍保留内部 Label，不要依赖空文本判断控件是否存在。
- 键盘触发依赖焦点；测试时先让 Button 获得焦点。
- 不要用 click 绑定做长耗时操作，避免阻塞事件循环。


## 9. Label

### 9.1 用途与结构速查

Label 是纯文本显示控件；默认不参与点击，设置 clickable 后才可绑定 onClick。

| 项 | 说明 |
|---|---|
| 控件类型 | `label` |
| 主要内容 | `caption`、字体、文字色、阴影 |
| 事件 | `onClick`（需 `clickable=1`） |
| 典型场景 | 标题、说明、状态文本 |

### 9.2 结构图

![Label 结构](../assets/label-structure.svg)

### 9.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 标签 | `label_test` | `x=120, y=120, w=240, h=28`；caption=`状态文本` |
| 字体 | 属性行 | `font`/`font-size`/`font-file` |

操作：

1. 放 `label_test`，设置 caption 和字体。
2. 需要点击时设 `clickable=1`，事件页绑定 `onClick`。
3. 预览点击文本区域；修改字体/字号/颜色。
4. 预期：文本不裁切；clickable=0 时不触发点击。

### 9.4 属性/语义检查

- [ ] `caption`、字体、字号、颜色、阴影保存/重开保留。
- [ ] `font-file`/`font-resource` 路径无效时给出日志或回退。
- [ ] `clickable=0` 时点击穿透到下层（按布局）。
- [ ] 长文本换行/裁剪符合控件设置。

### 9.5 视觉检查

- [ ] 字体渲染清晰；粗体/斜体/下划线组合生效。
- [ ] 文字阴影偏移/模糊正常，不遮挡其他控件。

### 9.6 交互检查

- [ ] clickable=1 时点击命中；clickable=0 时不命中。
- [ ] 文本热区与 rect 一致，不因字体变化错位。

### 9.7 事件与导出检查

- [ ] 事件页仅在 clickable 时绑定 `onClick`（否则无意义）。
- [ ] 导出 handler 能读取 caption。

### 9.8 事件绑定与值读取示例

```cpp
void onLabelTest_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto label = g_ui->FromHandle(ctl);
    printf("label=%s\n", label.GetString(PropertyNames::kCaption).c_str());
}
```

```c
void onLabelTest_Click(UIControlHandle ctl, void* user) {
    (void)user;
    char cap[128] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "caption", cap, sizeof cap, &len);
    printf("label=%s\n", cap);
}
```

### 9.9 已知限制 / 失败排查

- Label 默认不接收点击；忘记设 clickable 是“事件不触发”的常见原因。
- 自定义字体文件相对 resourceRoot；路径无效会回退默认字体。
- 自动扩展尺寸（expand）可能影响父容器布局，测试时固定 rect 与 expand 各测一次。


## 10. Image

### 10.1 用途与结构速查

Image（引擎类型 image / Actor）是纯显示控件：定义图片资源并选择缩放方式，不参与事件命中。

| 项 | 说明 |
|---|---|
| 控件类型 | `image`（Actor） |
| 资源 | `image` 文件路径 / `image-resource` 资源 ID |
| 缩放 | `scale-type`: stretch/fit-center/center-crop/none/tile |
| 事件 | 无（纯显示） |

### 10.2 结构图

![Image 结构](../assets/image-structure.svg)

### 10.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 图片 | `image_test` | `x=120, y=120, w=240, h=140`；`image=images/hero.png`；`scale-type=fit-center` |
| 内存资源 | 同控件 | `image-resource=<资源 ID>`（经 MemoryResourceProvider/ resourceProviders 注册） |

资源目录示例：

```text
resourceRoot/
  images/hero.png
```

操作：

1. 把图片放到工程 `resourceRoot` 下的 `images/` 目录（例如 `assets/images/hero.png`）。
2. 放 `image_test`，属性面板填 `image=images/hero.png`，选择 `scale-type`。
3. 或注册内存资源，填 `image-resource=<资源 ID>`；文件路径也可用 `image=provider:hero`。
4. 预览检查缩放/裁剪；保存重开确认路径/资源 ID 保留。

> `resourceRoot` 由导出工程的 `Config`/`main` 设置；设计器预览使用项目资源根。

### 10.4 属性/语义检查

- [ ] `image` 是相对 resourceRoot 的路径，不是相对 .csd 文件。
- [ ] `image-resource` 与 `provider:` 资源 ID 需先挂载/注册。
- [ ] `scale-type` 五种模式：拉伸/适应/裁切/原尺寸/平铺。
- [ ] `alpha` 0~255；`match-parent-rect` 强制使用目标矩形。
- [ ] 资源缺失时控件不崩溃，但应检查日志并给出占位。

### 10.5 视觉检查

- [ ] 图片不变形（fit-center/center-crop）；平铺末行/末列裁切正确。
- [ ] 透明 PNG 背景透明；alpha 生效。
- [ ] 不同 scale-type 下不溢出控件 rect（tile 除外按设计裁切）。

### 10.6 交互检查

- [ ] Image 无点击/悬停事件；需要点击请用 Button 或在其上叠 Button。
- [ ] 改变 rect 后图片按 scale-type 重排。
- [ ] 资源热替换后重新打开/预览能刷新。

### 10.7 事件与导出检查

- [ ] 无事件可绑定。
- [ ] 导出 JSON 保留 `image`/`image-resource`/`scale-type`。
- [ ] 导出资源目录包含对应图片。

### 10.8 事件绑定与值读取示例

```cpp
auto img = g_ui->FindControl("image_test");
if (img.IsValid()) {
    img.SetString(PropertyNames::kImage, "images/hero.png");
    img.SetEnum(PropertyNames::kScaleType, "fit-center");
}
```

```c
UIControlHandle img = UICornerstone_FindControl(g_inst, "image_test");
if (img) {
    UICornerstone_SetString(g_inst, img, "image", "images/hero.png");
    UICornerstone_SetEnum(g_inst, img, "scale-type", "fit-center");
}
```

资源定义示例：

```json
{ "type": "image", "id": "image_test",
  "rect": { "x": 120, "y": 120, "w": 240, "h": 140 },
  "image": "images/hero.png", "scale-type": "fit-center" }
```

### 10.9 已知限制 / 失败排查

- `image` 路径相对 resourceRoot；不要写绝对路径或相对 .csd 的路径。
- 内存 provider 模式不读磁盘，所有图片需按原串注册；`provider:` 是保留前缀。
- Image 不参与命中/遮挡，不能作为点击目标。


## 11. CheckBox

### 11.1 用途与结构速查

CheckBox 是三态勾选控件，文字可左/右布局；状态变化触发 check-changed。

| 项 | 说明 |
|---|---|
| 控件类型 | `check-box` |
| 状态 | `check-state`: `unchecked` / `checked` / `indeterminate`（`checked` 为 bool 别名） |
| 布局 | `layout`: text-right / text-left |
| 事件 | `onCheckChanged`（`check-changed`） |

### 11.2 结构图

![CheckBox 结构](../assets/check-box-structure.svg)

### 11.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 复选框 | `check_test` | `x=120, y=120, w=180, h=24`；caption=`启用` |
| 初始状态 | 属性行 | `check-state=checked` |

操作：

1. 放 `check_test`，设置 caption、初始 check-state、文字布局。
2. 事件页绑定 `onCheckChanged` → `onCheckTest`。
3. 预览点击/按 Space，循环 0→1→2→0（按三态配置）。
4. 预期：每次状态变化回调携带新状态；文字不遮挡勾选框。

### 11.4 属性/语义检查

- [ ] `check-state` 枚举写入/读回一致；`checked` bool 别名语义一致；程序化写入在值变化时触发。
- [ ] `layout` 左/右布局正确。
- [ ] `caption` 字体/字号/颜色保存重开保留。
- [ ] 禁用态不响应点击。

### 11.5 视觉检查

- [ ] 勾选框与文字对齐；勾选/半选图形清晰。
- [ ] 悬停/按下/禁用状态可区分。

### 11.6 交互检查

- [ ] 点击文字与勾选框都能切换。
- [ ] 键盘 Space 切换；焦点环正常。
- [ ] 点击不穿透到下层。

### 11.7 事件与导出检查

- [ ] 事件页可绑定 `onCheckChanged`。
- [ ] 导出 handler 能读取 `check-state` 枚举；事件负载为 0/1/2。
- [ ] 保存/重开初始状态与绑定保留。

### 11.8 事件绑定与值读取示例

```cpp
void onCheckTest_Changed(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    const std::string state =
        g_ui->FromHandle(ctl).GetEnum(PropertyNames::kCheckState);
    printf("check-state=%s\n", state.c_str());
}
```

```c
void onCheckTest_Changed(UIControlHandle ctl, void* user) {
    (void)user;
    char state[32] = {0};
    UICornerstone_GetEnum(g_inst, ctl, "check-state", state, sizeof state);
    printf("check-state=%s\n", state);
}
```

### 11.9 已知限制 / 失败排查

- 事件负载的三态值是 0/1/2；`check-state` 属性是枚举字符串，`checked` 只是 bool 别名。
- 点击文字区域才切换；rect 外的文字不会命中。
- 程序化 set check-state 也可能触发回调，注意幂等。


## 12. EditBox

### 12.1 用途与结构速查

EditBox 是单行输入框，支持只读、选区、剪贴板和文本/Enter 事件。

| 项 | 说明 |
|---|---|
| 控件类型 | `edit-box` |
| 主要内容 | `text`、字体、只读 |
| 事件 | `onTextChanged` / `onEnter` |
| 典型场景 | 表单输入、搜索框 |

### 12.2 结构图

![EditBox 结构](../assets/edit-box-structure.svg)

### 12.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 输入框 | `edit_test` | `x=120, y=120, w=220, h=30`；text=`hello` |
| 只读态 | 同控件 | `read-only=1` 用于复制/选择测试 |

操作：

1. 放 `edit_test`，设置 text、字体、只读。
2. 事件页绑定 `onTextChanged` → `onEditChanged`，`onEnter` → `onEditEnter`。
3. 预览输入/删除/粘贴/回车；测试只读态选择复制。
4. 预期：文本变化触发 text-changed；Enter 触发 enter；只读不写。

### 12.4 属性/语义检查

- [ ] `text` 读写一致；`read-only=1` 禁止编辑但保留选择/复制。
- [ ] 字体/字号/文本色保存重开保留。
- [ ] 长文本水平滚动/光标跟随正常。
- [ ] 粘贴/剪切/删除选区行为符合预期。

### 12.5 视觉检查

- [ ] 文本不溢出边框；光标可见。
- [ ] 焦点/非焦点状态可区分。

### 12.6 交互检查

- [ ] 输入法/键盘输入正常；Enter 不插入换行。
- [ ] Tab 焦点切换、Esc 行为按焦点系统。
- [ ] 只读态可全选/复制，不可修改。

### 12.7 事件与导出检查

- [ ] 事件页可绑定 `onTextChanged`/`onEnter`。
- [ ] 导出 handler 能读取全文；C/C++ 不混用。
- [ ] 保存/重开文本、只读、事件保留。

### 12.8 事件绑定与值读取示例

```cpp
void onEditChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto edit = g_ui->FromHandle(ctl);
    printf("text=%s\n", edit.GetString(PropertyNames::kTextContent).c_str());
}
```

```c
void onEditChanged(UIControlHandle ctl, void* user) {
    (void)user;
    char text[512] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "text", text, sizeof text, &len);
    printf("text=%s\n", text);
}
```

### 12.9 已知限制 / 失败排查

- text-changed 在每次插入/删除后触发，handler 可能高频，避免重布局。
- 只读态不触发文本变化。
- Enter 事件与文本变化是两条独立事件。


## 13. TextArea

### 13.1 用途与结构速查

TextArea 是多行编辑框，带内嵌滚动条；支持自动滚到底和文本/Enter 事件。

| 项 | 说明 |
|---|---|
| 控件类型 | `text-area` |
| 主要内容 | `text`、字体、只读、`auto-scroll` |
| 事件 | `onTextChanged` / `onEnter` |
| 典型场景 | 日志、备注、长文本 |

### 13.2 结构图

![TextArea 结构](../assets/text-area-structure.svg)

### 13.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 文本域 | `area_test` | `x=120, y=120, w=300, h=140`；text=`第一行\n第二行` |
| 滚动 | 属性行 | `auto-scroll=1` 日志式；0 编辑式 |

操作：

1. 放 `area_test`，设置多行 text、字体、auto-scroll。
2. 事件页绑定 `onTextChanged`/`onEnter`。
3. 预览输入多行、回车、滚轮、滚动条拖拽。
4. 预期：文本变化回调全文；Enter 插入换行并触发 enter。

### 13.4 属性/语义检查

- [ ] `text` 多行读写；`auto-scroll` 两种模式行为不同。
- [ ] 内嵌滚动条 page-size/滑块跟随内容。
- [ ] 只读态可选择/复制，不修改。
- [ ] 字体/字号/文本色保存重开保留。

### 13.5 视觉检查

- [ ] 行距/换行清晰；长行水平滚动或裁剪符合设置。
- [ ] 滚动条不遮挡文本。

### 13.6 交互检查

- [ ] 输入/粘贴多行文本正常。
- [ ] 滚轮/拖动滚动条/键盘导航正常。
- [ ] 文本末尾输入后按 auto-scroll 规则滚动。

### 13.7 事件与导出检查

- [ ] 事件页可绑定 `onTextChanged`/`onEnter`。
- [ ] 导出 handler 能读取全文（长文本注意缓冲）。
- [ ] 保存/重开内容、滚动、事件保留。

### 13.8 事件绑定与值读取示例

```cpp
void onAreaChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto area = g_ui->FromHandle(ctl);
    printf("text=%s\n", area.GetString(PropertyNames::kTextContent).c_str());
}
```

```c
void onAreaChanged(UIControlHandle ctl, void* user) {
    (void)user;
    char text[4096] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "text", text, sizeof text, &len);
    printf("text-len=%d\n", len);
}
```

### 13.9 已知限制 / 失败排查

- 长文本读取注意 C 缓冲长度；GetString 的 `outLen` 返回完整长度。
- auto-scroll=false 时 setText 不会自动滚到底，需要显式 scrollToBottom。
- TextArea 内嵌滚动条不要与独立 ScrollBar 混淆。


## 14. ProgressBar

### 14.1 用途与结构速查

ProgressBar 显示 0~100 的进度/数值，支持水平/垂直、百分比/自定义文本。

| 项 | 说明 |
|---|---|
| 控件类型 | `progress-bar` |
| 主要内容 | `value`、`range`、`style`（horizontal/vertical）、`text-mode` |
| 事件 | `onValueChanged`（`value-changed`） |
| 典型场景 | 加载进度、任务完成度 |

### 14.2 结构图

![ProgressBar 结构](../assets/progress-bar-structure.svg)

### 14.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 水平进度条 | `bar_test` | `x=120, y=120, w=300, h=24`；value=60；range=0..100；style=horizontal |
| 垂直进度条 | `bar_v` | `x=450, y=120, w=24, h=200`；value=60；style=vertical |
| 文本模式 | 属性行 | `text-mode=percent` |

操作：

1. 放 `bar_test` 和 `bar_v`，分别设置 horizontal/vertical、value/range/text-mode。
2. 事件页绑定 `onValueChanged` → `onBarChanged`。
3. 预览中 setValue/拖动（若可交互）观察填充和文本。
4. 预期：值变化回调；百分比文本正确；垂直方向旋转正确。

### 14.4 属性/语义检查

- [ ] `value` 被 clamp 到 range。
- [ ] `style` 水平/垂直方向正确。
- [ ] `text-mode` none/percent/custom 文本正确。
- [ ] `animation-speed` 过渡平滑且不越界。

### 14.5 视觉检查

- [ ] 填充颜色/背景色/文本色对比清晰。
- [ ] 百分比文本不溢出控件；垂直模式填充方向/文本方向正确。

### 14.6 交互检查

- [ ] 程序化 setValue 触发 value-changed。
- [ ] 达到 min/max 后不再变化。
- [ ] 垂直方向填充方向正确。

### 14.7 事件与导出检查

- [ ] 事件页可绑定 `onValueChanged`。
- [ ] 导出 handler 读到新值。
- [ ] 保存/重开 value/range/style 保留。

### 14.8 事件绑定与值读取示例

```cpp
void onBarChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    const float value = g_ui->FromHandle(ctl).GetFloat(PropertyNames::kValue);
    printf("progress=%f\n", value);
}
```

```c
void onBarChanged(UIControlHandle ctl, void* user) {
    (void)user;
    float value = 0.0f;
    UICornerstone_GetFloat(g_inst, ctl, "value", &value);
    printf("progress=%f\n", value);
}
```

### 14.9 已知限制 / 失败排查

- ProgressBar 的 value-changed 由 setValue 触发；动画中间值不一定逐帧回调。
- range-min==range-max 时文本/填充按边界处理。
- 垂直方向需单独测试填充和文本方向。


## 15. Slider

### 15.1 用途与结构速查

Slider 通过轨道/滑块选择数值，松手/点击轨道/键盘/setValue 提交时触发 value-changed。

| 项 | 说明 |
|---|---|
| 控件类型 | `slider` |
| 主要内容 | `value`、`range`、`step`、`style`、`show-value-label`、`thumb-size`、`thumb-shape`（square/circle） |
| 事件 | `onValueChanged`（提交时） |
| 典型场景 | 音量、亮度、比例 |

### 15.2 结构图

![Slider 结构](../assets/slider-structure.svg)

### 15.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 方形滑块 | `slider_square` | `x=120, y=120, w=280, h=28`；value=60；range=0..100；step=5；thumb-size=16；thumb-shape=square |
| 圆形滑块 | `slider_circle` | `x=120, y=200, w=280, h=28`；同参数；thumb-shape=circle |
| 数值标签 | 属性行 | `show-value-label=1` |

操作：

1. 放 `slider_square` / `slider_circle`，分别设置 `thumb-shape=square/circle`，以及 range/step/style/show-value-label。
2. 事件页绑定 `onValueChanged` → `onSliderChanged`。
3. 预览拖动滑块、点击轨道、方向键、setValue。
4. 预期：拖拽中不回调；松手/提交时回调一次；值按 step 吸附。

### 15.4 属性/语义检查

- [ ] `value` clamp 到 range 且吸附 step。
- [ ] `style` 水平/垂直方向正确。
- [ ] `show-value-label` 文本格式/位置正确。
- [ ] `thumb-shape=square` 默认保持旧外观；`circle` 显示正圆，非等比缩放仍取短边正圆，命中仍按包围盒。
- [ ] 拖拽中不触发，提交时触发。

### 15.5 视觉检查

- [ ] 方形/圆形滑块的轨道/标签对齐；圆形边框不超出短边半径。
- [ ] 悬停/按下状态可区分；圆形圆环无缺口/锯齿。

### 15.6 交互检查

- [ ] 拖动跟手；松手吸附 step。
- [ ] 点击轨道跳转；方向键步进。
- [ ] setValue 程序化提交触发回调。

### 15.7 事件与导出检查

- [ ] 事件页可绑定 `onValueChanged`。
- [ ] 导出 handler 读到提交值。
- [ ] 保存/重开 value/range/step 保留。

### 15.8 事件绑定与值读取示例

```cpp
auto sl = g_ui->FindControl("slider_circle");
if (sl.IsValid()) sl.SetEnum(PropertyNames::kThumbShape, "circle");
```

```c
UIControlHandle sl = UICornerstone_FindControl(g_inst, "slider_circle");
if (sl) UICornerstone_SetEnum(g_inst, sl, "thumb-shape", "circle");
```

```cpp
void onSliderChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    const float value = g_ui->FromHandle(ctl).GetFloat(PropertyNames::kValue);
    printf("slider=%f\n", value);
}
```

```c
void onSliderChanged(UIControlHandle ctl, void* user) {
    (void)user;
    float value = 0.0f;
    UICornerstone_GetFloat(g_inst, ctl, "value", &value);
    printf("slider=%f\n", value);
}
```

### 15.9 已知限制 / 失败排查

- 拖拽过程不触发 value-changed，只有提交时触发；不要用它做实时预览。
- step 吸附可能导致 setValue 后的读回值不同于请求值。
- 垂直方向的方向键/鼠标映射单独测。
- `thumb-shape=circle` 取 thumb 短边直径保持正圆；非等比缩放不变椭圆，命中仍用 `thumbR` 包围盒。
- 默认 `square` 与旧工程像素一致；圆形绘制使用缓存三角网格，拖拽不重建。


## 16. Shape

### 16.1 用途与结构速查

Shape 绘制矩形/圆/椭圆/折线/多边形等图元，无交互事件。

| 项 | 说明 |
|---|---|
| 控件类型 | `shape` |
| 主要内容 | `shape` 枚举、`points`、`primitives[]`、fill/stroke/line-width/radius |
| 事件 | 无 |
| 典型场景 | 装饰、分隔线、图形标注 |

### 16.2 结构图

![Shape 结构](../assets/shape-structure.svg)

### 16.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 图元组合 | `shape_test` | `x=120, y=120, w=200, h=160`；`primitives=[round-rect, circle, polygon]` |
| 单一图元 | 同控件 | 不写 `primitives` 时用 `shape`；折线/多边形另设 `points` |

操作：

1. 放 `shape_test`，在 `primitives` 中放多个图元（矩形/圆/折线等）。
2. 每个图元设置自己的 rect/points/fill/stroke；坐标相对 Shape 控件。
3. 预览检查图元叠放/描边/圆角/裁剪。
4. 预期：一个 Shape 控件内同时绘制多个图元；`primitives` 非空时忽略单 `shape`。

### 16.4 属性/语义检查

- [ ] `shape` 枚举与图形一致；非法值回退。
- [ ] `points` 本地坐标；折线不自动闭合，多边形闭合。
- [ ] `primitives` 非空时覆盖单 `shape`；空时回退单图元。
- [ ] fill/stroke/line-width/radius 保存重开保留。
- [ ] rect 变化后图元按设置缩放/重绘。

### 16.5 视觉检查

- [ ] 描边不锯齿/不溢出；圆角/圆环正确。
- [ ] 填充与描边颜色对比清晰。

### 16.6 交互检查

- [ ] Shape 无点击/悬停；点击穿透到下层（按设计）。
- [ ] rect 拖动/缩放后图元跟随。

### 16.7 事件与导出检查

- [ ] 无事件可绑定。
- [ ] 导出 JSON 保留 shape/points/颜色。
- [ ] 导出预览与设计画布一致。

### 16.8 事件绑定与值读取示例

```cpp
auto sh = g_ui->FindControl("shape_test");
if (sh.IsValid()) {
    g_ui->ShapeClearPrimitives(sh);
    g_ui->ShapeAddPrimitive(sh, "round-rect", 10, 20, 140, 70);
    g_ui->ShapeAddPrimitive(sh, "circle", 30, 40, 40, 40);
    const int poly = g_ui->ShapeAddPrimitive(sh, "polygon", 0, 0, 200, 60);
    g_ui->ShapeSetPrimitivePoints(sh, poly,
        {{0.0f, 52.0f}, {100.0f, 0.0f}, {200.0f, 52.0f}});
}
```

```c
UIControlHandle sh = UICornerstone_FindControl(g_inst, "shape_test");
if (sh) {
    UICornerstone_ShapeClearPrimitives(g_inst, sh);
    UICornerstone_ShapeAddPrimitive(g_inst, sh, "round-rect", 10, 20, 140, 70);
    UICornerstone_ShapeAddPrimitive(g_inst, sh, "circle", 30, 40, 40, 40);
}
```

JSON 多图元示例：

```json
{ "type": "shape", "id": "shape_test",
  "rect": { "x": 120, "y": 120, "w": 200, "h": 160 },
  "primitives": [
    { "shape": "round-rect", "rect": [10, 20, 140, 70], "radius": 6, "fill": "#34D399" },
    { "shape": "circle", "rect": [30, 40, 40, 40], "fill": "#3B82F6" },
    { "shape": "polygon", "fill": "#EF4444",
      "points": [ {"x":0,"y":52}, {"x":100,"y":0}, {"x":200,"y":52} ] }
  ] }
```

### 16.9 已知限制 / 失败排查

- Shape 不参与命中，不能作为点击目标。
- points 是本地坐标，不是屏幕坐标。
- 折线/多边形的 points 数量不足时可能不绘制，测试时给足点数。


## 17. Panel

### 17.1 用途与结构速查

Panel 是容器：承载子控件，并决定 absolute/h-flow/v-flow/anchor/grid 布局与裁剪。

| 项 | 说明 |
|---|---|
| 控件类型 | `panel` |
| 布局 | `layout`: absolute/h-flow/v-flow/anchor/grid |
| 子控件 | 坐标相对父容器；可设 anchor/flow-weight |
| 事件 | 无（子控件事件各自绑定） |

### 17.2 结构图

![Panel 结构](../assets/panel-structure.svg)

### 17.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 容器 | `panel_test` | `x=80, y=80, w=400, h=240`；layout=`h-flow` |
| 子控件 | `panel_a`/`panel_b` | 局部 rect；`panel_b.flow-weight=1` |

操作：

1. 放 `panel_test`，选择布局模式。
2. 放子控件，设置 rect/flow-weight/anchor。
3. 预览缩放窗口/修改子控件属性，检查重排。
4. 预期：absolute 不自动排；flow 按权重；anchor 按锚点；grid 按行列。

### 17.4 属性/语义检查

- [ ] `layout` 保存/重开保留；切换布局后子控件重排。
- [ ] `clip-children` 控制超界裁剪。
- [ ] `flow-weight` 经父容器应用；anchor offset 正确。
- [ ] 子控件坐标相对父容器。

### 17.5 视觉检查

- [ ] 背景/边框/裁剪正常；子控件不溢出（或按裁剪）。
- [ ] 布局切换后无重叠/残影。

### 17.6 交互检查

- [ ] 拖动父容器/缩放窗口后布局重排。
- [ ] 子控件事件不被父容器吞掉。
- [ ] absolute 下子控件可自由定位。

### 17.7 事件与导出检查

- [ ] Panel 无自身事件；检查子控件事件与布局。
- [ ] 导出 JSON 保留 layout/子控件结构。
- [ ] 预览/导出布局一致。

### 17.8 事件绑定与值读取示例

```cpp
auto panel = g_ui->FindControl("panel_test");
if (panel.IsValid()) {
    panel.SetEnum(PropertyNames::kLayout, "h-flow");
}
```

```c
UIControlHandle panel = UICornerstone_FindControl(g_inst, "panel_test");
if (panel) UICornerstone_SetEnum(g_inst, panel, "layout", "h-flow");
```

### 17.9 已知限制 / 失败排查

- Panel 的子控件事件需要各自绑定，不会冒泡成 Panel 事件。
- 切换 layout 后子控件 rect/flow-weight 可能被重算，先保存再改。
- clip-children 与滚动容器不同：Panel 不自动提供滚动。


## 18. TabControl

### 18.1 用途与结构速查

TabControl 管理多页签与页面内容；切换页签触发 tab-changed。

| 项 | 说明 |
|---|---|
| 控件类型 | `tab-control` |
| 主要内容 | `tabs`、`currentIndex`、`position` |
| 事件 | `onTabChange`（`tab-changed`） |
| 典型场景 | 设置页、分页面板 |

### 18.2 结构图

![TabControl 结构](../assets/tab-control-structure.svg)

### 18.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 页签 | `tabs_test` | `x=120, y=120, w=420, h=260`；3 个页签 |
| 页面 | 页 1/2/3 | 每页一个 Panel + 内容 |

操作：

1. 放 `tabs_test`，在属性面板维护 tabs/页面。
2. 设置 position/currentIndex。
3. 事件页绑定 `onTabChange`（引擎事件 `tab-changed`）。
4. 预览点击/键盘切换页签，检查页面显隐。

### 18.4 属性/语义检查

- [ ] `tabs` 增删/重排后页面仍对应。
- [ ] `currentIndex` clamp 到有效范围。
- [ ] `position` 四方向布局正确。
- [ ] 保存/重开页签标题、页面内容、currentIndex 保留。

### 18.5 视觉检查

- [ ] 页签选中/悬停/内容区颜色正常；文字不截断。
- [ ] 页签过多时滚动/裁剪符合实现。

### 18.6 交互检查

- [ ] 点击/键盘切换页签；页面内容切换。
- [ ] `reorderable` 拖动排序（若启用）。
- [ ] 页面内子控件事件正常。

### 18.7 事件与导出检查

- [ ] 事件页可选择并绑定 `onTabChange`；导出 handler 读取新索引。
- [ ] 导出 handler 读取新索引。
- [ ] 保存/重开绑定保留。

### 18.8 事件绑定与值读取示例

```cpp
Control tabs = g_ui->FindControl("tabs_test");
if (tabs.IsValid()) {
    tabs.SetCallback("tab-changed", [](const Event& e) {
        if (!e.IsTabChanged()) return;
        printf("tab=%d\n", e.GetTabChangedIndex());
    });
}
```

```c
static void onTabChanged(UIControlHandle ctl, const UIEventData* e, void* user) {
    (void)user;
    printf("tab=%d\n", e ? e->data.intVal : -1);
}

UIControlHandle tabs = UICornerstone_FindControl(g_inst, "tabs_test");
if (tabs)
    UICornerstone_SetCallback(g_inst, tabs, "tab-changed", onTabChanged, NULL);
```

### 18.9 已知限制 / 失败排查

- 事件页已覆盖 TabControl 的 `onTabChange`；旧工程若绑定过 `onValueChanged` 需重新绑定。
- 删页后 currentIndex 会钳制，注意页面句柄保活语义。
- 页签内容由 TabControl 管理，不要再手工挂到 bench。


## 19. ComboBox

### 19.1 用途与结构速查

ComboBox 是下拉选择框：items + selected-index/value，选择变化触发 selection-changed。

| 项 | 说明 |
|---|---|
| 控件类型 | `combo-box` |
| 主要内容 | `items`、`selected-index`、`selected-value` |
| 事件 | `onSelectionChanged`（`selection-changed`） |
| 典型场景 | 选项选择、筛选 |

### 19.2 结构图

![ComboBox 结构](../assets/combo-box-structure.svg)

### 19.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 下拉框 | `combo_test` | `x=120, y=120, w=220, h=30`；items=`选项 A/B/C` |
| 初始选中 | 属性行 | `selected-index=0` |

操作：

1. 放 `combo_test`，在 items 行录入选项。
2. 设置 selected-index/selected-value。
3. 事件页绑定 `onSelectionChanged` → `onComboChanged`。
4. 预览展开、点击项、键盘上下/Enter、外部点击。

### 19.4 属性/语义检查

- [ ] `items` 增删/重排后 index/value 对齐。
- [ ] `selected-index=-1` 表示无选中。
- [ ] `max-visible-items` 超出时下拉滚动。
- [ ] 保存/重开 items/选中值保留。

### 19.5 视觉检查

- [ ] 闭合框文本/箭头/下拉列表对齐；长文本不溢出。
- [ ] 下拉列表不被窗口边缘裁剪（钳制）。

### 19.6 交互检查

- [ ] 点击/键盘选择；Enter 选中，Esc/外部不触发 selection-changed。
- [ ] 下拉展开时点击外部关闭。
- [ ] 禁用项不可选。

### 19.7 事件与导出检查

- [ ] 事件页可绑定 `onSelectionChanged`。
- [ ] 导出 handler 读取 index/value。
- [ ] 保存/重开绑定保留。

### 19.8 事件绑定与值读取示例

```cpp
void onComboChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto cb = g_ui->FromHandle(ctl);
    printf("index=%d value=%s\n", cb.GetInt("selected-index"),
           cb.GetString("selected-value").c_str());
}
```

```c
void onComboChanged(UIControlHandle ctl, void* user) {
    (void)user;
    int idx = -1; char val[128] = {0}; int len = 0;
    UICornerstone_GetInt(g_inst, ctl, "selected-index", &idx);
    UICornerstone_GetString(g_inst, ctl, "selected-value", val, sizeof val, &len);
    printf("index=%d value=%s\n", idx, val);
}
```

### 19.9 已知限制 / 失败排查

- Esc/外部点击取消不触发 selection-changed。
- 程序化写 selected-index 同值不触发，实际变化才触发。
- items 的 value 与 label 可能不同，业务用 value。


## 20. ListView

### 20.1 用途与结构速查

ListView 有两种模式：`multi`（Report 多列表格，列头/排序/网格线）与 `single`（ListBox 单列列表）；支持选择、点击和单元格编辑。

| 项 | 说明 |
|---|---|
| 控件类型 | `list-view` |
| 主要内容 | `mode`（multi/single）、`columns`、`rows`、`selected-index`、`multi-select` |
| 事件 | `onSelectionChanged` / `onItemClick` / `onColumnSort` / 单元格编辑 |
| 典型场景 | 数据表、资源列表 |

### 20.2 结构图

![ListView 结构](../assets/list-view-structure.svg)

### 20.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 多列列表 | `list_multi` | `x=120, y=120, w=420, h=220`；`mode=multi`；3 列 3 行 |
| 单列列表 | `list_single` | `x=120, y=360, w=420, h=220`；`mode=single`；单列 3 行 |
| 选择 | 属性行 | `multi-select=1`；selected-index=0 |

操作：

1. 放 `list_multi` 和 `list_single`，分别设 `mode=multi` / `single`。
2. 在 columns/rows 行录入列和行；single 只用第一列。
3. 设置 multi-select/selected-index/行高。
4. 事件页绑定 selection-changed/item-click/column-sort/编辑事件。
5. 预览点击行/列头/单元格编辑，检查两种模式的差异。

### 20.4 属性/语义检查

- [ ] `mode` 切换后列头/网格线/列数行为正确：multi 显示多列与列头，single 单列无列头。
- [ ] columns/rows 增删后单元格对齐；single 只用第一列。
- [ ] selected-index 与点击行一致；多选集合正确。
- [ ] 列宽/行高/网格线设置生效。
- [ ] 保存/重开 columns/rows/选中保留。

### 20.5 视觉检查

- [ ] multi 列头/行/单元格文字不溢出；single 单列铺满宽度。
- [ ] 选中/悬停高亮正常；两种模式视觉可区分。
- [ ] 滚动条出现时列头不滚动（按实现）。

### 20.6 交互检查

- [ ] 点击行选中；Ctrl 多选；键盘上下/PageUp/Down。
- [ ] 点击列头排序（可排序列）；方向切换。
- [ ] 单元格编辑 begin/commit/cancel 事件。

### 20.7 事件与导出检查

- [ ] 事件页可绑定各事件；导出 handler 能读取 selected-index/单元格。
- [ ] `event_list.json` 含事件；保存/重开绑定保留。

### 20.8 事件绑定与值读取示例

```cpp
void onListChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto list = g_ui->FromHandle(ctl);
    printf("mode=%s selected=%d\n",
           list.GetEnum(PropertyNames::kMode).c_str(),
           list.GetInt(PropertyNames::kSelectedIndex));
}
```

```c
void onListChanged(UIControlHandle ctl, void* user) {
    (void)user;
    int idx = -1;
    char mode[16] = {0};
    UICornerstone_GetInt(g_inst, ctl, "selected-index", &idx);
    UICornerstone_GetEnum(g_inst, ctl, "mode", mode, sizeof mode);
    printf("mode=%s selected=%d\n", mode, idx);
}
```

### 20.9 已知限制 / 失败排查

- ListView 的 selection-changed 与 item-click 是不同事件；点击已选中行可能只触发 item-click。
- 多选时 selected-index 只代表当前行，完整集合需业务记录。
- 单元格编辑事件在编辑提交/取消时成对出现，注意不要重复写数据。
- `single` 模式只有第一列可用；切换到 single 后不要再用多列索引/列头事件。


## 21. TreeView

### 21.1 用途与结构速查

TreeView 显示树结构：节点展开/折叠、选中，事件携带节点 id。

| 项 | 说明 |
|---|---|
| 控件类型 | `tree-view` |
| 主要内容 | `items`（树）、`default-expand`、`selected-id` |
| 事件 | `onSelect` / `onExpand` / `onCollapse` |
| 典型场景 | 目录、层级数据 |

### 21.2 结构图

![TreeView 结构](../assets/tree-view-structure.svg)

### 21.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 树 | `tree_test` | `x=120, y=120, w=260, h=240`；根节点 + 2 子节点 |
| 默认展开 | 属性行 | `default-expand=1` |

操作：

1. 放 `tree_test`，在 items 行录入树结构（`>` 表示层级）。
2. 设置 default-expand/字体。
3. 事件页绑定 onSelect/onExpand/onCollapse。
4. 预览点击节点、展开/折叠、键盘导航。

### 21.4 属性/语义检查

- [ ] items 增删/重排后节点 id 稳定。
- [ ] selected-id 与点击节点一致。
- [ ] default-expand 生效；expand-all/collapse-all 命令正常。
- [ ] 保存/重开树结构/展开状态/选中保留。

### 21.5 视觉检查

- [ ] 缩进/展开箭头/选中高亮正常；长节点文本裁剪或滚动。
- [ ] 滚动条与树内容同步。

### 21.6 交互检查

- [ ] 点击节点选中；点击箭头展开/折叠。
- [ ] 键盘上下/左右/Enter 行为符合实现。
- [ ] 节点前置控件（图标/复选框）可交互。

### 21.7 事件与导出检查

- [ ] 事件页可绑定三个事件；导出 handler 读取 selected-id/nodeId。
- [ ] 保存/重开绑定保留。

### 21.8 事件绑定与值读取示例

```cpp
void onTreeSelect(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    printf("selected-id=%s\n",
           g_ui->FromHandle(ctl).GetString("selected-id").c_str());
}
```

```c
void onTreeSelect(UIControlHandle ctl, void* user) {
    (void)user;
    char id[128] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "selected-id", id, sizeof id, &len);
    printf("selected-id=%s\n", id);
}
```

### 21.9 已知限制 / 失败排查

- 节点 id 必须唯一；重复 id 会导致选中/展开定位不确定。
- 树 items 文本的 `>` 层级格式与菜单不同，按属性面板提示录入。
- 节点前置控件为借用语义，生命周期由宿主保证。


## 22. NumericUpDown

### 22.1 用途与结构速查

NumericUpDown 是数值输入 + 步进按钮：范围、步长、小数位、只读。

| 项 | 说明 |
|---|---|
| 控件类型 | `numeric-up-down` |
| 主要内容 | `value`、`range`、`step`、`decimals`、`read-only` |
| 事件 | `onValueChanged`（提交时） |
| 典型场景 | 数值参数、坐标/尺寸 |

### 22.2 结构图

![NumericUpDown 结构](../assets/numeric-up-down-structure.svg)

### 22.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 数字框 | `num_test` | `x=120, y=120, w=120, h=30`；value=42；range=0..100；step=1 |
| 小数位 | 属性行 | `decimals=0` |

操作：

1. 放 `num_test`，设置 range/step/decimals/page-step。
2. 事件页绑定 `onValueChanged` → `onNumChanged`。
3. 预览点击上下按钮、长按、输入后 Enter/失焦、PageUp/Down。
4. 预期：值 clamp/吸附 step；提交时回调。

### 22.4 属性/语义检查

- [ ] value clamp/step 吸附/decimals 显示正确。
- [ ] read-only 禁止输入，但按钮仍可用（按实现）。
- [ ] page-step 键盘 PageUp/Down 生效。
- [ ] 保存/重开 value/range/step 保留。

### 22.5 视觉检查

- [ ] 文本/上下按钮对齐；上下箭头三角形可见；数值不截断。
- [ ] 禁用/只读状态可区分；箭头 hover/pressed 可辨。

### 22.6 交互检查

- [ ] 点击/长按步进；键盘上下/PageUp/Down；输入提交。
- [ ] min==max 时步进不触发。
- [ ] 非法输入回退最后有效值。

### 22.7 事件与导出检查

- [ ] 事件页可绑定 `onValueChanged`。
- [ ] 导出 handler 读到 double 值。
- [ ] 保存/重开绑定保留。

### 22.8 事件绑定与值读取示例

```cpp
void onNumChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    printf("value=%f\n", g_ui->FromHandle(ctl).GetFloat(PropertyNames::kValue));
}
```

```c
void onNumChanged(UIControlHandle ctl, void* user) {
    (void)user;
    float value = 0.0f;
    UICornerstone_GetFloat(g_inst, ctl, "value", &value);
    printf("value=%f\n", value);
}
```

### 22.9 已知限制 / 失败排查

- 事件负载可能是 double；C++ Binding `GetFloat` 会丢精度，必要时用 `GetDouble`/Event 的 double 通道。
- 输入非法文本时按最后有效值处理，测试要覆盖空串/字母/超范围。
- read-only 只禁输入，按钮是否可用按引擎实现验证。


## 23. ColorPicker

### 23.1 用途与结构速查

ColorPicker 有两种形态：收起态（色块 + Hex）与展开态（5×4 预设色 + 预览/Hex + R/G/B/A 滑块 + 确定/取消）；提交时触发 color-changed。

| 项 | 说明 |
|---|---|
| 控件类型 | `color-picker` |
| 主要内容 | `color`、`presets`、`preset-cols/rows`、`popup-bg`、`closed-swatch-size`、收起/展开形态 |
| 事件 | `onColorChanged`（提交时） |
| 典型场景 | 主题色、填充色 |

### 23.2 结构图

![ColorPicker 结构](../assets/color-picker-structure.svg)

### 23.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 取色器（收起） | `color_test` | `x=120, y=120, w=160, h=32`；color=`#3F8F5AFF` |
| 展开态 | 点击控件 | 5×4 预设色 + 预览/Hex + R/G/B/A 滑块 + 确定/取消 |

操作：

1. 放 `color_test`，设置初始 color 和预设色。
2. 事件页绑定 `onColorChanged` → `onColorChanged`。
3. 预览收起态点击打开弹窗：点预设色、拖 R/G/B/A、输入 Hex，点确定/Enter，再试取消/Esc/外部。
4. 预期：仅提交触发；取消不触发；色块/hex 同步。

### 23.4 属性/语义检查

- [ ] `color` 支持 `#RRGGBB`/`#RRGGBBAA`。
- [ ] 预设色网格 `preset-cols/preset-rows`（默认 5×4）正常；选中色有标记。
- [ ] `popup-bg`、`closed-swatch-size`、`closed-text` 生效。
- [ ] closed-text/字号可读。
- [ ] 保存/重开颜色/预设保留。

### 23.5 视觉检查

- [ ] 收起态色块 + Hex 对齐；展开态预设网格/预览/Hex/R/G/B/A 滑块/按钮不越界。
- [ ] 透明色预览正确（棋盘格/背景）；收起/展开切换无残影。
- [ ] 展开态是预设色 + RGBA 滑块，不是 HSV 色轮/饱和度方块。

### 23.6 交互检查

- [ ] 打开/关闭弹窗；点预设、拖 R/G/B/A、输入 Hex、确定/取消。
- [ ] 滑块拖动时预览色实时变化；取消后恢复已提交色。
- [ ] Esc/外部点击取消不触发 color-changed。
- [ ] 键盘 Enter 提交。

### 23.7 事件与导出检查

- [ ] 事件页可绑定 `onColorChanged`。
- [ ] 导出 handler 读取 UIColor/hex。
- [ ] 保存/重开绑定保留。

### 23.8 事件绑定与值读取示例

```cpp
void onColorChanged(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto cp = g_ui->FromHandle(ctl);
    printf("color=%s\n", cp.GetString(PropertyNames::kColor).c_str());
}
```

```c
void onColorChanged(UIControlHandle ctl, void* user) {
    (void)user;
    char color[32] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "color", color, sizeof color, &len);
    printf("color=%s\n", color);
}
```

### 23.9 已知限制 / 失败排查

- ColorPicker 只在提交时触发；取消/Esc/外部点击不触发。
- 展开态由预设色 + R/G/B/A 滑块 + Hex 组成，没有 HSV 色轮/饱和度方块；不要按 HSB 取色器测试。
- Binding Event 的 color 访问器与 C ABI 回调路径要分别验证。
- 表达式模式（P0-110）与普通取色是两条路径，测试时区分。


## 24. MenuBar

### 24.1 用途与结构速查

MenuBar 是顶部菜单栏：menus/items，点击菜单项触发 onClick；事件页用菜单树定位条目。

| 项 | 说明 |
|---|---|
| 控件类型 | `menu-bar` |
| 主要内容 | `menus`/`items`、字体、bar-height |
| 事件 | 菜单项 `onClick`（`items[].events.onClick`） |
| 典型场景 | 主菜单、工具菜单 |

### 24.2 结构图

![MenuBar 结构](../assets/menu-bar-structure.svg)

### 24.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 菜单栏 | `menu_test` | `x=0, y=0, w=600, h=28`；菜单=`文件/编辑/帮助` |
| 菜单项 | items 行 | `新建@Ctrl+N`、`打开@Ctrl+O`、`--`、`退出` |

操作：

1. 放 `menu_test`，在 menus 行录入菜单和条目。
2. 事件页菜单树选中条目，绑定 `onClick` 到 handler。
3. 预览点击菜单项；检查快捷键/分隔线/子菜单。
4. 预期：点击条目触发对应 handler，菜单关闭。

### 24.4 属性/语义检查

- [ ] menus/items 增删/重排后事件路径正确。
- [ ] `font-size`/`bar-height`/`manual-position` 生效。
- [ ] 保存/重开菜单结构/事件保留。
- [ ] 顶层菜单挂 v-flow 时自动手动定位（按实现）。

### 24.5 视觉检查

- [ ] 菜单栏文字对齐；下拉不越界；分隔线正常。
- [ ] 快捷键列对齐；菜单项悬停高亮。

### 24.6 交互检查

- [ ] 点击顶级菜单展开；点击条目触发并关闭。
- [ ] Esc/外部点击关闭。
- [ ] 子菜单展开/收起正常。

### 24.7 事件与导出检查

- [ ] 事件页菜单树显示路径；`event_list.json` 含 `menuPath`。
- [ ] 导出 handler 能读取菜单项 caption/id。
- [ ] 保存/重开绑定保留。

### 24.8 事件绑定与值读取示例

```cpp
void onMenuNew_Click(UIControlHandle ctl, void* user) {
    (void)user;
    if (!ctl) return;
    auto item = g_ui->FromHandle(ctl);
    printf("menu=%s\n", item.GetString(PropertyNames::kCaption).c_str());
}
```

```c
void onMenuNew_Click(UIControlHandle ctl, void* user) {
    (void)user;
    char cap[128] = {0}; int len = 0;
    UICornerstone_GetString(g_inst, ctl, "caption", cap, sizeof cap, &len);
    printf("menu=%s\n", cap);
}
```

### 24.9 已知限制 / 失败排查

- 菜单项事件绑定在条目上，不是 MenuBar 本体；事件页菜单树要选对条目。
- 快捷键文本只用于显示，不自动注册系统快捷键。
- 菜单栏挂入布局容器时会自动 manual-position，避免全宽布局覆盖。


## 25. StatusBar

### 25.1 用途与结构速查

StatusBar 是底部分段状态栏：items 段可显示文本/图标/菜单，点击无 menu 段触发 status-item-click。

| 项 | 说明 |
|---|---|
| 控件类型 | `status-bar` |
| 主要内容 | `items` 分段、align、字体、颜色 |
| 事件 | `status-item-click` / 段菜单 |
| 典型场景 | 状态提示、坐标、缩放比例 |

### 25.2 结构图

![StatusBar 结构](../assets/status-bar-structure.svg)

### 25.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 状态栏 | `status_test` | `x=0, y=760, w=1280, h=28`；3 段 |
| 分段 | items 行 | `就绪`、`位置 0,0`、`100%` |

操作：

1. 放 `status_test`，在 items 行录入段（左/右对齐）。
2. 为无 menu 段绑定点击动作（事件树/items 事件）。
3. 预览点击各段，检查段索引/菜单。
4. 预期：点击段触发；有 menu 的段弹菜单而不是 status-item-click。

### 25.4 属性/语义检查

- [ ] items 增删/重排后段索引正确。
- [ ] align 左右布局；字体/颜色/图标生效。
- [ ] 保存/重开段/事件保留。
- [ ] 状态栏高度/字体不遮挡内容。

### 25.5 视觉检查

- [ ] 段文本不截断；分隔/背景/悬停正常。
- [ ] 右侧段靠右对齐，窗口缩放后保持。

### 25.6 交互检查

- [ ] 点击无 menu 段触发 status-item-click。
- [ ] 点击有 menu 段弹菜单。
- [ ] 窗口缩放后段布局正确。

### 25.7 事件与导出检查

- [ ] 事件页/items 事件可绑定；导出 handler 读取段索引。
- [ ] 保存/重开绑定保留。
- [ ] `event_list.json` 含段事件路径。

### 25.8 事件绑定与值读取示例

```cpp
Control bar = g_ui->FindControl("status_test");
if (bar.IsValid()) {
    bar.SetCallback("status-item-click", [](const Event& e) {
        if (!e.IsStatusItemClick()) return;
        printf("status index=%d\n", e.GetStatusItemIndex());
    });
}
```

```c
static void onStatusItemClick(UIControlHandle ctl, const UIEventData* event, void* user) {
    (void)ctl; (void)user;
    printf("status index=%d\n", event ? event->data.intVal : -1);
}

UIControlHandle bar = UICornerstone_FindControl(g_inst, "status_test");
if (bar)
    UICornerstone_SetCallback(g_inst, bar, "status-item-click",
                              onStatusItemClick, NULL);
```

### 25.9 已知限制 / 失败排查

- StatusBar 段事件走 items[].events.onClick 或 status-item-click；不是控件级 onClick。
- 有 menu 的段优先弹菜单，不会再触发 status-item-click。
- 段索引会随 items 增删/重排变化，业务不要硬编码。


## 26. Animation

### 26.1 用途与结构速查

Animation（LuotiAni）播放 JSONC 关键帧动画；资源由 JSONC 描述 + 图层图片组成，支持播放/循环/跳帧和结束事件。

| 项 | 说明 |
|---|---|
| 控件类型 | `animation`（LuotiAni） |
| 资源 | `animation` JSONC 路径；`layers[].src` 图片 |
| 播放 | `playing` / `loop` / `frame` |
| 事件 | `animation-ended`（非循环结束） |

### 26.2 结构图

![Animation 结构](../assets/animation-structure.svg)

### 26.3 新建示例

| 控件 | id | rect / 内容 / 关键属性 |
|---|---|---|
| 动画 | `ani_test` | `x=120, y=120, w=200, h=200`；`animation=animations/breath/breath.jsonc` |
| 播放控制 | 属性行 | `playing=1`、`loop=1` |

资源目录示例：

```text
resourceRoot/
  animations/breath/breath.jsonc
  images/glow.png
```

操作：

1. 把 JSONC 放到 `resourceRoot` 下的 `animations/<name>/`，图层图片放 `images/`（`src` 相对 resourceRoot）。
2. 放 `ani_test`，设置 `animation=animations/breath/breath.jsonc`。
3. 设置 playing/loop；预览播放、暂停、跳帧、循环结束。
4. 预期：播放流畅；非循环结束触发 animation-ended；资源缺失有日志。

> JSONC 与图层图片都相对 `resourceRoot`；`src` 也支持 `provider:资源 ID`（内存加载）。

### 26.4 属性/语义检查

- [ ] JSONC 的 `overview.view/frameRate/totalFrames/loop` 合法。
- [ ] `layers[].src` 相对 resourceRoot 或 `provider:ID`。
- [ ] `playing`/`loop`/`frame` 读写符合语义。
- [ ] 多实例共享烘焙帧数据（内存不重复）。

### 26.5 视觉检查

- [ ] 帧内容/透明背景/缩放正确；无闪烁。
- [ ] 不同 rect 下按 scale-type 拉伸/适应（按实现）。

### 26.6 交互检查

- [ ] 播放/暂停/重播；跳帧；循环/非循环。
- [ ] AnimationEnded 只在非循环结束触发一次。
- [ ] 切后台/窗口缩放后播放状态正确。

### 26.7 事件与导出检查

- [x] 事件页可选择 `onAnimationEnded`；预览非循环结束触发一次。
- [x] 导出 `events.onAnimationEnded`：引擎 CR20261209001 已交付，LayoutParser 已绑定；导出布局/handler 复验通过。
- [ ] 导出 handler 读取动画 id（intVal）。
- [ ] 保存/重开 animation/playing/loop 保留。

### 26.8 事件绑定与值读取示例

```cpp
Control ani = g_ui->FindControl("ani_test");
if (ani.IsValid()) {
    ani.SetString(PropertyNames::kAnimation, "animations/breath/breath.jsonc");
    ani.SetBool(PropertyNames::kPlaying, true);
    ani.SetBool(PropertyNames::kLoop, true);
    ani.SetCallback("animation-ended", [](const Event& e) {
        if (!e.IsAnimationEnded()) return;
        printf("animation id=%d\n", e.GetAnimationEndedId());
    });
}
```

```c
static void onAnimationEnded(UIControlHandle ctl, const UIEventData* e, void* user) {
    (void)ctl; (void)user;
    printf("animation id=%d\n", e ? e->data.intVal : -1);
}

UIControlHandle ani = UICornerstone_FindControl(g_inst, "ani_test");
if (ani) {
    UICornerstone_SetBool(g_inst, ani, "playing", 1);
    UICornerstone_SetBool(g_inst, ani, "loop", 1);
    UICornerstone_SetCallback(g_inst, ani, "animation-ended",
                              onAnimationEnded, NULL);
}
```

动画 JSONC 资源示例：

```json
{
  "overview": { "version": "1.0", "name": "breath",
    "view": { "width": 200, "height": 200 },
    "frameRate": 60, "totalFrames": 40, "loop": true },
  "layers": [
    { "name": "glow", "type": "image", "src": "images/glow.png",
      "keyFrames": [
        { "frame": 0,  "operation": [ { "type": "scale", "sx": 0.8, "sy": 0.8 } ] },
        { "frame": 20, "operation": [ { "type": "scale", "sx": 1.2, "sy": 1.2, "easing": "ease-in-out" } ] },
        { "frame": 40, "operation": [ { "type": "scale", "sx": 0.8, "sy": 0.8 } ] }
      ] }
  ]
}
```

### 26.9 已知限制 / 失败排查

- `layer.type` 仅 image 完整支持；shape/text 解析但烘焙跳过。
- 第 0 帧关键帧必须存在；frameRate 不能为 0。
- 非循环结束会复位到帧 0 并触发 animation-ended；循环播放不触发。
- 资源路径相对 resourceRoot，不是 JSONC 文件目录；provider 模式需按原串注册图片。


## 27. 组件实例与嵌套组件部件（ComponentPart v4）

> 状态：引擎 v4 已交付（DLL `e8253f07…`）；CR20261214001~14004 已交付并闭环（DLL `02bbae36…` 起：C19 114/114、box-shadow 14/14、根/Panel part + 注册表）；**CR20261215001 / CR20261215002 已交付并完成设计器联调复验（DLL `91d4347f…`、validator `7bd718b2…`、schema `01c47919…`、part-types `822f875a…`、part-types schema `3123d6ef…`）**：叶 part 扩展 11 类直接子控件（§27.10）+ Button 叶 part `alignment`；**CR20261215003 已交付并完成设计器联调复验（DLL `f26e30fc…`、validator `9904bc1b…`，schema/part-types 未变）**：EditBox/TextArea/ComboBox/NumericUpDown 与 `edit-box`/`text-area`/`combo-box` 叶 part 的 placeholder 跟随 `colors.text`（默认正文色 `#DBDBDBFF` 回落 `#808080FF`，显式色保留 RGB 且 alpha×55%，TextArea 支持多行）。设计器 auto=2 **857/0**、auto=3 `preview new part types OK` + REPORT-OK、导出 fixture/main strict PASS；**CR20261216001 已交付并完成设计器联调复验（DLL `8ce5fb54…`、validator `d149b217…`）**：组件实例按模板根 D/实例外框 R 整体缩放、模板根 t 与嵌套相乘、设计器幽灵 D+`SetScale(t×s_d)` 原地更新、角手柄默认锁比/Shift 自由/边单轴（§27.12）；auto=2 **885/0**、auto=3 3 项缩放 OK + REPORT-OK、strict PASS；N8 运行期重放由 CR20261213002/design/18 v1.2 独立实现（C17~C28 72/72；N8c 由 CR20261214001 闭环）。本节先按 27.2 的设计器手工步骤操作，再按 27.3~27.7、27.10~27.12 验收；N8 不作为 v4 失败项。
>
> 适用：组件实例、嵌套组件实例、`parts` 覆盖。核心约束：**每一层只覆盖自己的直接子控件，通过组件公开的 parts 递归组合**；不做任意跨层路径，不穿透未声明的内部控件。组件目标 part 只允许 `{ id, schema }` + 实例值 `{ parts }`，不走 leaf `EmbeddedConfig`。

### 27.1 用途与结构速查

| 项 | 说明 |
|---|---|
| 叶子组件 A | 含两个 Button 直接子控件 `btn1`、`btn2`；在 A.parts 中公开 |
| 组合组件 B | 含两个 A 实例直接子控件 `inst_A_1`、`inst_A_2`；在 B.parts 中公开 |
| B 实例 | 通过 `parts.<A实例part>.parts.<按钮part>` 覆盖内部按钮 |
| 身份 | 路径由各级 part 名组成，例如 `inst_A_1 / btn1`；不使用类型、序号或 caption 识别 |
| 覆盖粒度 | 叶子 part 的 `include/exclude` 允许字段；颜色/字体/边框等按目标 schema |
| 隔离 | 两个 B 实例的嵌套 parts 各自独立；A 的两个实例也各自独立 |

结构示意：

```text
B
├─ inst_A_1 (A)
│  ├─ btn1 (button)
│  └─ btn2 (button)
└─ inst_A_2 (A)
   ├─ btn1 (button)
   └─ btn2 (button)
```

实例覆盖路径：

```text
b_1 / inst_A_1 / btn1
b_1 / inst_A_1 / btn2
b_1 / inst_A_2 / btn1
b_1 / inst_A_2 / btn2
```

### 27.2 设计器手工操作步骤（先做这一节）

以下步骤用设计器 UI 完成 A/B 组件定义、parts 声明、B 实例覆盖和保存/预览/导出。组件定义使用“非破坏式创建”：创建组件后原画布控件保留，需另从工具箱放置组件实例。

#### 27.2.1 准备 A 模板

1. 新建工程，画布尺寸建议 `1280×800`。
2. 从工具箱拖一个 Panel 到画布，作为 A 的模板根；再拖两个 Button 到 Panel 内。
   > **模板根 / Panel part（CR20261214003/14004 首版）**：支持模板根 Panel（`parts.id="$root"`）和直接子 Panel；允许字段仅 `colors` / `border-visible` / `box-shadow`。组件部件对话框目标列表包含“模板根（$root）”和 Panel 直接子控件。`$root` 仅在 parts 描述符 id 中特殊；部件名与组件模板直接子控件 id 不得使用 `$root`，普通画布控件/实例 id 仍兼容。Dialog/Popup/WinFrame 根暂不支持；非容器根自动包一层透明 Panel，根 part 指向包装 Panel。11 类新叶 part 类型（`check-box`/`edit-box`/`image`/`animation`/`shape`/`slider`/`numeric-up-down`/`combo-box`/`text-area`/`progress-bar`/`color-picker`）已由 CR20261215001 开放，Button 叶 part 也开放 `alignment`；字段/组态/手工步骤见 §27.10。
3. 选中 Button，在属性面板“行为/常规”区把“控件 id”分别改为 `btn1`、`btn2`；caption 可设为“按钮1/按钮2”。
4. 选中 Panel，菜单选择 `编辑 → 由选中控件创建组件…`，输入组件名 `A`，确认。工具箱“组件”分组出现 A；画布原 Panel 保留，可稍后删除。
5. 从工具箱“组件”分组拖一个 A 实例到画布，选中它，选择 `编辑 → 编辑组件…`（或控件树右键“编辑组件…”）。
6. 组件编辑条出现“组件编辑： A”。点击 **组件部件…**：
   - 目标子控件选 `btn1 [button]`；
   - 部件名称填 `btn1`；
   - 允许字段勾选 `caption`、`colors`、`font`、`font-size`、`border-visible`；需要阴影时再勾选 `shadow`（文本阴影）、`box-shadow`（外阴影/三态）；Button 可勾选 `alignment`；Label 可勾选 `text-shadow-blur`（旧工程首次打开会自动补齐这些 include 及默认 propertyMap：alignment→align、shadow.blur→text-shadow-blur；新部件默认全选；新叶 part 字段表见 §27.10.2 与 `schema/part-types.json` v2）；
   - 点击 **保存部件**。
   - 再选 `btn2 [button]`，部件名 `btn2`，同样勾选并保存。
7. 点击对话框 **完成**，再点组件编辑条 **返回画布**。
8. 删除刚才用于进入编辑的 A 实例和原始 Panel（按 Delete 删除画布控件；不要执行“删除组件”菜单命令，后者会删除组件定义）。画布留空用于下一步。

#### 27.2.2 准备 B 模板

1. 从工具箱拖一个 Panel 到画布，作为 B 的模板根。
2. 从“组件”分组拖两个 A 实例到该 Panel 内；分别选中，在属性面板把控件 id 改为 `inst_A_1`、`inst_A_2`。
3. 选中 Panel，`编辑 → 由选中控件创建组件…`，组件名 `B`。
4. 从工具箱拖一个 B 实例，选中，`编辑 → 编辑组件…`。
5. 点击 **组件部件…**，只声明组件目标（字段勾选区会禁用）：
   - `inst_A_1 [A]` → 部件名称 `inst_A_1` → **保存部件**；
   - `inst_A_2 [A]` → 部件名称 `inst_A_2` → **保存部件**；
   - **完成** → **返回画布**。
6. 可选：需要 B 模板默认覆盖时，在 B 组件编辑中选中 A 实例，展开属性面板“组件部件 → inst_A_1 → btn1”，直接改颜色/caption；这些值成为 B 模板默认值。没有设置时由 B 实例覆盖。
7. 删除原始 B Panel/实例（按 Delete 删除画布控件；不要执行“删除组件”菜单命令），只保留 B 定义。

#### 27.2.3 放置并覆盖 B 实例

1. 从工具箱“组件”分组拖两个 B 实例到画布；选中并分别把 id 改为 `b_1`、`b_2`。
2. 选中 `b_1`，属性面板出现“组件部件”根节点；`inst_A_1`、`inst_A_2` 目标组默认收起。
3. 展开 `inst_A_1`，此时 `btn1`、`btn2` 叶子默认收起；再展开 `btn1`，才显示字段分组（常规/背景色/边框色/字体及阴影/轮廓阴影，均默认收起）。再展开 `背景色`，才显示 Button 的颜色四态行。
4. 展开 `背景色` 分组，在 `colors.background.normal` 颜色槽写入 `#FF0000FF`；同理设置：
   - `inst_A_1/btn2` → `#0000FFFF`
   - `inst_A_2/btn1` → `#00FF00FF`
   - `inst_A_2/btn2` → `#FFFF00FF`
5. 选中 `b_2`，按 27.3 的八色表设置另一组值；确认两个 B 实例互不影响。
6. 在画布上确认幽灵立即更新，不需要重新进入组件编辑；展开/收起分组不丢值。
7. 保存 `.csd` → 关闭 → 重开；重复选中两个 B 实例，确认四组嵌套值仍在。
8. 可选 C→B→A 深度路径：新建 Panel，拖入一个 B 实例并把 id 改为 `inst_B`，选中 Panel 创建组件 `C`；放置一个 C 实例并进入 C 编辑，声明组件部件 `inst_B`；返回画布后选中 C 实例，展开 `组件部件 → inst_B → inst_A_1 → btn2`，修改颜色。确认只影响该深层按钮，C 内其他 B/A 实例不变。
9. 打开预览，确认八个按钮颜色/外观；导出 JSON/`validate_layout --strict`；导出 C/C++ 工程并运行确认。

#### 27.2.4 多选与组件目标

- 多选两个 B 实例：相同 part 路径显示只读提示，避免批量误写；单选时才可编辑。
- 组件目标 `inst_A_1/inst_A_2` 只保存 `{id,schema}`；不允许在 B 的 part 声明里给组件目标勾选 `include`，也不允许在实例值里写 `caption/colors` 等 leaf 字段；必须继续展开到 `parts.btn1` 等叶子。
- 如果“组件部件”分组为空：先确认 A/B 的 `parts` 已声明、直接子控件 id 正确、当前选中的是组件实例而不是模板控件。

#### 27.2.5 运行期重放不是纯 UI 操作

外层/内层组件根 `recreate`、父容器/target `detach→reattach`、同 id replacement 没有对应的设计器菜单动作，不能只靠手工拖控件完成。使用：

- 引擎 `test_cr_nested_component_parts` 的 C17/C18/C20~C28；
- 或设计器 `Temp/cr13002_visual` 临时视觉探针（12 张截图；本次本地验收用，未入库）；
- 普通手工验收只覆盖首次加载、设计器编辑、保存重开、预览、导出。

N8c（replacement Button）由 `CR20261214001` 独立跟踪，不能用 NestedStore 层补丁代替。

#### 27.2.6 新建示例（JSON 参考）

组件 A 定义：

```json
"A": {
  "template": {
    "children": [
      { "type": "button", "id": "btn1", "caption": "按钮1" },
      { "type": "button", "id": "btn2", "caption": "按钮2" }
    ]
  },
  "parts": {
    "btn1": { "id": "btn1", "schema": "button",
      "include": ["caption", "colors", "font", "font-size", "border-visible"] },
    "btn2": { "id": "btn2", "schema": "button",
      "include": ["caption", "colors", "font", "font-size", "border-visible"] }
  }
}
```

组件 B 定义：

```json
"B": {
  "template": {
    "children": [
      { "type": "A", "id": "inst_A_1" },
      { "type": "A", "id": "inst_A_2" }
    ]
  },
  "parts": {
    "inst_A_1": { "id": "inst_A_1", "schema": "A" },
    "inst_A_2": { "id": "inst_A_2", "schema": "A" }
  }
}
```

画布放置两个 B 实例：

| 实例 | 目标 | inst_A_1/btn1 | inst_A_1/btn2 | inst_A_2/btn1 | inst_A_2/btn2 |
|---|---|---|---|---|---|
| `b_1` | 第一实例 | 红 `#FF0000FF` | 蓝 `#0000FFFF` | 绿 `#00FF00FF` | 黄 `#FFFF00FF` |
| `b_2` | 第二实例 | 黑 `#000000FF` | 白 `#FFFFFFFF` | 灰 `#808080FF` | 深灰 `#404040FF` |

期望 B 实例 JSON 结构：

```json
{
  "type": "B",
  "id": "b_1",
  "parts": {
    "inst_A_1": {
      "parts": {
        "btn1": { "colors": { "background": { "normal": "#FF0000FF" } } },
        "btn2": { "colors": { "background": { "normal": "#0000FFFF" } } }
      }
    },
    "inst_A_2": {
      "parts": {
        "btn1": { "colors": { "background": { "normal": "#00FF00FF" } } },
        "btn2": { "colors": { "background": { "normal": "#FFFF00FF" } } }
      }
    }
  }
}
```

### 27.3 属性/语义检查

- [ ] 选中 `b_1`，属性面板出现“组件部件”分组：`inst_A_1`、`inst_A_2`。
- [ ] 展开后分别出现 `btn1`、`btn2` 叶子组；组标题包含 `part 路径 · 子控件 id · schema`，两个同类型按钮不混淆。
- [ ] 选择 `inst_A_1 / btn1`，下方出现字段分组（常规/背景色/边框色/字体及阴影/轮廓阴影），分组默认收起，展开后才生成对应行。
- [ ] 组件实例的“控件 id”行标签与输入框在同一树行；组件声明 props 的标签与编辑器也在同一树行。
- [ ] 勾选 `shadow`/`box-shadow` 的部件显示文本阴影/外阴影字段（含 hover/pressed/disabled）；Label 勾选 `text-shadow-blur` 后显示模糊半径行。
- [ ] 颜色行写入 `extended["parts"]["inst_A_1"]["parts"]["btn1"]["colors"]`，不是写 B 宿主或 A 实例根的同名颜色。
- [ ] 每个颜色组按 schema 显示 `normal/hover/pressed/disabled` 四态；未设置的态显示 normal 回退值，已有模板态按模板值显示。
- [ ] 组件实例属性面板为 TreeView：组件部件为根组，组件目标/叶子为子节点，展开/收起与普通控件一致；不再是无层级的平铺行。
- [ ] 模板根 Panel/背景 Panel 可作为 part（`$root`/直接子 Panel）；首版字段仅 `colors`、`border-visible`、`box-shadow`；Dialog/Popup/WinFrame 根暂不支持。
- [ ] 部件对话框字段勾选由 `schema/part-types.json` v2 驱动；Panel 只显示三项允许字段，Label/Button 显示各自字段，11 类新叶 part 显示各自字段（数量见 §27.10.2，如 Slider 25、CheckBox 17、EditBox 10）；未选目标或该类型不适用字段隐藏；组件目标仅 id/schema。
- [ ] 部件顺序与目标组件模板的直接子控件顺序一致；先出现的直接子控件对应部件排在前面。
- [ ] B 模板中 A 实例的默认 `parts` 与 B 实例覆盖深合并：模板设置 btn1 红色，实例只改 btn1 caption，最终颜色仍红、caption 为实例值。
- [ ] 模板默认 parts 中的 `{{B prop}}` 正常替换；B 实例 parts 中的 `{{...}}` 按字面量处理，不二次替换。
- [ ] 组件目标 part 只显示 `id`/`schema` 声明；不出现 include/exclude/propertyMap 编辑；实例值只允许 `parts`，leaf 字段被拒绝。
- [ ] 修改 `inst_A_1 / btn1` 不影响 `inst_A_1 / btn2`、`inst_A_2 / btn1` 或另一个 B 实例。
- [ ] 叶子 part 未声明的字段不生成行；强行写入应被 validator/引擎拒绝或诊断。
- [ ] 选中组件实例时，固定区“文本/颜色”行隐藏（根为透明容器，不作用于嵌套部件）；部件颜色只在叶子色槽编辑。
- [ ] 嵌套组默认收起；展开目标组后叶子节点仍默认收起，再展开叶子才创建字段行。
- [ ] 多选两个 B 实例：相同 part 路径可批量写；路径缺失/不一致只读或禁用。
- [ ] 结构 orphan（A 删除/改名 part）：validator Error，strict 失败；旧值保留，设计器提供迁移。
- [ ] 运行期 target missing（JSON 合法但控制树找不到 id）：Warning 一次、保留配置、跳过应用。
- [ ] 主题晚应用：嵌套 leaf 显式颜色/字体不被覆盖（C15 固定承诺）；新叶 part 的显式顶层颜色/枚举/数值/char、Button alignment 同样不被晚应用主题覆盖。
- [ ] 新叶 part（11 类）字段行、幽灵回放、预览/保存重开/导出按 §27.10 逐项验收；根/Panel part、box-shadow 与对齐/文本阴影补充按 §27.11 验收。

### 27.4 视觉检查

- 手工视觉验收先按 27.2 完成 A/B 定义、parts 声明和 B 实例覆盖；运行期 recreate/detach 视觉见 27.2.5。
- [ ] `b_1` 的四个按钮分别显示红、蓝、绿、黄背景。
- [ ] `b_2` 的四个按钮分别显示黑、白、灰、深灰背景。
- [ ] 两个 B 实例互不影响；同一实例内四个按钮互不影响。
- [ ] 修改颜色/字体/边框后，设计画布幽灵立即更新，无需重新进入组件编辑。
- [ ] 首次展开 `inst_A_1` 时 `btn1/btn2` 保持收起；展开叶子后再显示其字段行，展开速度可接受。
- [ ] 勾选 `shadow`/`box-shadow` 后修改偏移/模糊/颜色，设计画布幽灵的文本阴影/外阴影即时更新。
- [ ] 组件实例根 part（`$root`）/直接子 Panel part 的背景色、边框可见性、box-shadow 改值后设计幽灵与预览一致。
- [ ] 颜色四态逐态修改后，设计画布/预览与对应状态一致；normal 作为未设置态的回退。
- [ ] 预览窗口与设计画布一致；不出现“只改了面板，内部按钮无变化”。
- [ ] 嵌套组展开/收起、画布滚动、窗口缩放后没有行重叠或幽灵残留。

### 27.5 交互检查

- [ ] 选择 B 实例后，点击任一叶子组的颜色槽，改色立即生效。
- [ ] 在 `inst_A_1/btn1 → colors.background.normal` 选色并确认后进程不退出；可连续修改 hover/pressed/disabled。
- [ ] 同类型多个 Button 通过 `part 路径` 区分，不能出现“改一个两个都变”。
- [ ] 同类型多个 A 实例通过 B 的 part 名区分，不能按数组下标/类型匹配。
- [ ] 颜色/字体/字号/边框可见性等叶子字段修改后可撤销、重做。
- [ ] 切到普通控件/画布再切回 B 实例，嵌套组和值正确恢复，无旧行叠加。
- [ ] 删除/重建内层 A 实例或按钮后的自动重放：CR20261213002 核心已交付，N8a/N8b/N8d/N8i/N8j/N8k/N8l 通过；N8c replacement Button 由 CR20261214001 独立，当前不作为核心通过项。
- [ ] 组件 A 删除 btn1 part：结构 orphan=validator Error，strict 失败；B 实例旧值保留并显示迁移提示。
- [ ] 运行期 target missing：Warning 一次、保留配置并跳过应用，不写错目标。
- [ ] 诊断 key 含外层实例 id + 完整路径；两个 B 实例同路径缺失各自警告一次。

### 27.6 保存 / 预览 / 导出检查

- [ ] 保存 `.csd` → 关闭 → 重开：两个 B 实例的四组颜色、嵌套 `parts` 结构完整保留。
- [ ] 预览：八个按钮颜色/外观与设计一致；B 实例之间互不串值。
- [ ] 导出 JSON：B 实例节点带嵌套 `parts`；`validate_layout --strict` PASS。
- [ ] 导出 C/C++ 工程：可编译运行，八个按钮颜色正确；无需手工改导出布局。
- [ ] 深一层场景 C→B→A→button：C 实例可覆盖更深层按钮，且各层 part 路径正确。
- [ ] 组件模板/part 改名、删除后重开：orphan 诊断一次，旧值不丢。
- [ ] §27.10 新叶 part fixture：保存/重开/预览/导出保持 `parts` 字段路径与值；导出 JSON 经 `validate_layout --strict` PASS；Button part `alignment` 保存重开/预览/导出保持。

### 27.7 负向 / 边界检查

- [ ] A 未公开 `btn1`：B 实例写 `btn1` 被 validator/引擎拒绝，不静默写入。
- [ ] B 未公开 `inst_A_1`：B 实例写 `inst_A_1` 被拒绝。
- [ ] B 的 part 目标不是直接子控件（例如直接写 A 内部按钮）：拒绝/诊断。
- [ ] 组件目标 part 描述符出现 `include`/`exclude`/`propertyMap`：拒绝。
- [ ] 组件目标实例值出现 `caption`/`colors`/`rect`/`id` 等非 `parts` 字段：拒绝；空 `parts:{}` 为 no-op。
- [ ] 组件名未知/schema 与直接子节点 type 不匹配：拒绝，不按未知 schema 默认通过。
- [ ] 嵌套深度 8 通过、9 拒绝；组件图/parts 递归循环拒绝并带路径。
- [ ] B 模板中 A 实例的默认 parts 不合法：validator 拒绝（`validateComponentDefinitions()` 递归，使用 A 的 parts 表）。
- [ ] 结构 orphan（A 删除/改名 part，B 旧键未声明）：validator Error，strict 失败；旧值保留供迁移。
- [ ] 运行期 target missing（JSON 合法但控制树找不到 id）：Warning 一次、保留配置、跳过应用。
- [ ] 组件目标 part 只发生一次结构注入；不注册 leaf config、不调用 `makeComponentPartConfig`、不二次应用；leaf part 仍正常应用。
- [ ] 跨层任意路径 `inst_A_1.btn1`（把点号当路径）拒绝，part 名不允许点号。
- [ ] 组件循环引用/递归深度超限：拒绝并诊断，不挂死。
- [ ] 普通控件节点出现 `parts`：strict 失败。
- [ ] 同一层两个同名/重复 part 名或重复 target id：validator 失败。
- [ ] 主题晚应用后，嵌套 parts 的显式颜色/字体不被主题覆盖（C15 固定承诺，不是“如支持”）。
- [ ] 两个 B 实例同路径 target missing：各自 Warning，不互相吞掉（key 含外层实例 id + 完整路径）。
- [ ] 目标控件类型不符（例如 part 声明 button，实际 label）：拒绝，不写错目标。
- [ ] §27.10 新增校验负例：`alignment:123`/`null` 拒绝；`check-box` 同时 `checked`+`check-state` 拒绝（运行期 check-state 优先）；`image` 同时 `image`+`image-resource` 拒绝（运行期整 part 预检 warn+skip）；`password-char` 多字符/多字节拒绝（空串运行期重置 `*`）；`colors-input` text hover/pressed/disabled、`colors-3full` pressed 拒绝；`colors` 无任何允许叶子拒绝；未知 `include`/`exclude` 字段拒绝；11 类逐类错误类型拒绝；普通 Button 顶层 `alignment` 拒绝。

### 27.8 引擎自动化测试映射

建议引擎专项测试覆盖：

| 编号 | 断言 |
|---|---|
| N1 | A/B 定义加载，B 实例四条叶子路径存在 |
| N2 | 两个 B 实例八色独立；A 两实例独立 |
| N2b | 组件目标 part 只发生一次结构注入；不注册 leaf config、不调用 makeComponentPartConfig、不二次应用；leaf part 仍正常应用 |
| N3 | 保存/重开/导出/预览保持嵌套 parts |
| N4 | 同类型按钮/实例仅靠 part 路径区分 |
| N5 | C→B→A 多层递归；深度/循环限制 |
| N5b | B 模板默认 parts + B 实例覆盖深合并；模板 `{{prop}}` 替换 |
| N6a | 结构 orphan（A 删除/改名 part）：validator Error、strict 失败、旧值保留/迁移 |
| N6b | 运行期 target missing：Warning 一次、保留配置、跳过应用 |
| N7 | 多选同路径可写、异路径只读 |
| N8 | 运行期重放（CR20261213002 核心已交付：N8a/N8b/N8d/N8i/N8j/N8k/N8l；N8c 转 CR20261214001） |
| N9 | 未声明 part、跨层路径、普通控件 parts、组件描述符/值违规、include/exclude、深度/循环负例 |
| N10 | M3 直接 parts、Dialog/ConfirmPopup、CheckBox caption、全量回归不降级 |
| N11 | CR20261215001：11 类叶 part 字段/类型/颜色组态/加载字段/runtimeKey/char/CheckBox check-state/ProgressBar 顺序/Image 互斥整 part skip/主题晚应用；`test_cr_part_type_expansion` 27/27 |
| N12 | CR20261215002：Button 叶 part alignment（显式/mid-right/空 caption lazy-create/重建）；validator 65/65（含 align9 非字符串、colors include、未知 include、逐类负例） |

N8 运行期重放细分（CR20261213002 / design/18）：

- N8a：外层 B 实例根 recreate，八色保持；
- N8b：内层 A 实例根 recreate，四色保持；
- N8c：A 内按钮替换（同 id），颜色保持；**当前转 CR20261214001，未通过**；
- N8d：target 移除/销毁、父容器移除/恢复、先 create 后 SetId → Warning 一次、配置保留；同 id 恢复后重放；
- N8e：两个 B 实例的 target missing 各自警告，不互吞；
- N8f：重复 flush/根 recreate 幂等；
- N8g：主题晚应用不覆盖显式嵌套值；
- N8h：v4 保存/重开/预览/导出与 M3 全量回归不降级，flush 前/后断言嵌套 leaf 只应用一次；
- N8i：target 类型不符/id 变化 reindex/诊断、不写错目标；覆盖 create→SetId→attach、冲突与空 id；
- N8j：无 id 实例生成稳定 id/rootKey；重复 id 拒绝；root 销毁清理；
- N8k：LoadLayout 事务：parse 失败/空布局保留旧 entries，release 不清 staging，commit 后初始 flush 生效；
- N8l：外层 root 销毁后再销毁嵌套 root/target，无 UAF/重复 erase，marker/索引清空。

### 27.9 已知限制 / 失败排查

- CR20261213001 v4 已实施：N1~N7、N5b、N9~N10 为当前回归；N8 运行期重放由 CR20261213002 核心实现（N8c 转 CR20261214001），不再按 v4 未承诺处理。
- CR20261213002 核心已交付：首次加载、设计器编辑、保存重开、预览/导出之外，外层/内层根 recreate、父容器/target detach-reattach、id 改名/恢复等由引擎 C17~C28 覆盖；手工设计器步骤见 27.2，运行期动作见 27.2.5。
- N8c（target replacement Button caption/颜色崩溃）由 CR20261214001 跟踪，已按方案 A 以 C19 六顺序回归闭环（未改 Button/Label）；设计器 15:55 崩溃为色槽闭包悬垂。
- 组件部件 `box-shadow` 覆盖：设计器分组行/幽灵与预览/运行时均已生效（CR20261214002 closed）；normal 与 hover/pressed/disabled 都支持，`box-shadow.blur` 映射运行时 `box-shadow-radius`。
- 根/Panel 根契约（CR20261214003/14004 closed）：根仍仅 `panel`（模板根 `$root` 或直接子 Panel），根/Panel 字段仅 `colors`/`border-visible`/`box-shadow`；Dialog/Popup/WinFrame 根暂不支持；`$root` 仅 parts.id 特殊。叶 part 类型自 CR20261215001 起已扩展 11 类（字段/限制/校验见 §27.10）。
- 叶 part 类型扩展（CR20261215001/15002 交付联调复验 closed）：DLL `91d4347f…`、validator `7bd718b2…`、schema `01c47919…`、part-types `822f875a…`；新增 11 类直接子叶 part 与 Button 叶 part `alignment`，字段/颜色组态/枚举/char/加载字段由 `schema/part-types.json` v2 驱动（对象/数组结构字段 items/range/points/primitives/presets/presetLayout 仍排除）；设计器 auto=2 **857/0**、auto=3 `preview new part types OK` + REPORT-OK、导出 fixture/main strict PASS。完整字段表与验收见 §27.10（2026-12-15 视觉验收修正：多图元 Shape 隐藏无效字段并提示、单图元按类型隐藏；部件色槽缺省不透明占位；部件/普通数字行支持负值；2026-12-16 CR20261215003 已交付闭环：placeholder 跟随 `colors.text`，默认正文色 `#DBDBDBFF` 回落 `#808080FF`，显式色 RGB+alpha 55%，TextArea 多行 placeholder；DLL `f26e30fc…`、validator `9904bc1b…`）。
- 主题晚应用是 v4 固定承诺（C15）：嵌套 leaf 显式值必须记录到 M3/ThemeRuntime 显式值路径，不被晚应用主题覆盖；未满足即阻断。
- 结构 orphan 与运行期 target missing 分开：前者 validator Error/strict fail，后者由 parser/runtime Warning 一次/保留配置，不进入 validator strict；不要混用“诊断一次、旧值保留”一句话。
- 诊断统一带路径，例如 `b_1.inst_A_1.btn1.colors`；两个 B 实例的同类警告不能互相吞掉（warning key 含外层实例 id）。
- 嵌套覆盖必须逐层声明 part：B 不声明 `inst_A_1`/`inst_A_2` 时，设计器不能穿透 A 内部。
- 不允许任意子树路径；如需同一组件内多层普通容器路径，另立契约。
- 属性面板看不到叶子组时，先检查 A/B 的 `parts` 声明、目标 id 是否存在、组件是否被删除/改名。
- 颜色修改后无效果时，检查：
  1. 叶子 part 的 `include` 是否包含 `colors`；
  2. 目标 schema 是否匹配；
  3. 外层 B 实例是否真的写到了 `parts.<A>.parts.<leaf>`；
  4. 预览/导出是否使用包含嵌套 parts 的新引擎。

### 27.10 叶 part 类型扩展与 Button alignment（CR20261215001/15002）

> 状态：**已交付并完成设计器联调复验（closed）**
> 交付基线：DLL `91d4347f…`、validator `7bd718b2…`、schema `01c47919…`、part-types `822f875a…`（v2）、part-types schema `3123d6ef…`；PropertyNames `fef8b853…` 未变。
> 自动回归：引擎 `test_cr_part_type_expansion` **27/27**、validator ctest **65/65**；设计器 auto=2 **857/0**、auto=3 `preview new part types OK` + REPORT-OK、导出 fixture `selftest_cr15001_parts_export.json` 与 `layouts/main_layout.json` 经交付 validator `--strict` PASS。

#### 27.10.1 范围与注册表契约

- 叶 part 类型共 14 个：`label`、`button`、`panel` + 新增 11 类：
  `check-box`、`edit-box`、`image`、`animation`、`shape`、`slider`、`numeric-up-down`、`combo-box`、`text-area`、`progress-bar`、`color-picker`。
- 根仍只允许 `panel`（`$root` / 直接子 Panel）；每层仍只覆盖模板**直接子控件**，不跨层；组件目标仍是 `{ id, schema }` + 实例 `{ parts }`。
- 表 `version` 必须为 **2**；`PartTypeRegistry`/validator 自检校验 `controlType` 已知且唯一、字段 `type`/`typeRef`/`enum` 三选一；无 v1 运行时兼容分支（引擎/validator/设计器/文档同批）。
- 字段元数据：
  - 标量 `type`：`string` / `number` / `integer` / `boolean` / `char` / `color`（`char` 空串→`*`，单字节写入；多字符/多字节 validator Error + 运行期 warn+skip；`type:"color"` 与 `typeRef:"#/$defs/color"` 共用颜色解析/写入/显式记录分支）；
  - `typeRef`：`#/$defs/color`（顶层颜色，string 或 `{r,g,b,a}`）、`#/$defs/align9`、`#/$defs/colors-full` / `colors-input` / `colors-3state` / `colors-3full`、`font-spec` / `shadow` / `box-shadow`；
  - `enum`：内联枚举值列表（如 `check-state`、`style`、`layout`、`vertical-align`、`scale-type`、`shape`、`thumb-shape`、`text-mode`）；
  - `runtimeKey`：JSON 路径与运行时键不同时的默认映射；
  - `applyOrder`：同一 part 字段应用顺序（小值先）；CheckBox `checked(10)`→`check-state(20)`，ProgressBar `text(10)`→`custom-text(11)`→`text-mode(20)`。
- 颜色组态限制：
  - `colors-full`：background / border / text / text-shadow × normal / hover / pressed / disabled；
  - `colors-input`：background / border × normal / hover / disabled；text 仅 normal；
  - `colors-3state`：background / border × normal / hover / disabled；
  - `colors-3full`：background / border / text / text-shadow × normal / hover / disabled（无 pressed）。
- 运行期写入键顺序（主题显式记录使用最终键）：原始 JSON 路径 allowlist/typeRef 校验 → descriptor `propertyMap` → 表 `runtimeKey` → path。常用 runtimeKey：
  - Slider：`interval→tick-interval`、`length→tick-length`、`thickness→track-thickness`、`size→label-font-size`；
  - ColorPicker：`closed-text-color→closed-text`；
  - Button / EditBox / ComboBox / TextArea / ProgressBar：`alignment→align`（Button 落在内部 caption Label）；
  - CheckBox 先 `checked` 后 `check-state`、ProgressBar 先 `text`→`custom-text` 后 `text-mode`，均按 `applyOrder` 顺序生效。
- 加载字段：`image`/`image-resource`/`animation.path` 走字符串加载路径；**同一 Image part 同时出现 `image` 与 `image-resource` 时 validator Error、运行期整 part 预检 warn+skip**（不部分写入其他字段）；加载失败 warn+skip，不崩溃。
- 校验规则要点（组件 part 表优先）：
  - `align9` 必须是合法 9 宫格字符串（数值/null 等拒绝）；
  - `check-box` 同时提供 `checked` + `check-state`：validator Error；运行期按 applyOrder 先 checked 后 check-state，最终 `check-state` 生效；
  - `password-char`：`""` 或单字节 ASCII；多字符/多字节拒绝；
  - `colors` 提供叶子但 `include/exclude` 没有任何允许叶子：validator Error；有至少一个允许叶子时其余叶子按逐字段语义跳过；
  - `include`/`exclude` 条目必须属于该 schema 字段表（兼容 `exclude:["rect"]`）；
  - 普通 Button 顶层 `alignment` 仍不开放 schema（仅 Button 叶 part 支持）。

#### 27.10.2 11 类字段与界面行速查

> 字段行由目标 schema + `part-types` v2 驱动；`常规` 承载标量/枚举/char 与 `caption/text/font/font-size/alignment`；`背景色`/`边框色`/`字体及阴影`/`轮廓阴影` 沿用既有分组；顶层颜色字段在 **`颜色字段`** 分组；组和叶子均默认收起，展开时才创建字段行。

| schema | 首版字段（均支持 include/exclude 勾选） | 界面/语义要点 |
|---|---|---|
| `check-box` | caption、colors、font、font-size、border-visible、shadow、checked、tri-state、check-state、check-color、box-border-color、cross-color、indeterminate-color、style、layout、vertical-align、size-ratio | 17 项；check-state 枚举行（unchecked/checked/indeterminate）；check-color 等顶层颜色在颜色字段组；checked/tri-state 布尔行；style（classic/cross/circle）/layout（text-right/text-left）/vertical-align（center/top/bottom）枚举；size-ratio 数值；font-size 整数；colors-full |
| `edit-box` | text、placeholder、read-only、password-mode、password-char、alignment、colors、font、font-size、border-visible | 10 项；password-char 单字节 char 行（空串显示/写入空，运行期重置 `*`）；alignment 9 宫格（runtimeKey align）；colors-input；`colors.text` 控制正文与 placeholder：正文色为默认 `#DBDBDBFF` 时 placeholder 回落 `#808080FF`，显式正文色取 RGB + alpha×55%（不透明→`#RRGGBB8C`），text 非空时不显示 placeholder（CR20261215003 closed） |
| `image` | image、image-resource、alpha、scale-type、match-parent-rect、colors、border-visible | 7 项；image/image-resource 字符串行（互斥校验）；alpha 整数；scale-type 枚举（stretch/fit-center/center-crop/none/tile）；match-parent-rect 布尔；colors-3state |
| `animation` | path、playing、colors、border-visible | 4 项；path 字符串（加载/重载描述文件）；playing 布尔；colors-3state |
| `shape` | shape、fill、stroke、line-width、radius、ring-width、clip、colors、border-visible | 9 项；shape 枚举（rect/filled-rect/round-rect/circle/ellipse/polyline/polygon）；fill/stroke 顶层颜色；line-width/radius/ring-width 数值；clip 布尔；colors-3state。单图元按图形类型隐藏不生效字段并显示提示；模板含非空 `primitives`（多图元）时隐藏会被替代的顶层 shape/fill/stroke/line-width/radius/ring-width 并提示（colors/clip/border-visible 仍生效） |
| `slider` | value、step、interval、length、thickness、size、thumb-shape、reverse、style、show-value-label、label-format、label-gap、colors、font、font-size、border-visible、shadow、border、track、track-fill、thumb、thumb-border、thumb-hover、tick、label | 25 项；interval/length/thickness/size 行写模型 JSON 字段、幽灵/引擎按 runtimeKey 生效；thumb-shape 枚举（square/circle）；style（horizontal/vertical）；border/track/track-fill/thumb/thumb-border/thumb-hover/tick/label 为顶层颜色字段（`tick` 此处是颜色字段，非对象结构）；colors-full |
| `numeric-up-down` | value、step、page-step、decimals、button-width、placeholder、read-only、colors、font、font-size、border-visible | 11 项；value/step/page-step/button-width 数值；decimals 整数；placeholder 字符串（颜色跟随 `colors.text`，空 text 时按 55% alpha）；read-only 布尔；range 对象暂缓；colors-input |
| `combo-box` | text、editable、placeholder、selected-index、arrow-width、item-height、max-visible-items、cycle-enabled、alignment、colors、font、font-size、border-visible | 13 项；selected-index/max-visible-items 整数；arrow-width/item-height 数值；editable/cycle-enabled 布尔；alignment 9 宫格；placeholder 颜色跟随 `colors.text`；items 数组暂缓；colors-input |
| `text-area` | text、placeholder、read-only、auto-scroll、tab-indent、tab-width、word-wrap、line-height、alignment、colors、font、font-size、border-visible | 13 项；line-height/tab-width 整数；tab-indent/word-wrap/auto-scroll/read-only 布尔；alignment 9 宫格；placeholder 支持多行（`\n` 分行、`\r\n` 去 `\r`、保留空行、首版不 word-wrap、超宽裁剪）且颜色跟随 `colors.text`（default 灰回落/显式色 55% alpha）；colors-input；旧顶层 `scrollbar-thickness` 已移除，滚动条厚度改为宿主内嵌 `scroll-bar.thickness`（CR20261230002） |
| `progress-bar` | value、text、custom-text、style、text-mode、alignment、animation-speed、background、progress、colors、font、font-size、border-visible、shadow | 14 项；text/custom-text 字符串；style（horizontal/vertical）/text-mode（none/percent/custom）枚举；alignment 9 宫格；background/progress 顶层颜色；应用顺序 text→custom-text→text-mode，显式 text-mode 最终生效且 custom-text 内容优先于 text；colors-3full |
| `color-picker` | color、closed-font-size、closed-swatch-size、closed-text-color、popup-bg、allow-expression、color-expression、colors、border-visible、shadow、font、font-size | 12 项；color/color-expression 字符串；closed-font-size 整数；closed-swatch-size 数值；closed-text-color 通过 `closed-text` runtimeKey 写入；popup-bg 等顶层颜色；allow-expression 布尔；presets/presetLayout 暂缓；colors-full |
| `button`（扩展项） | alignment（另含原 caption/colors/font/font-size/border-visible/shadow/box-shadow） | 8 项；alignment 9 宫格（$defs/align9，runtimeKey align），作用于内部 caption Label；普通 Button 顶层仍不开放 alignment |

暂不支持（首版排除）：对象/数组结构字段 `items`（ComboBox）、`range`（Slider/NUD/ProgressBar）、`tick`/`track`/`thumb` 对象结构（Slider 顶层颜色扁平字段已支持）、`points`/`primitives`（Shape）、`presets`/`presetLayout`（ColorPicker）；模板根仍只支持 Panel。

#### 27.10.3 设计器手工操作步骤（新叶 part）

1. 新建工程，画布 `1280×800`。拖一个 Panel 作为组件模板根，再拖入至少一个待测新控件（可按需要拖入全部：CheckBox/EditBox/Image/Animation/Shape/Slider/NumericUpDown/ComboBox/TextArea/ProgressBar/ColorPicker；Button 用于 alignment）。
2. 把各子控件 id 改为稳定单 token（如 `cb`、`eb`、`img`、`ani`、`shp`、`sld`、`nud`、`cmb`、`ta`、`pb`、`cp`、`btn`），示例模板可参考 §27.10.6 的 fixture。
3. 选中 Panel → `编辑 → 由选中控件创建组件…` 输入组件名（如 `LeafCard`）。
4. 进入组件编辑，点击 **组件部件…**：
   - 目标子控件下拉应列出模板根 `$root` 及每个直接子控件（如 `sld [slider]`、`cb [check-box]`）；
   - 选择 `sld` 时应显示 **25** 个允许字段，选择 `cb` 时显示 **17** 个，选择 `eb` 时显示 **10** 个，`panel` 只显示 3 个，组件目标只显示 id/schema；
   - 勾选需要的 `include` 字段（测试时可全选）；部件名保持单 token；逐个 **保存部件** → **完成** → **返回画布**。
5. 从工具箱拖一个组件实例到画布，选中实例，展开“组件部件 → <part 名> → 常规/颜色字段/背景色/边框色/字体及阴影/轮廓阴影”按需编辑：
   - 输入/下拉/复选框/数字框/颜色槽应即时写回实例 `parts.<part>.<field>` 并刷新幽灵；
   - Slider `interval`/`length`/`thickness`/`size` 行修改后，画布幽灵/预览读取 `tick-interval`/`tick-length`/`track-thickness`/`label-font-size`；
   - EditBox `password-char` 输入 `1` 生效，清空为空串（运行期重置 `*`）；输入 `ab` 或非 ASCII 多字节不写入有效配置；
   - ProgressBar 同时设 `text`、`custom-text`、`text-mode` 时，以 `text-mode` 最终状态为准、`custom-text` 内容优先；
   - CheckBox 只设置 `check-state`（例如 `indeterminate`）合法；同时设置 `checked` 与 `check-state` 应在导出 strict 被 validator 拒绝（运行期 check-state 最终生效）；
   - Image 只设置 `image` 或只设置 `image-resource`；两者同 part 应被 validator 拒绝且运行期整 part 跳过；
   - Slider `label-gap` 可为负值（如 `-2.5`），部件与普通控件数字行均允许负值；
   - Shape：若模板 Shape 为多图元（`primitives` 非空），部件面板隐藏被 `primitives` 替代的顶层 `shape/fill/stroke/line-width/radius/ring-width` 并显示多图元提示；需改图元请进入组件编辑，用普通 Shape 面板编辑/删除图元，或删除图元后改单图元。单图元 Shape 按图形类型隐藏不适用字段（如 circle 隐藏 radius）；
   - EditBox：`colors.text` 同时控制正文与 placeholder——`text` 非空时 placeholder 隐藏；`text` 为空时 placeholder 默认灰 `#808080FF`，显式正文色例如 `#FFFF00FF` 显示为 `#FFFF008C`（RGB 保留、alpha 55%）；显式设为默认正文色 `#DBDBDBFF` 回落默认灰；TextArea 多行 placeholder 使用同一规则，ComboBox/NumericUpDown 同步生效（CR20261215003 closed）。
6. 保存 `.csd` → 新建/重开 → 预览（F5）→ 导出 JSON：确认字段行值、幽灵、预览及导出布局一致；导出 JSON 运行 `validate_layout --strict` PASS。
7. 负例：在部件面板/JSON 中逐项尝试 §27.10.5 的非法值，确认 validator 报错或运行期 warn+skip，不写了错目标或崩溃。

#### 27.10.4 逐类验收清单

- [ ] CheckBox：`caption`、`checked`/`tri-state`/`check-state` 行；`check-color`/`box-border-color`/`cross-color`/`indeterminate-color` 颜色字段行；`style`/`layout`/`vertical-align`/`size-ratio`；colors-full。
- [ ] EditBox：`text`/`placeholder`/`read-only`/`password-mode`/`password-char`/`alignment`；colors-input（background/border 3 态、text 仅 normal）；alignment 9 宫格幽灵对齐生效。placeholder 颜色：空 `text` 默认灰 `#808080FF`；显式 `colors.text=#FFFF00FF` 时 placeholder 黄 `#FFFF008C`（alpha 55%）；输入文本后 placeholder 隐藏，清空后恢复；显式 `#DBDBDBFF` 回落默认灰（CR20261215003 closed）。
- [ ] Image：`image`/`image-resource` 互斥；`alpha`/`scale-type`/`match-parent-rect`；colors-3state（background/border 3 态）。
- [ ] Animation：`path`/`playing`；修改 path 幽灵可重载/失败不崩溃；colors-3state。
- [ ] Shape：`shape` 枚举；`fill`/`stroke` 顶层颜色；`line-width`/`radius`/`ring-width`；`clip`；colors-3state。单图元按类型隐藏不适用字段；多图元模板隐藏顶层单图元字段并提示（仅 colors/clip/border-visible 有效）。
- [ ] Slider：`value`/`step`/`interval`/`length`/`thickness`/`size`/`thumb-shape`/`reverse`/`style`/`show-value-label`/`label-format`/`label-gap`；扁平颜色 `border`/`track`/`track-fill`/`thumb`/`thumb-border`/`thumb-hover`/`tick`/`label`；运行时键映射正确；colors-full；`label-gap` 可输入负值（普通控件同验）。
- [ ] NumericUpDown：`value`/`step`/`page-step`/`decimals`/`button-width`/`placeholder`/`read-only`；colors-input；range 对象不在首版；`setText("")` 时 placeholder 颜色跟随 `colors.text`。
- [ ] ComboBox：`text`/`editable`/`placeholder`/`selected-index`/`arrow-width`/`item-height`/`max-visible-items`/`cycle-enabled`/`alignment`；colors-input；items 对象暂缓；placeholder 颜色跟随 `colors.text`。
- [ ] TextArea：`text`/`placeholder`/`read-only`/`auto-scroll`/`tab-indent`/`tab-width`/`word-wrap`/`line-height`/`alignment`；colors-input；多行 placeholder `\n`/`\r\n`/空行保留、首版不 word-wrap 超宽裁剪、颜色跟随 `colors.text`（default 灰回落/显式色 55% alpha）；placeholder 不显示滚动条/不改交互；滚动条厚度/4 色由宿主内嵌 `scroll-bar`（CR20261230002）配置，旧顶层 `scrollbar-thickness` 不再接受。
- [ ] ProgressBar：`value`/`text`/`custom-text`/`style`/`text-mode`/`alignment`/`animation-speed`/`background`/`progress`；colors-3full；应用顺序与 `custom-text` 优先级正确。
- [ ] ColorPicker：`color`/`closed-font-size`/`closed-swatch-size`/`closed-text-color`/`popup-bg`/`allow-expression`/`color-expression`；`closed-text-color` 运行期键 `closed-text`；colors-full；presets 暂缓。
- [ ] Button 叶 part `alignment`：部件对话框字段列表出现 `alignment`；实例常规组出现对齐下拉；选 `mid-right` 时幽灵/预览/导出/保存重开保持；普通 Button 属性“内嵌文本”组不被替换、顶层 `alignment` 仍被 schema 拒绝。
- [ ] 部件字段列表/行懒建、分组合并、滚动、切换选中后无旧行残留；字段行修改可撤销/重做。
- [ ] 空分组不显示：部件字段组在展开后未生成任何字段行时（如 Shape 按图形类型/多图元过滤后无可用字段、类型不支持对应组等）该组自动移除/不渲染，不留下“展开为空”的分组节点。
- [ ] 导出 fixture（含全部 11 类 + Button alignment）通过 `validate_layout --strict`；auto=3 预览断言 `preview new part types OK`。

#### 27.10.5 负向 / 边界验收

- [ ] `alignment: 123`、`alignment: null`、`alignment: "bad"` → validator Error（9 宫格必须是合法 string）；运行期非法值 warn+skip。普通 `button.alignment` 顶层字段 → schema 拒绝。
- [ ] CheckBox `checked` + `check-state` 并存 → validator Error；加载绕过 validator 时运行期 `check-state` 最终生效（不依赖 JSON 键序）。
- [ ] `password-char: "ab"` / 多字节字符（如 `"●"`）→ validator Error；运行期 warn+skip；`password-char: ""` → 运行期重置 `*`。
- [ ] Image 同时 `image` + `image-resource` → validator Error；运行期整 part 预检 warn+skip（其他字段也不能部分写入）。
- [ ] `colors-input` 的 text hover/pressed/disabled、`colors-3full` pressed → validator Error；运行期跳过不允许状态。
- [ ] component part 值提供 `colors` 但 include/exclude 无任何允许叶子 → validator Error；至少有一个允许叶子时其余未允许叶子按逐字段语义跳过。
- [ ] `include`/`exclude` 写未知字段名（不在该 schema 字段表）→ validator Error；`exclude:["rect"]` 兼容通过。
- [ ] 11 类各自错误字段类型负例（如 slider interval 字符串、color-picker closed-font-size 小数、image alpha 字符串、shape line-width 布尔、check-box size-ratio 字符串等）→ validator Error。
- [ ] 表外 schema/字段、非直接子目标、错误 schema/类型不匹配、根非 Panel、part 含 `{parts}`、模板根不是 Panel → 拒绝/诊断；对象/数组排除字段（items/range/points/primitives/presets/track 对象结构等）不应被误当成首版字段。
- [ ] 主题晚应用后，新叶 part 的显式顶层颜色/枚举/数值/char、Button alignment 不被覆盖；root recreate 后仍生效。
- [ ] 多图元模板 Shape 作为叶 part：顶层 shape/fill/stroke/line-width/radius/ring-width 行隐藏并显示提示，不再出现“改了不生效”；colors 背景/边框、border-visible、clip 仍可编辑并生效。
- [ ] 未显式设置颜色的部件色槽以色槽回填不透明占位色并实际写回；不出现取色器从全透明起步导致滑杆取色无变化。

#### 27.10.6 参考 fixture

- 引擎回归布局：`layouts/cr_part_type_expansion.json`（11 类叶 part + Button alignment + 颜色组态/runtimeKey/顺序/负例路径）；
- 引擎 validator 负例：`tools/tests/bad_part_*.json`（alignment 数值/null、checked+check-state、password-char、image 双字段、colors include、colors-input/3full 状态、11 类逐类错误类型等）；
- 设计器自测 fixture：`auto=2` 中 `LeafCard`（11 类 + Button 实例、字段行/幽灵/导出/重开）与 `auto=3` 中 `NewPartCard`（预览 `preview new part types OK`）；导出布局参考 `build/<config>/Temp/selftest_cr15001_parts_export.json`（本地验证产物，未入库）。

### 27.11 根/Panel part、box-shadow 与文本阴影/对齐补充（CR20261214001~14004）

> 状态：**已交付并闭环**（DLL `02bbae36…` 起；CR14001 C19 114/114、CR14002 box-shadow 14/14、CR14003/14004 根/Panel part + 注册表；CR15001/15002 叶 part 扩展见 §27.10）。以下项目与 27.3~27.7 的通用清单配合验收，不替代 §27.10。

- [ ] 根/Panel part：组件模板根 Panel 在部件对话框显示为“模板根（`$root`）”，直接子 Panel 也作为叶 part 目标；仅允许 `colors` / `border-visible` / `box-shadow` 三项，未选目标时字段区禁用；Dialog/Popup/WinFrame 根不出现/不支持；非容器根创建组件时自动包一层透明 Panel，根 part 指向包装 Panel。
- [ ] `$root` 仅在 parts 描述符 id 中特殊：部件名与模板直接子控件 id 不得使用 `$root`；普通画布控件/实例 id 仍可兼容旧工程。
- [ ] 实例覆盖 `$root` 或 Panel part 的 `colors.background/border/text/text-shadow` 四态、`border-visible`、`box-shadow` 后，幽灵/预览/保存重开/导出与运行期一致；不出现“只改面板、内部控件无变化”或写错宿主。
- [ ] box-shadow：部件勾选 `box-shadow` 后，`轮廓阴影` 分组显示 normal/hover/pressed/disabled 四态及 offset-x/offset-y/blur/spread/color；逐态修改后幽灵、预览与运行期一致；`blur` 映射运行期 `box-shadow-radius`；normal 作为未设置态回退；旧工程 include/propertyMap 补齐不丢用户值。
- [ ] Label `text-shadow-blur`：勾选后 `字体及阴影` 出现模糊半径行，修改后幽灵/预览生效；旧工程首次打开自动补齐 include 及默认 propertyMap（`alignment→align`、`shadow.blur→text-shadow-blur`）。
- [ ] 对齐补充：Label/Button 的 caption 对齐经 `alignment→align` 生效；Button 叶 part `alignment` 按 §27.10 验证；普通 Button 顶层仍不接受 `alignment`。
- [ ] 运行期重放：外层/内层根 recreate、父容器或 target detach→reattach、同 id replacement Button（N8c）后，嵌套 part 覆盖值与 box-shadow 保持；具体断言由引擎 `test_cr_nested_component_parts`（C17~C28）与 `CR20261214001` C19 覆盖，手工验收按 §27.2.5 说明不重复要求 UI 操作。

### 27.12 组件实例整体缩放（CR20261216001，已交付并闭环）

> 状态：引擎 CR20261216001 已交付并复验（含 CR16001-CR1 修复：DLL `8ce5fb54…`、validator `d149b217…`；schema/part-types/part-types schema/PropertyNames 与基线一致），设计器项 **closed**（2026-12-20 用户视觉验证通过）。设计器 Debug/Release 零警告；auto=2 **885/0**、auto=3 `preview component scale 2x OK` / `preview component template t=2 OK` / `preview nested component scale OK` + REPORT-OK；导出 fixture `selftest_cr16001_scale_export.json` 与 `layouts/main_layout.json` 经 validator `--strict` PASS。

#### 27.12.1 契约速览

- 组件实例模板根 `rect.w/h` 是设计尺寸 **D**（必须有限正数），实例 `rect` 是外部外框 **R**；推导缩放 `s_d = R/D`，模板内部布局/百分比始终按 D，外部父容器占位/命中按 R。
- 模板根自有 `scale = t`（缺省 1）与派生相乘：`S = parentScale × t × s_d`；根视觉/命中为 `R × t`（t=1 即 R），外部 `GetRect()` 恒为 R。首版方案 A 仅 `type:"panel"` 模板根启用整体缩放；非 panel 根引擎回退旧行为并 validator ERROR，设计器创建组件时对非 panel 根（含 TabControl/WinFrame 等容器根）自动包透明 `panel`。
- 设计器幽灵根逻辑 rect 用模板 D，`Control::SetScale(t×s_d)`；实例拖动手柄修改 R 时幽灵根原地更新 scale（不整树重建）；模板/props/parts 变化才重建；嵌套组件按同一规则递归（外层 S 自动乘入内层）。模板根 D 变化时已有实例保持 R 并重算 s_d；新放置实例默认 R=D。
- 手柄交互（设计器层）：组件实例角手柄默认锁定当前宽高比（初始 R=D 即设计宽高比），按住 **Shift** 自由 X/Y 非等比；边手柄仅单轴；网格吸附保持比例与锚定对缘；普通容器拖动只改自身外框，不缩放子控件（percentage/flow/grid/anchor 按既有布局语义响应；普通容器内子组件 R_child 变化时由子组件自身按 R_child/D_child 缩放）。
- 导出不新增字段：实例 `rect` 仍为 R（唯一数据源），模板根 `rect` 为 D；`_compGhost` 不入导出。

#### 27.12.2 设计器手工验收步骤

1. 新建工程，在画布放一个 Button（或 TabControl），选中后通过“创建组件…”创建组件（如 `WrapBtn`/`WrapTabs`），确认组件定义模板根为 `type:"panel"` 且原控件作为其直接子控件（容器非 panel 根同样被透明 Panel 包装）。
2. 从工具箱放置该组件实例或已有工程 `Temp/Comp_Part testing.csd` 中的组件实例；选中实例拖拽右下/右上角手柄：默认宽高比保持（内容随 R/D 整体缩放，字体/线宽/圆角/阴影同步），按住 Shift 拖拽变为自由 X/Y 非等比；拖拽左右/上下边手柄仅改对应单轴。
3. 选中组件实例修改模板根尺寸（进入组件编辑拖动模板根手柄后“返回画布”）：已有实例外框 R 保持不变，幽灵/预览内容按新 D 重新缩放；再从工具箱新放一个实例，确认默认外框 R=D（100%）。
4. 含嵌套组件的模板（外层实例放大 2×、内层实例在模板内 R_inner/D_inner=1.5× 等）在画布幽灵与 F5 预览中内层内容视觉为外层×内层乘积；模板根带 `scale:{x:2,y:2}` 的组件在 R=D 时预览/幽灵视觉放大 2×、外部 GetRect/占位仍按 R。
5. 对比普通 Panel 拖动：仅外框变化，absolute 子控件 rect/字号/线宽不变（百分比子项按新尺寸重算，flow/grid/anchor 按既有布局重排）。
6. 保存/重新打开/导出布局 JSON：实例节点 `rect` 为 R、模板定义根 `rect` 为 D、不出现派生缩放/幽灵字段；`validate_layout --strict` 通过。

#### 27.12.3 验收清单

- [ ] 模板根 `R==D` 1:1；等比 2×/非等比（Shift）实例幽灵与预览内容、字体、描边/圆角/阴影一致缩放；根 `GetRect()` 为外部 R；普通后代 `GetRect()` 保持设计坐标、视觉按复合缩放。
- [ ] 角手柄默认锁当前宽高比（初始 R=D 即设计比）；Shift 解除锁；边手柄单轴；网格吸附后比例保持且对缘不漂移；探针缺失/直接注入事件时按相对变化兜底锁定。
- [ ] 嵌套组件缩放相乘、模板根自有 `scale=t` 与 s_d 相乘（幽灵/预览一致）；模板根 D 修改后已有实例保持 R 重算 s_d、新实例默认 R=D。
- [ ] 非 panel 模板根创建组件自动包透明 Panel；旧手写非 panel/无根 rect 模板运行期回退不缩放不崩溃（validator 非 panel 模板根 ERROR）。
- [ ] 普通容器 resize 不缩放子控件（absolute/百分比/flow/grid/anchor 语义保持）；容器内子组件因 R_child 变化时自行重算。
- [ ] 导出无新增字段、无 `_compGhost`；保存重开/撤销/预览保持；strict 校验通过；auto=2/auto=3 断言全部 OK。

#### 27.12.4 参考 fixture 与自动断言

- 引擎回归：`test_cr_component_instance_scale`（T1~T12；CR16001-CR1 后 Debug/Release **154/154**）、全量回归 111 OK、validator ctest 66/66、`layouts/components-instance-scale.json` strict PASS。
- 设计器 auto=2：`ScaleCard`/`TplScaleCard`/`InnerCard`/`OuterCard`、非 panel 包装 `WrapBtn`/`WrapTabs`、导出 fixture `build/<config>/Temp/selftest_cr16001_scale_export.json`；新增 28 项 `cr16001:` 断言。
- 设计器 auto=3：`ScaleCard`（2×，红 body 捕获 200×100）、`TplScaleCard`（t=2，绿 body 200×100）、`ScaleOuter/ScaleInner`（嵌套蓝 body 240×120）；输出 `preview component scale 2x OK`、`preview component template t=2 OK`、`preview nested component scale OK`；`Temp/preview_scale_card.bmp` 可作像素取证。
- 视觉验收建议工程：`Temp/Comp_Part testing.csd`（组件实例缩放/嵌套/子树控件与普通容器对照）。

## 28. 通用回归清单

> 原 27.1/27.2 顺延为 28.1/28.2；历史文档中的“27.1/27.2”指旧版本编号。

- [ ] 按第 1~26 节抽测：ContextMenu 目标右键/菜单项事件、WinFrame 内部控件、Dialog/Popup/ConfirmPopup 打开/关闭、ScrollBar 位置事件均正常。
- [ ] 组件实例与嵌套组件部件按第 27 节抽测：同一 B 实例四颗按钮独立覆盖、两个 B 实例互不影响、保存重开/预览/导出保持；新增 11 类叶 part 与 Button alignment 按 §27.10 抽测，导出 JSON 通过 `validate_layout --strict`。
- [ ] 保存 `.csd` → 关闭 → 重新打开 → 预览，控件、属性、链接、事件均保留。
- [ ] 设计画布选中、拖动、缩放、层级调整正常；弹层/WinFrame 可点选。
- [ ] 隐藏/禁用状态下不响应交互；恢复后正常。
- [ ] 窗口缩放后布局、Splitter、弹层位置正确。
- [ ] 导出 JSON 通过 `validate_layout --strict`。
- [ ] 导出 C/C++ 工程可编译；按钮打开弹窗/窗体、确认/取消、Splitter/ScrollBar 事件正常。
- [ ] `designer.log` / Console 无异常；`[Events]` 日志与绑定一致。

### 28.1 事件注册表补全状态

- [x] **Dialog / Popup / ConfirmPopup 事件页**：事件表已补 `onConfirm` / `onCancel` / `onClose`（引擎 `confirm` / `cancel` / `close`）；事件页/预览/导出链路可用。
- [x] **ScrollBar 事件名对齐**：事件页已改为 `onPositionChanged`（引擎 `position-changed`）；`onValueChanged` 不再用于 ScrollBar。
- [x] **TabControl 事件页**：事件表已补 `onTabChange`（引擎 `tab-changed`）。
- [x] **Animation 事件页（设计器侧）**：事件表已补 `onAnimationEnded`（引擎 `animation-ended`），预览通过 `SetCallback` 可触发。
- [x] **Animation 导出注册（引擎）**：CR20261209001 已交付；`LayoutParser::parseAnimation` 已绑定 `events.onAnimationEnded`，导出布局/ handler 复验通过。

> 详细记录见 `Temp/设计器事件表待补_2026-12.md`。

### 28.2 Slider 圆形滑块（已交付）

- 引擎 **CR20261209002** 已交付：`thumb-shape=square|circle`（默认 `square`），JSON 支持 `thumb.shape` 与扁平 `thumb-shape`，嵌套优先。
- `circle` 取 thumb 短边保持正圆，非等比缩放不变椭圆；命中仍用 `thumbR` 包围盒；缓存三角网格，拖拽不重建。
- 当前引擎仍无独立 `thumb-pressed`，按压沿用 hover（按评审确认）；测试按交付 DLL 验收。


## 29. 设计 21 工程模式 / 外部监控 / 代码编辑器 / 退出确认（阶段 2）

> 适用：C/C++ 工程模式（`.cdproj`）与旧 `.csd` 兼容模式；详细设计见 `design/21_工程概念与事件回调源码分离及代码编辑器设计.md`，阶段 2 集成证据见 `Temp/design21_stage2_integration_report.md`。

### 29.1 工程新建与起始控件

- [ ] 文件 → 新建工程选择题型（C / C++，创建后固定）、工程名与父目录；目标目录非空拒绝，取消/失败不破坏当前工程。
- [ ] 新工程初始 `ui/main.csd` 含最小起始 `label_1`（无事件绑定/回调入口/action）；viewport 背景默认白 `#FFFFFFFF`（加载后画布与创建前白底一致）；骨架含 `build_debug.bat`/`build_release.bat`（CRLF 纯 ASCII，`--config Debug/Release`，含空格/中文工程名可实际 configure/build/run，另存为保留）；派生 `layout.json` 通过 `validate_layout --strict`；仅用工程目录 + `sdk/` + `assets/` clean CMake configure/build/run 可启动（`--frames 30` exit 0），不再因空 `controls` 退出 1。
- [ ] 工程名允许内部 ASCII 空格（如 `My Project`/`中文 工程`），拒绝首尾空白、控制字符、路径非法字符与 Windows 保留设备名（含 `CON .txt`）；CMake `project()`/`OUTPUT_NAME` 与 SaveAs 重写支持含空格工程名。
- [ ] 旧 `.csd` 打开保留兼容模式；显式“转换为 C/C++ 工程”保留旧函数体/include、旧文件字节不变；转换对话框默认工程名取旧文件名 stem（空则画布标题/`MyProject`），用户可修改；工程模式菜单旧单文件导出被拦截并提示（阶段 4 按清单语言正式导出/构建）。

### 29.2 源码分离、回调入口与生成胶水

- [ ] 新增事件/Tooltip 绑定按 `metadata.callbackEntries` 定位，默认只在 `src/events.c(pp)` 末尾追加缺失函数桩；保留用户既有字节/BOM/换行；删除最后绑定空桩精确清理，被其他源码引用/非空/用户注释时保留。
- [ ] 删除默认桩撤销/重做按文件分组基线恢复/再删除，外部修改时只恢复 `.csd` 并提示 broken；工程切换/新建/转换/另存后置失败完整回滚。
- [ ] 生成胶水/派生布局受 `GeneratedFileGuard` 保护：用户修改生成物不静默覆盖；派生 `layout.json` 纯标准布局（无 metadata 等设计器字段）、重复控件 id 阻断、strict PASS。
- [ ] 删除 ContextMenu/StatusBar item 或菜单项绑定后，handler 输入框自动回填可用建议名（可直接再次绑定同 handler）；空名/非法标识符/重名/工程回调准备失败分别给出明确提示，不将空名误报为“已存在”。
- [ ] `SaveProjectAsDocument` 复制工程后副本 `CMakeLists.txt` 的 `project()`/`OUTPUT_NAME` 更新为新工程名；源工程不变；自定义 CMake 无匹配不阻断；旧工程仍可构建。

### 29.3 外部修改监控与冲突

- [ ] 第三方编辑器保存已打开且无本地修改文件：约 500ms 轮询/250ms 去抖后弹合并提示；选择“全部重新加载”更新缓冲/基线/清脏；选择“保留本地”保持旧缓冲并标记外部已变更，后续保存弹出覆盖/重新加载/取消确认。
- [ ] 已打开且有本地未保存修改时外部保存：提示明确重载会放弃本地修改；保留本地后保存前磁盘 hash 冲突校验阻止覆盖；覆盖保存/重新加载/取消三分支正确。
- [ ] 隐藏代码编辑器期间第三方外部修改：隐藏时不弹模态；重新显示后提示重载/保留，不得用旧缓冲静默覆盖新内容；保存前 hash 校验兜底。
- [ ] 设计器自身写源码（新增绑定追加默认桩、删除绑定删除默认桩、撤销/重做恢复或删除桩）：干净代码编辑器缓冲（可见或隐藏）静默自动同步磁盘内容，不弹“外部变更”提示、不置 pending/externalChanged；watcher 基线同步无自触发；有未保存本地修改时不覆盖本地缓冲，走外部变更/保存冲突保护。
- [ ] 未打开文件外部删除函数/改签名：状态栏/日志提示回调入口 broken（不自动迁移、不强制模态），保存/重建被阻断；恢复后 broken 清除。
- [ ] 文件外部删除/新建/中文路径/多文件同时变化：磁盘删除已打开文件后选择“全部重新加载”会直接关闭对应标签（不再保留已不存在文件的标签）；选择“保留本地”则保持本地缓冲并标记外部已变更，之后保存冲突确认中选择“重新加载”也会关闭该标签；新建后文件树刷新；多文件合并为一个提示。
- [ ] 受管生成文件（非 `build/generated` 默认输出）被外部修改：立即标记 `ownership=user`、解除只读、停止自动覆盖；`build/generated` 仍由生成/保存时 guard 冲突检测保护。

### 29.4 多文件代码编辑器（纯文本阶段 2）

- [ ] 同时打开/切换/编辑/保存工程内多个 `.c/.cpp/.h/.hpp`：独立缓冲、脏状态、BOM/CRLF/CR 规范化与保存还原、只读/受管保护（含 Del 缺口应用层拦截）、大文件 >2MB 拒绝。
- [ ] 文件树/多标签/“打开文件…”/事件面板“代码”跳转定位回调/外部编辑器打开；关闭标签/返回画布 dirty 确认（保存/放弃/取消）。工程树懒加载初始全部收起，展开目录时按需加载直接子节点（占位子节点保证箭头，已加载目录折叠再展开不重复，watcher 刷新保留展开路径）。
- [ ] 主界面集成工作区：左侧边栏“工程/工具/控件/资源”页签含工程树（打开工程自动刷新节点）；中央使用引擎 `TabControl`（`workspaceTabs`，高 40px），“画布”为索引 0，源码文件为独立页签（dirty `*`），每个文件页签通过引擎原生 `trailingControl`（`TabSetTabTrailingControl` + `TabSetTabTrailingInteractive=true`）在尾部放置关闭按钮（不再使用宿主覆盖层/标题全角空格预留；按钮从 bench 摘除后挂槽，关闭/重排/重开时按索引重挂；点击关闭按钮不误切页签；按钮无边框、normal 背景与所在页签一致、hover/pressed 可见、`×` 为 caption 字形 14 号）；多文件页签总宽超出工作区时引擎显示 5px 内缘悬浮滚动条（CR20261223003：Top 下缘/Bottom 上缘/Left 右缘/Right 左缘直角矩形，默认隐藏，悬停整个页签条/滚轮/拖动显示、拖动移出保持、离开/取消隐藏；隐藏不改 5px 命中带/优先级），点页签/键盘/程序化/增删/关闭/重排/resize 自动 ensure-visible 当前页签，手动滚动可暂时滚出当前页，关闭末页后尾槽重挂且当前页完整可见；`.csd`/导出导入递归保留 `tabs[].trailingControl`，派生布局重复 id 校验覆盖该槽；脏文件关闭弹“保存并关闭 / 放弃修改 / 取消”确认；关闭当前页签自动切相邻页/画布；中央不放置保存/全部保存/关闭标签/外部打开/刷新文件树/返回画布等源文件按钮；真实点击页签切换画布/编辑页、编辑区文本输入通过主界面事件路由；编辑页激活时画布工具栏/组件条/滚动条隐藏且画布子视口不渲染；owner 弹窗（退出确认等）ESC/键盘仍可用。
- [ ] 页签视觉/颜色键（CR20261223003）：选中页签不再绘制 3px 指示条，由 `tab-selected-background` + `selected-text` 区分，选中同时 hover 仍保持选中态；设计器暗色主题拆分为 `--ds-tab-hover:#2F3644` / `--ds-tab-selected:#3D4C63`（常态 `#252B35` < 悬停 < 选中，三者像素明确不同；`tab-control:hover` 不覆盖回旧同色），主界面文件页签关闭按钮 normal 背景随激活/常态页签同步；属性面板行使用 `tab-scrollbar-thumb-color`/“滚动条滑块色”（`kTabScrollbarThumbColor`），旧 `tab-indicator-color` 不存在于活跃设计器/引擎交付面（历史记录/迁移脚本仅保留追溯），旧 `.csd` 一次性脚本清理且设计器运行时不兼容/不迁移旧色。
- [ ] 焦点环输入来源（CR20261223002 默认口径）：`show-focus-ring=true` 且 `focus-ring-always-visible=false`（默认）时鼠标/指针点击聚焦不显示焦点环，键盘 Tab/Shift+Tab/方向键等导航显示，键盘聚焦后再鼠标点击隐藏；`show-focus-ring=false` 永不显示；显式 `focus-ring-always-visible=true` 恢复鼠标/键盘均常显（运行期属性切换即时生效；旧布局依赖旧常显需显式设置 true）。
- [ ] 阶段 3 已切换原生 `code-editor`（语法高亮/行号 gutter/当前行，见 §29.8）；查找替换/自动缩进/括号匹配仍后置；撤销/重做与 Tab/Shift+Tab 空格制表位缩进已随引擎 CR20261226001/CR20261226002 交付并接入（多页签独立历史、焦点/菜单路由、`tab-width` 选项）；Ctrl+S / Ctrl+Shift+S 保存；编辑器可见时主窗口 F5/Ctrl+J 不穿透画布，Ctrl+Z/Y/Ctrl+Shift+Z 按焦点路由到文本控件/活动代码文档/画布；模态对话框关闭后释放残留输入焦点（`DialogFocus`）避免隐藏输入框拦截撤销/重做。
- [ ] 代码编辑器打开时窗口标题未保存 `*` 正确；工程切换/打开/新建/转换/另存/拖入前未保存内容确认（新建/打开/最近/拖入同时检查工程/布局 `m_dirty` 与编辑器源文件/虚拟文档；工程另存为/转换仅检查编辑器源文件/虚拟文档）；退出时未保存内容确认。

### 29.5 主窗口/OS 退出确认

- [ ] 主窗口 X（WM_CLOSE）/菜单退出：无未保存内容直接退出；若工程/布局 `m_dirty` 或代码编辑器有未保存真实源文件/虚拟文档，弹应用内确认，分类列出 `[工程/布局] <工程名>` 与脏页签/虚拟文档标题，支持“保存全部并退出 / 放弃修改并退出 / 取消”；ESC 等同取消；点击外部不关闭；仅画布/工程脏（编辑器无脏页签）同样弹确认。
- [ ] “保存全部并退出”顺序保存：先保存画布/工程（工程模式写布局/清单/生成物，旧 `.csd` 未保存过走另存为；取消另存报“已取消保存”不退出），再保存全部源文件并应用虚拟文档；虚拟文档应用后若再次改动画布则补存画布/工程；任何失败/生成物冲突/仍有未保存内容不退出，恢复确认框显示错误；画布保存触发已打开脏布局/清单页签外部变更提示、或 SaveAll 触发冲突/外部提示时，退出确认先隐藏/挂起，仅显示 CodeEditor 提示（单模态不叠加）；ESC 不误关下层；解决后无脏自动退出，有脏恢复退出确认并刷新错误/列表；取消保持缓冲/脏状态与主循环。
- [ ] 放弃并退出不写盘（画布/工程 dirty 与编辑器缓冲均保留且磁盘布局/源文件不变）；正常退出析构顺序先释放 CanvasPane/CodeEditor/Preview 再 `m_ui->Shutdown()`；`auto=4/5/6/7` Debug/Release 真实主循环探针通过。

### 29.6 视觉验收修复（2026-12-21）

- [ ] 新建 C/C++ 工程后画布背景为白（初始 `.csd` `viewport.background=#FFFFFFFF`），与创建前设计器画布一致。
- [ ] 设计器所有程序化对话框/弹窗（工程/画布尺寸/资源/退出确认/删除确认/消息/表达式/组件部件/组件创建/画布设置/槽管理/主题变量/主题管理/文本编辑器/代码编辑器及确认/外部变更/保存冲突）字体统一为 `harmonyos-sans-sc-regular`，基础字号 16（槽/主题/变量等大型对话框 18）；暗色基线对话框面板底色 `#252B35`，明亮极光设计器主题使用调色板浅色对话框底色。
- [ ] 上述对话框/弹窗按钮（引擎内建 confirm/cancel 与自建按钮）按当前设计器调色板显式设置四态：暗色基线背景 normal `#2D3440` / hover `#4C8DFF` / pressed `#3B73D1` / disabled `#2B3038`，明亮极光主题 normal `#EEF7FF` / hover `#2563EB` / pressed `#1D4ED8` / disabled `#E2ECF8`，边框与文字同步可见；显式写入控件，不等待主题文件热加载。
- [ ] 新建工程目录包含可双击运行的 `build_debug.bat`/`build_release.bat`（`--config Debug/Release`，通配打印实际 exe 路径；Debug 有控制台、Release GUI）；工程另存为保留脚本。
- [ ] 转换旧 `.csd` 时工程名默认取旧 `.csd` 文件名去扩展名（如 `old.csd` → `old`），用户可在对话框修改；不再默认 `ConvertedProject`。
- [ ] 工程名允许内部空格（`My Project`、`中文 工程`），非法输入给出明确原因；中文/空格工程名可完成新建、SaveAs、CMake configure/build/run。
- [ ] 左侧边栏 `toolboxTabs` 四页签内容区统一 `content-padding.top=6`（页签条高 44，下方留 6px，页面内容从 y=50 开始）；`edToolSearch` 页内 `top=0`、`tvToolbox` `top=50`（搜索框与工具树间隔 6px）；工程/控件/资源 TreeView/ListView 同起点，后续如需逐个调整 TreeView 留白再按页处理。
- [ ] 属性面板普通控件“控件 id（代码引用）”固定在类型标识下方置顶常显，不随“常规”组折叠隐藏；多选或槽位属性编辑时仍不显示 id 重命名行；组件实例原有置顶 id 行不变。

### 29.7 阶段 2 自动命令（供回归）

```bat
cmake --build build\sdl3 --config Debug
cmake --build build\sdl3 --config Release
build\sdl3\Debug\CornerstoneDesigner.exe auto=2
build\sdl3\Debug\CornerstoneDesigner.exe --startup-hidden auto=4
build\sdl3\Debug\CornerstoneDesigner.exe --startup-hidden auto=5
build\sdl3\Debug\CornerstoneDesigner.exe --startup-hidden auto=6
build\sdl3\Debug\CornerstoneDesigner.exe --startup-hidden auto=7
```

- 预期：`auto=2` `[SELFTEST-IO] pass=1736 fail=0`（阶段 2 基线 1220 + CR20261220001 新增 3 项 + 视觉验收修复新增 21 项 + 事件面板删除重绑修复新增 3 项 + 主界面工作区集成与 TabControl 页签化新增 21 项 + CR20261223001/CR20261223002 原生 trailingControl/多文件溢出与重复 id 校验新增 6 项 + CR20261223003 颜色键/主题三态新增 3 项 + 属性面板置顶 id 行新增 2 项 + CR20261224001 原生 `code-editor` 属性/主题/语法高亮像素/`SetText` 重提新增 7 项 + CR20261224002 响应式主题刷新 1 项 + JSON 编辑器原生类型/JSON 颜色/主题刷新 3 项 + 2026-12-25 代码编辑工作区 6 项改进新增 31 项 + 首轮独立检视返修新增 5 项（隐藏态 Tick 重排/矩形恢复状态行保持隐藏 2 项、树选二进制文件错误同步全局状态栏 1 项、树夹具检查 2 项）+ 第二轮文档检视返修新增 2 项（CodeEditor 事件面板列出并绑定 `onTextChanged`）+ 第五轮代码检视返修新增 9 项（工程保存自写同步 watcher/已打开布局与清单干净页签 4 项；页签关闭确认被保存冲突抑制后删除文件重载不复活陈旧确认框 5 项）+ 第六轮代码检视返修新增 21 项（生成物冲突分支自写同步与夹具恢复 7 项；关闭确认冲突解决后覆盖保存/存在文件重新加载/窗口关闭确认无陈旧恢复 14 项） + 2026-12-25 视觉验收 3 项修复（工程树懒加载净 +2；大文件打开/内容/延迟/关闭 +4） + 2026-12-26 CR20261225001 引擎修复集成（大文件断言改为可编辑打开/`RevealSymbol`/切页签光标恢复/全选清选/关闭，净 +3）+ 2026-12-27 代码编辑器撤销/重做与 Tab 缩进接入（19 项：多页签历史快照/独立撤销重做/焦点 EditInfo/Tab/Shift+Tab/配置 `tab-width`/只读拒绝）+ 首轮独立检视返修（9 项：Tab 越界回退默认、只读已有历史拒绝撤销并恢复、`SetText` 清历史、虚拟文档保存保留历史、窗口关闭放弃仅回滚脏页且保留活动干净页历史/清活动脏页历史、对话框 Esc 清残留焦点）+ 第二轮独立复检返修（9 项：ColorPicker ESC/Return 关闭与 DialogFocus 归属/外部焦点不误标、槽 PropHide 焦点清除等）+ 第三轮独立复检返修（4 项：JSON `prop_color` 登记且退役静态颜色行始终隐藏、子视口 ColorPicker 登记/弹窗打开隐藏 hex/ESC 关闭 stale 路由）+ CR20261227001 中文 Tab 显示列回归（3 项：`"中"` Tab 补 2 空格至显示列 4、`"中文"` 制表位补 4 空格、`"中x"` 单行选区替换 2 空格并清选区）；1290→**1411**；后续增量 #745 +175→**1586**、#748 +62→**1648**、#788 +58→**1706**、#789 +5→**1711**（4 个主题文件全控件覆盖 4 项 + CodeEditor 亮/暗主题切换 1 项）；#790 +9→**1720**（4 个主题文件视觉契约 4 项 + 运行时 Tree 调色板/EditBox 内边距/滚动条厚度与配色/ColorPicker 关闭态与弹窗补主题/ComboBox 选中底色与下拉滚动条 5 项）；#791 +16→**1736**（CR20261230001~004/31001 集成：4 项视觉契约扩充 NumericUpDown 7 色键/设计器 scroll-bar thickness 8 + 运行时断言改新引擎行为并新增 NUD 7 色 1 项 + D7 内嵌滚动条组默认折叠/字段行类型/颜色读回/厚度写回/回放/单对象导出/保存重载/重置默认值清除 15 项；保留 B2 退出夹具））；`auto=4` **98/0**（原 71 项双脏确认/取消/保存全部并写入磁盘 + 16 项首轮 App 层焦点路由：文本焦点菜单可用态/合成 Ctrl+Z 不误撤画布/菜单撤销路由文本/对话框 Esc 释放焦点/编辑器点击聚焦与隐藏 Stale 焦点/隐藏编辑器 Ctrl+Z 路由画布/Ctrl+Shift+Y 忽略/Ctrl+Shift+Z 重做/重开保留脏态 + 5 项二轮 ColorPicker 弹窗打开/ESC 隐藏 hex 焦点/路由画布/Ctrl+Y 菜单恢复 + 6 项三轮子视口 ColorPicker 创建/坐标映射/弹窗隐藏 hex 路由/菜单恢复）、`auto=5` 23/0（双脏放弃不写盘且保留脏状态/布局磁盘不变）、`auto=6` 47/0、`auto=7` 17/0（仅工程/布局脏确认/取消/保存退出）；Project 探针 `pass=129 fail=0`；Debug/Release 均零警告构建、auto=1（含 `OPTIONS-OK` 且非法 `tabWidth` 0/17/字符串回退默认）/3 回归通过、clean smoke/strict 通过。
- 发布打包：`build_scripts\make_release.bat` 产物 `release/` 须包含 `tools/validate_layout.exe`、`tools/PropertyNames.h`、`tools/schema/*` 与 `schema/part-types.schema.json`；脱离源码树运行 `CornerstoneDesigner.exe auto=2` 与 `tools/validate_layout.exe --strict main_layout.json` 通过。

### 29.8 阶段 3 语法高亮与原生 code-editor（CR20261224001）

- [ ] 代码编辑区为引擎原生 `code-editor`（`EditAreaHandle().GetType()=="code-editor"`）：固定不换行、无 placeholder/word-wrap/auto-scroll；字体 `maplemono-nf-cn-regular` 16、`line-height=22`、滚动条主条厚 8（与设计器统一，2026-12-30 由 12 调整；2027-01-01 起经 GetPtr `scroll-bar`/`h-scroll-bar` 设置 `thickness` 并应用主题，旧顶层 `scrollbar-thickness` 已移除）；内部边距 8/6（`margin-left/top/right/bottom`）；显式 `show-line-numbers=true`/`current-line-highlight=true`、gutter `width=0/min=48/padding=8/border-width=1`；暗色主题背景 `#171B22`/文字 `#DCE5F2`/边框 `#3C4655`、gutter 背景 `#1B1F27`/文字 `#9AA7B8`/边线 `#3C4655`、当前行 `#212B3A`、选区 `#2A4A7A`；明亮主题背景 `#FFFFFF`/文字 `#0B1F3A`/边框 `#B9D9FA`、gutter 背景 `#F4FAFF`/文字 `#6B7F99`/边线 `#CFE6FA`、当前行 `#EAF4FF`、选区 `#C7E0FF`；`layouts/designer_theme.json` 与 `layouts/designer_theme_light.json` 的 `code-editor` 规则分别映射暗/亮值，切换主题时同步切换语法高亮并重刷当前文件。
- [ ] 主题全控件覆盖：`themes/theme_light.json`、`themes/theme_dark.json` 与 `layouts/designer_theme_light.json`、`layouts/designer_theme.json` 均含全部控件类型基础规则（`panel`、`label`、`button`、`check-box`、`edit-box`、`text-area`、`combo-box`、`numeric-up-down`、`color-picker`、`code-editor`、`progress-bar`、`slider`、`scroll-bar`、`list-view`、`tree-view`、`tab-control`、`menu-bar`、`menu-panel`、`popup`、`confirm-popup`、`dialog`、`context-menu`、`status-bar`、`splitter`、`win-frame`、`shape`、`image`、`animation`）及主要状态规则；`auto=2` 校验模板/设计器主题覆盖与 CodeEditor 亮/暗切换后恢复。视觉契约：4 个主题文件 `color-picker` 必须透明无框（`transparent:true`/`border-visible:false`，禁用态无背景/边框）、`edit-box` 垂直 `content-padding` 首值为 0、`scroll-bar.thumb` 与 `splitter.line` 解析色不同、亮色 `combo-box.item-selected` 不等于主色、设计器明亮 `tree-view` hover/selected 解析为 `#EAF6FF`/`#C9E8FF`；主题检查同时校验 `numeric-up-down` 7 色键齐全与设计器双主题 `scroll-bar.thickness=8`；运行时亮色设计器主题校验工程树/工具树/控件树/属性树/事件页菜单事件树统一调色板、动态 EditBox 内边距 top/bottom 0、画布滚动条/CodeEditor 主条厚度 8 且滑块色等于 `Palette::ScrollThumb` 并区别于 Splitter、动态 NumericUpDown 7 色应用、ColorPicker 关闭态透明无框且首次打开弹窗暗底像素归零（无轮询补刷）、ComboBox 选中底色与打开后的下拉滚动条轨道/滑块为调色板色且主条 8px；D7 通用内嵌滚动条行：默认折叠、主条 thickness+4 色/横条 4 色 ColorPicker、颜色/厚度写回模型与受管控件、applyModelToEngine 回放、导出单对象（5 键/横条 4 键、无 scrollbar-thickness）与保存重载恢复、part-scroll-bar 过滤。2027-01-01 起项目双模板与设计器双主题同源调色板（通用规则映射为项目变量命名，保留 `panel.card`/`button.primary`/`button.secondary`/`button.danger` 语义类与 `#root` 窗体底色；亮/暗 49/47 变量、65 条样式），`Temp/verify_theme_templates.py` 校验引用解析与引擎 GetColor 应用结果。
- [ ] 可加载样式定义 JSON v1（`CodeSyntax::CppStyleDefsJson(light)` / `JsonStyleDefsJson(light)` / `StyleDefsJson(lang, light)`）：亮色 `name=cpp-light`/`json-light`、暗色 `name=cpp-dark`/`json-dark`，各含 8/6 个命名样式仅 foreground；`EnsureUi` 按当前设计器主题调用 `CodeEditorLoadStyleDefs` 成功；主题切换后 `RefreshThemePalette` 以 `m_syntaxLanguage=-1` 触发重载；缺失/移除定义时命名 span 回退 `foreground` 基础文字色（当前主题 `CodeEditorText()`）。
- [ ] C/C++ 词法分析器（`CodeSyntax::HighlightCpp`）：输出有序、不重叠、UTF-8 字节偏移 span（注释/预处理/字符串/字符/关键字/类型/函数名/数字）；覆盖反斜杠续行预处理、跨行块注释后的行首预处理（含注释后同一行 `#`）、普通/带前缀/原始字符串转义、数字进制/分隔符/浮点、UTF-8 中文/emoji、非法/未闭合输入不越界。
- [ ] 文本路径：`ApplyTextToEditor`（打开/切换/`SetText`/外部重载/只读回滚）后重提整份 span；`text-changed` 输入路径在引擎清空 span 后重提；无文件/关闭工程清空 span；样式提交失败不改变文本/选区/光标/滚动/只读。
- [ ] 自动像素回归（`auto=2`）：`src/main.c` 捕获 `code-editor` 的背景/正文/gutter 与 7 类 token 颜色均出现（comment/preproc/keyword/type/function/number/string），gutter 背景与行号文字出现；`SetText` 追加注释后高亮重新出现且恢复原文后 clean；`RefreshResponsiveTheme` 主题重应用后语法 span 与缓冲文本仍保持（CR20261224002 引擎修复后无需清理规避）；临时应用明亮设计器主题后捕获浅色背景/gutter 与亮色 token（`#1D4ED8` 关键字、`#5C7699` 注释、`#0F766E` 类型、`#0B1F3A` 正文），再恢复暗色主题验证背景 `#171B22` 与暗色 token 计数。
- [ ] 窗口 resize 行为（CR20261224002）：resize 主窗口（或触发主题响应式重应用）不得使 `code-editor` 语法着色退化为单色，且不得把键盘编辑后的文本回退到上次程序设置值；引擎已按方案 A 修复（`recordExplicitString` 排除 `kTextContent`、`captureExplicitFromJson` 移顶层 `text`、`replayExplicit` 非颜色跳过；DLL `53e68bd0…`，三后端专项 107/107、全量回归 119 OK/0 FAILED），设计器已移除正文 `text-content` 清理规避（不再在 resize/主题重载前调用 `PrepareThemeReapply`/`ClearThemeOverrides`；`Temp/codeeditor_probe` 无清理下 `ApplyTheme`/真实 `SetWindowSize`/二次 resize 像素通过），仅保留 `CodeEditor::Tick` 恢复关闭按钮无边框；`auto=2` 响应式主题刷新/JSON 编辑器主题刷新断言不执行清理仍保持文本与 span。
- [ ] 启动窗口几何（2027-01-01）：正常退出时 `designer_settings.json` 保存 `windowWidth`/`windowHeight`（正常客户区尺寸）与 `windowMaximized`；下次启动恢复上次正常尺寸与最大化状态；若保存尺寸超过当前显示器可用工作区（SDL `GetDisplayUsableBounds`，回退 `GetDisplayBounds`）则先将正常尺寸收口到可用区并最大化；普通尺寸（如 1000×700）重启保持原尺寸且 `root` 同步。隔离副本探针已验证（`Temp/window_geometry_probe.log`）：1000×700 恢复、高 DPI 中间尺寸 2500×1800 正常恢复、3500×2200 超出可用区收口（扣除窗口边框）并最大化、取消最大化后窗口位置在可用区内、最大化状态保持、普通态 resize 后最大化退出保留最新正常尺寸、普通态 resize 后正常退出保存最新尺寸、极小 10×10 收口到 320×240、单维非法逐维默认、非法设置类型不阻塞启动、`--startup-hidden` 路径正常。`auto` 回归模式（`auto>0`）固定默认 1920×1080 非最大化窗口基线（跳过创建期 Win32 工作区收口与 `applyStartupWindowGeometry()`）且不应用/写回用户保存几何（`setAutoModeHint`；设置文件仍按 `AutoSettingsRestore` 恢复字节），避免最大化窗口等用户设置导致 `auto=2` 坐标断言偏移。
- [ ] JSON 语法着色（虚拟文档）：原始 JSON（布局/控件）、主题 JSON、槽 JSON、组件实例属性、组件属性 JSON 均在中央工作区代码编辑器页签中打开并按 JSON/JSONC 着色（暗色基线：键 `#9CDCFE`/字符串 `#CE9178`/数字 `#B5CEA8`/字面量 `true|false|null` `#569CD6`/标点 `#9AA7B8`/注释 `#6A9955`；明亮主题 `json-light`：键 `#1D4ED8`/字符串 `#B45309`/数字 `#047857`/字面量 `#7C3AED`/标点 `#52627A`/注释 `#5C7699`）；保存（Ctrl+S）调用对应应用回调，失败时保留脏状态与输入；legacy handler 代码虚拟页签按 C/C++ 着色；主题重应用后 JSON 高亮与文本保持；不再使用独立 `TextEditorDialog` 编辑窗。
- [ ] 词法边界（`Temp/codesyntax_probe.cpp` 57/0）：JSON 键/字符串转义、数字（负号/小数/指数）、`true/false/null`、标点、`//` 与 `/* */` 注释、UTF-8 键/值、键与冒号间换行、未闭合字符串/注释不越界；`LanguageForPath` 识别 `.json/.jsonc/.csd/.cdproj`。
- [ ] 保留范围：多标签/独立缓冲/脏标/保存/外部变更/保存冲突/只读/受管/IME 文本提交/缩放/主界面工作区 TabControl 原生关闭槽（各页签独立撤销重做历史与 Tab/Shift+Tab 空格制表位缩进已接入）；自动缩进、括号匹配、查找替换仍后置；`TextArea` 默认 `tab-indent=false`/`CodeEditor` 默认 `true`、`tab-width` 默认 4（1..16 可配置），撤销/重做覆盖 EditBox 层统一历史（CR20261226001/CR20261226002 已交付）；`App` 按 `GetFocusedEditInfo` 路由快捷键/菜单：可见只读/不可编辑/禁用文本控件不误撤画布且不操作，控件不可见/已关闭对话框残留/隐藏 hex/隐藏编辑页按无文本焦点处理（回到活动文档/画布路由）。
- [ ] 大文本选区/光标快速路径（CR20261225001 已闭环）：引擎交付方案 A（DLL `23b9588f…`；`EditBox::updateTextOffset` 虚化 + `CodeEditor` 空覆写），设计器检视通过（`Temp/CR20261225001_引擎代码检视意见.md`）并移除 `CanRestoreEditorCursor` 预算、`m_cursorDeferred*`/`ClearDeferredCursorState`/`IsDeferredCursorFor`/`TryResolveDeferredCursor` 及延迟只读/状态提示；`SetEditorCursor` 直接 `EditBoxSetSelection`，大文件打开、切页签、`RevealSymbol`、`Ctrl+A`/全选、清选区均快速且不改文本/span/滚动/焦点、不触发 `text-changed`；用户手册 §6.5 与 `appendix-g` 已移除大文件提示和 `Ctrl+A` 限制；`auto=2` 大 JSON 断言升级为可编辑打开 + `RevealSymbol` + 切页签光标恢复 + 全选/清选区 + 关闭（计数净 +3）。
- [ ] 引擎代码检视记录：`Temp/CR20261224001_引擎代码检视意见.md`（通过，无阻塞项）；非阻塞观察：`CodeEditor::ceDrawGutter` gutter 背景/边线按 drawRect 全高绘制，未裁剪到 `[margin.top, textBottom]`，仅影响上下 margin 区像素，不影响功能/联调。

### 29.9 工程文件全量编辑 / 工作区虚拟文档 / 显示选项 / CodeEditor 工具项（2026-12-25）

- [ ] 统一文本撤销/重做与 Tab 缩进（CR20261226001/CR20261226002）：代码编辑器默认 `tab-indent=true`，Tab 补空格到下一制表位、Shift+Tab 退一级（多行选区逐行处理），不插入/展开字面 `\t`；`Ctrl+Tab`/`Ctrl+Shift+Tab` 保留焦点导航；普通表单 TextArea 默认 `tab-indent=false`，Tab 仍切焦点。`CodeEditorOptions.tabWidth` 默认 4、范围 1..16，选项弹窗“缩进宽度”与 `designer_settings.json` `codeEditor.tabWidth` 往返并即时应用到原生控件。各文件/虚拟页签切换后恢复独立撤销/重做历史与光标；`SetText`/磁盘重载/回滚/恢复、只读/受管文件拒绝编辑与撤销重做，保存不清空历史。`Ctrl+Z/Y/Ctrl+Shift+Z` 与“编辑→撤销/重做”按焦点文本控件→活动代码文档→画布路由；可见焦点为 EditBox 系（只读/不可编辑/禁用）时不误撤画布且不操作，控件不可见/已关闭对话框残留/隐藏 hex/隐藏编辑页按无文本焦点处理，菜单启用态与当前目标一致；`auto=1` 另验证设置 `tabWidth=8` 往返与非法值 0/17/字符串回退默认；`auto=2` 覆盖编辑器输入/切页签历史恢复/撤销重做/只读拒绝（含已有历史）、`SetText`/虚拟文档保存/窗口关闭放弃回滚历史边界、Tab 缩进与 `tabWidth` 应用、对话框 Esc 焦点收口、ColorPicker ESC/Return 弹窗关闭隐藏 hex 焦点、DialogFocus 输入归属（外部 EditBox 不误标/所属输入清除）与槽弹窗 PropHide 焦点清除；`auto=4` 覆盖 App 层菜单态/菜单撤销/合成快捷键/隐藏编辑器焦点/对话框焦点释放/ColorPicker 隐藏 hex 路由画布。模态对话框关闭由 `DialogFocus` 登记输入归属并收口残留 EditBox 焦点（仅焦点确属该对话框才标记并投递 FocusLost），owner UI/JSON 载入/子视口 ColorPicker 弹窗关闭后隐藏 hex EditBox 焦点由 ColorPicker 跟踪在路由层按非文本处理，避免隐藏输入框劫持撤销/重做；第三轮补 JSON `prop_color` 登记/退役静态颜色行刷新隐藏与子视口 ColorPicker 登记/弹窗/ESC 路由断言（auto=2 4 项、auto=4 6 项）。CR20261227001（2026-12-27）：引擎 Tab/Shift+Tab 列宽改为 Unicode 15.0.0 确定性等宽显示列（EAW W/F=2、Mn/Me/Cf=0 优先、ASCII/其余=1、非法字节 1、`\t` 显示列推进；多码点 emoji 按码点求和、不做字形簇）；`auto=2` 新增 3 项中文 Tab 显示列回归断言（当时总 1411/0；当前总计数见 §29.7 与 history #791）。

- [ ] 工程文件树以根目录 `dir:.` 为根展示工程下全部目录/文件（跳过 `.git/.svn/.hg`，上限 20000 节点/24 层）；任意 UTF-8 文本文件（`.c/.cpp/.h/.hpp/.json/.jsonc/.csd/.cdproj/.md/.txt/CMakeLists.txt` 等）可点击打开/编辑/保存；二进制、非 UTF-8、超 2MB 文件打开失败并在状态栏提示且不破坏当前状态；受管生成文件仍只读/可接管；树节点展开/选中与标签标题一致（文件=文件名，虚拟文档=标题）。
- [ ] 外部监控覆盖工程根目录全部文件（跳过 VCS 与 `build.outputDir` 构建输出，仍监控显式回调/受管生成物）；外部新建/删除后文件树自动刷新。
- [ ] 磁盘删除已打开文件：状态栏/提示合并；选择“全部重新加载”关闭对应标签；选择“保留本地”保留缓冲并标记外部变更，后续保存冲突确认选择“重新加载”同样关闭标签（无残留脏标签/保存冲突状态）。
- [ ] 虚拟文档统一走中央工作区 `CodeEditor` 标签（不落盘）：原始 JSON（整布局 `virtual://raw-json/layout` / 选中控件 `virtual://raw-json/control/<id>`）、主题 JSON（`virtual://theme-json`）、槽 JSON（`virtual://slot-json/...`）、组件实例属性（`virtual://instance-props/<id>`）、组件属性（`virtual://component-props/<name>`）、旧 `.csd` 事件/Tooltip 代码（`virtual://handler-code/<handler>`）；代码编辑页可见时 Ctrl+S/Ctrl+Shift+S 或关闭脏虚拟页签选择“保存并关闭”调用 apply 回调（`文件 → 保存` 仅保存工程布局/清单与生成物）；JSON 语法错误/缺少回调体标记等失败时保持页签打开与脏标记，状态栏/全局提示显示错误；原始 JSON/主题 JSON/组件实例属性等模型入口应用成功后清脏并按原逻辑进入撤销栈（组件属性声明等入口按既有规则）；同一 key 重复打开复用页签（干净时刷新文本/标题/语言并限幅光标、滚动归零，脏时保留用户输入）；脏虚拟页签关闭仍提示保存/放弃/取消；虚拟页签不进入 `OpenTabs()`/源文件撤销快照，但 `SaveAll` 会对脏虚拟文档执行 apply；无工程/旧 `.csd` 模式同样可用。
- [ ] 已移除 `CanvasPane` 内 `TextEditorDialog` 类与成员；组件属性/实例属性/原始 JSON/主题 JSON/槽编辑/旧回调编辑入口不再弹出独立编辑窗（槽编辑会先隐藏槽配置窗再打开虚拟页签）；`ThemeVariablesDialog`/`ThemeManagerDialog` 保持存在。
- [ ] 隐藏侧状态行/编辑区稳定：工程打开后处于画布页时，窗口 resize/主题重排/`Layout()`/`Tick()` 后编辑区与状态行仍保持隐藏（引擎 `Label::setCaption`/`setRect` 的 recreate 可能置 visible=true，已在 RefreshStatus/Layout/Tick 兜底）。
- [ ] 画布页点击工程树中二进制/非 UTF-8/超 2MB 文件：不打开标签，错误提示同步到可见全局状态栏（`SetStatusHintNotify`）；CodeEditor 事件面板列出 `onTextChanged` 且可绑定（`kEventSpecs` 含 `code-editor`）；全量文件树、2MB 上限、删除重载关 Tab、选项与工具树 CodeEditor 断言见本节 auto=2 断言记录。
- [ ] `App::refreshExitConfirmText` 退出确认分类列出 `[工程/布局] <ProjectDisplayName>`（`m_dirty`）与真实源文件/虚拟文档标题（`DirtyTabLabels()`）；`App::saveCurrentDocument`/`onExitConfirmSaveAll` 按“工程/布局→编辑器 SaveAll/虚拟文档 apply→再脏补存”执行并在失败/冲突时不退出；`App::confirmDiscardSourceChanges` 对新建/打开/最近/拖入纳入画布脏；`App::shutdown` 释放选项弹窗句柄；FileWatcher 根 `.` 枚举排除目录时不得跳过 `FindNextFileW`。
- [ ] 根 `.` 全量监控下设计器自身写工程文件（`SaveProject` 布局、`SaveProjectDocument` 清单、`RegenerateProjectArtifacts` 生成物/清单/回滚、受管生成物接管保存清单）必须 `NotifySelfWrite` + `NotifyHostWrite`：已打开的干净布局/清单页签静默同步，不误报外部变更/保存冲突；直接编辑 `ui/main.csd`/`.cdproj` 文本不反写画布模型，`文件 → 保存` 以当前画布模型覆盖并在脏页签走冲突保护（手册 §6.5 已说明）。
- [ ] 页签关闭确认（保存并关闭）进入保存冲突被抑制后，若磁盘文件已删除并在冲突框选择“重新加载”：关闭页签同时清除对应关闭确认状态，不得恢复指向已关闭页签的陈旧确认框（`CloseTab` 清理 `m_confirmRel`；auto=2 新增断言）。同类路径：冲突框“覆盖保存”或磁盘仍存在时“重新加载”后页签仍打开且已干净，`RestoreSuppressedConfirm` 必须校验页签存在且 dirty，否则清确认；窗口关闭确认恢复前校验 `AnyDirty()`，已无脏页签则 `CloseConfirm()`，仍有脏页签则 `ShowWindowCloseConfirm()` 刷新列表/计数。
- [ ] `RegenerateProjectArtifacts` 生成物冲突分支改用 `takeoverGeneratedFile` 标记 ownership=user（不写空内容覆盖，规避预检后删除 TOCTOU），并在冲突处理收尾 `notifyProjectFileSelfWrite(manifestPath)`：watcher 无误报、已打开清单干净页签同步磁盘；auto=2 覆盖冲突分支自写同步与夹具恢复。
- [ ] 编辑菜单新增“选项…”（`miOptions`）：对话框提供字体名（6 个引擎字体）、字号 12/14/16/18/20/24、行高 18/20/22/24/26/28（不小于字号）、显示行号、当前行高亮；确定后即时应用到共享编辑控件（真实文件与虚拟文档一致），并持久化到 `designer_settings.json` 的 `codeEditor`（`font`/`fontSize`/`lineHeight`/`showLineNumbers`/`currentLineHighlight`）；再次打开对话框回显当前值；取消不改动。
- [ ] 工具箱基础控件组新增“代码编辑 CodeEditor”（`tCode`，图标 `assets/gen/icons/code-editor.svg`）；搜索 `CodeEditor` 可定位并选中工具树节点；双击/拖拽可放置为 `code-editor` 控件并随布局序列化/导出/导入；`layouts/main_layout.json` 与构建产物 `gen/icons/code-editor.svg` 同步。
- [ ] 自动断言（`auto=2`）：删除重载/保留重载关闭标签；全文件树文件选择与保存；主题 JSON 虚拟文档非法/合法保存应用；组件实例/组件属性虚拟文档；旧 Tooltip 回调虚拟文档与导出；选项菜单项/工具箱 CodeEditor 定位/放置/导出；`CodeEditor::SetOptions` 即时应用与默认恢复。
- [ ] 工程树懒加载（2026-12-25 视觉验收）：初始仅根 `dir:.` 收起（带占位子节点，深层节点不提前挂树/不可见）；展开根只懒加载直接子目录/文件，展开 `dir:src` 后才出现 `file:src/events.c`；watcher 刷新后展开态保留/重新展开可见新文件；`auto=2` 3 项懒加载断言。
- [ ] 用户手册与菜单收口（2026-12-25）：文件菜单不再提供“导出为可编译 C/C++ 项目”（`App` action 同步移除），用户手册不再出现对应导出入口/章节/教程/表格/示例，仅保留导出 JSON/导出项目报告与工程目录 CMake/构建脚本构建；`docs/27-export.html`、`02/05/10/12/32/34/38/appendix-*` 同步，`release/docs` 与 `docs` 一致。
- [ ] 大文件打开回归（2026-12-25 视觉验收，2026-12-26 引擎修复后更新）：2524 行大 JSON 打开不阻塞、内容一致、编辑区可立即编辑（非只读、无“定位光标”提示）；`RevealSymbol("item_1250")` 定位光标/滚动/状态；切到 `src/events.c` 再切回光标恢复；`EditBoxSelectAll`/`ClearSelection` 快速路径；关闭页签正常；`auto=2` 大文件断言共 7 项（夹具/树刷新/打开/RevealSymbol/切页签/全选清选/关闭）。
