// CodeEditor.h
// CornerstoneDesigner
//
// 阶段 1/2/3 C/C++ 多文件代码编辑器（设计 21 §8 / CR20261224001）：
// 嵌入主界面工作区（画布/文件共享标签栏）+ 左侧边栏工程树 + 多标签 + 原生 code-editor 编辑区。
// - 工程文件树显示工程根目录树，可打开/编辑工程内 UTF-8 文本文件（.c/.cpp/.h/.hpp/.json/.csd/.txt 等）；
//   二进制/非 UTF-8/超 2MB 显示错误并保留原状态；保存保留原 BOM/换行风格；
// - 虚拟文档（原始 JSON/主题 JSON/槽 JSON/组件属性等）：同一工作区标签，不落盘，保存时调用 apply 回调；
// - 每文件独立 Buffer（text/savedText/dirty/BOM/换行/光标/滚动/diskHash/撤销重做快照）；
// - 应用层只读保护（SetReadOnlyPaths）：拦截输入/粘贴/Del/程序化写入与保存；
// - 非 UTF-8 与大文件（>2MB）拒绝打开；阶段 3 C/C++ 语法高亮（词法 span）、行号 gutter、当前行高亮；
// - 自动缩进/括号匹配/查找替换等增强后置（撤销重做与 Tab 空格制表位缩进已接入）；
// - 不依赖 Project/SourceTools 模块，仅使用现有 C++ Binding/Control/PropertyNames。
//
// 生命周期契约：CodeEditor 绑定的 UICornerstone 实例必须晚于 CodeEditor 销毁，
// 或在销毁 CodeEditor 前先调用 CloseProject() 且 ui 实例保持存活。
// ~CodeEditor 在 m_ui 仍有效时会隐藏主窗/确认框并解绑全部已注册回调，避免悬垂 this。

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Control.h"
#include "UICornerstone.h"

namespace Designer {

// 代码编辑器显示选项（编辑 → 选项…；designer_settings.json 持久化）
struct CodeEditorOptions {
    static constexpr int kDefaultTabWidth = 4;
    static constexpr int kMinTabWidth = 1;
    static constexpr int kMaxTabWidth = 16;

    std::string fontName = "maplemono-nf-cn-regular";
    int fontSize = 16;
    int lineHeight = 22;
    bool showLineNumbers = true;
    bool currentLineHighlight = true;
    int tabWidth = kDefaultTabWidth;
};

class CodeEditor {
public:
    static constexpr std::size_t kMaxFileBytes = 2u * 1024u * 1024u;   // 单文件 2MB 上限

    CodeEditor();
    ~CodeEditor();
    CodeEditor(const CodeEditor&) = delete;
    CodeEditor& operator=(const CodeEditor&) = delete;

    // 挂载到主界面工作区（CanvasPane::Create 调用）：创建标签栏/编辑器页控件但不激活编辑页。
    bool AttachMainUi(UICornerstone::UICornerstone* ui, std::string& err);
    // 编辑页/画布页切换通知：true=编辑器页可见，false=画布页可见。
    void SetPageChangedNotify(std::function<void(bool editorActive)> pageChangedNotify);
    // 打开工程（重复调用安全）：校验根目录/源码根，复用主界面工作区控件；
    // activate=true 时激活编辑页，false 时仅准备工程树/缓冲（当前保留画布页）。
    bool Open(UICornerstone::UICornerstone* ui, const std::string& projectRoot,
              const std::vector<std::string>& sourceRoots, std::string& err, bool activate = true);
    // 关闭工程：返回画布页、清空标签/缓冲/只读表（保留主界面控件以便复用）。
    void CloseProject();
    void Show();
    void Hide();
    bool IsOpen() const;
    // 返回画布页入口（原独立窗口“关闭窗口”按钮/菜单切换共用）：无脏缓冲直接切回画布页；
    // 有未保存修改时弹出自建确认（全部保存并返回 / 放弃修改 / 取消），保留标签/缓冲供再次打开。
    void RequestCloseWindow();
    bool IsWindowCloseConfirmOpen() const;
    bool IsTabCloseConfirmOpen() const;               // 文件页签关闭确认（保存并关闭/放弃修改/取消）
    // 自测入口：等价点击文件页签关闭按钮（打开确认）与确认框“保存并关闭”。
    void RequestCloseTabForTest(const std::string& relPath) { RequestCloseTab(relPath); }
    void ConfirmSaveForTest() { OnConfirmSave(); }
    bool ConfirmWindowCloseSave(std::string& err);
    void ConfirmWindowCloseDiscard();
    void CancelWindowClose();

    // ── 阶段 2：外部修改通知 / 重载保留 / 保存冲突（设计 21 §7.2）──
    // 外部变更通知（CanvasPane watcher 或宿主写源码后调用；rel 可为相对工程根路径或根内绝对路径）。
    // 仅处理已打开标签：读取当前磁盘与缓冲区基线比较，同 hash（含仅 mtime touch）忽略；外部修改/
    // 删除/新建合并进 pending（发现顺序、归一化去重）并标记 externalChanged。隐藏时只记录不弹窗；
    // Show() 后或可见时 Tick 展示单个合并提示框（全部重新加载 / 保留本地），不阻塞/不嵌套模态。
    void NotifyExternalChanges(const std::vector<std::string>& relPaths);
    // 宿主（设计器画布）自身写入源码后的同步：干净缓冲静默重载不提示“外部变更”；
    // 缓冲有未保存本地修改时不覆盖，退回外部变更/保存冲突保护。
    bool NotifyHostWrite(const std::string& relPath);
    bool HasPendingExternalChanges() const;
    std::vector<std::string> PendingExternalFiles() const;
    bool IsExternalChangePromptOpen() const;
    // 全部重新加载：存在文件按原 BOM/换行解码规则更新 text/savedText/基线并清 dirty/externalChanged；
    // 缺失文件（磁盘已删除）直接关闭对应标签（文件已不存在）；解码失败/超 2MB 保留原缓冲并提示失败。
    void ResolveExternalReloadAll();
    // 保留本地：清 pending，保持本地缓冲与 dirty，externalChanged 保持 true，不更新磁盘基线；
    // 之后 SaveFile 必走保存冲突确认。
    void ResolveExternalKeepAll();
    bool IsExternallyChanged(const std::string& relPath) const;

    // 保存前磁盘基线冲突确认（SaveFile 写盘前校验当前磁盘；冲突时绝不覆盖第三方修改）：
    // 可见时显示自建保存冲突确认框（覆盖保存 / 重新加载 / 取消）；隐藏时保留冲突状态，
    // Show() 后或可见时 Tick 展示。SaveAll 遇冲突立即停止并返回 false。
    bool IsSaveConflictPromptOpen() const;
    std::string SaveConflictFile() const;              // 冲突文件 rel；无则空
    bool ConfirmOverwriteSave(std::string& err);      // 显式覆盖冲突文件，更新基线/清 dirty/清冲突
    bool ConfirmReloadConflict(std::string& err);     // 放弃本地缓冲，从磁盘重载冲突文件
    void CancelSaveConflict();                        // 取消，保持缓冲/磁盘不变
    // 成功写盘后回调 rel（供 watcher 自写抑制）；生命周期同 SetDirtyNotify，
    // 跨 CloseProject 保留至重设/CodeEditor 销毁。
    void SetFileWrittenNotify(std::function<void(const std::string& rel)> fileWrittenNotify);

    // 打开工程内文件（相对路径或工程根内绝对路径；文件不存在则新建空缓冲，保存时创建）。
    // focusSymbol 非空时按词边界定位符号并滚动到其所在行（未找到仍打开文件）。
    bool OpenFile(const std::string& relOrAbsPath, const std::string& focusSymbol, std::string& err);
    // 打开/激活虚拟文档（原始 JSON/主题 JSON/槽 JSON/组件属性等）：同一工作区标签、不落盘；
    // SaveCurrent/SaveAll/保存快捷键调用 apply(text, err) 应用；失败保留脏状态与标签。
    bool OpenVirtualDocument(const std::string& key, const std::string& title,
                             const std::string& text, const std::string& language,
                             std::function<bool(const std::string&, std::string&)> apply);
    // 代码编辑显示选项（字体名/字号/行高/行号/当前行高亮/缩进宽度）；运行中即时应用到编辑控件并持久化由宿主负责。
    void SetOptions(const CodeEditorOptions& options);
    const CodeEditorOptions& Options() const { return m_options; }
    // 设计器 UI 主题切换后刷新代码编辑器外围（工程树/状态行/页签关闭按钮）的调色板配色，
    // 并按当前亮/暗主题重载代码语法高亮样式定义、重刷当前文件 span。
    void RefreshThemePalette();
    bool SaveCurrent(std::string& err);
    bool SaveAll(std::string& err);
    bool SaveFile(const std::string& relPath, std::string& err);
    // force=false：脏文件拒绝关闭并返回错误说明；force=true：放弃修改关闭。
    bool CloseTab(const std::string& relPath, bool force, std::string& err);

    int TabCount() const;
    std::vector<std::string> OpenTabs() const;
    // 全部脏页签显示名（真实文件=相对路径，虚拟文档=标题）；用于退出确认等提示。
    std::vector<std::string> DirtyTabLabels() const;
    bool HasTab(const std::string& relPath) const;
    bool IsDirty(const std::string& relPath) const;
    std::string TextOf(const std::string& relPath) const;
    // 程序化改缓冲文本（去 BOM、CRLF/CR → \n；与已保存文本比对更新 dirty；只读/超限拒绝）。
    bool SetText(const std::string& relPath, const std::string& text);
    bool SetActive(const std::string& relPath);
    std::string ActivePath() const;
    bool HasUnsavedChanges() const;

    // 可选：锁定只读/受管文件（相对工程根路径）；应用层拦截编辑与保存。
    void SetReadOnlyPaths(const std::vector<std::string>& relPaths);
    bool IsReadOnly(const std::string& relPath) const;

    // Tab 显示名（文件=文件名；虚拟文档=标题；不带 dirty *）。
    std::string TabTitle(const std::string& relPath) const;
    // 重新扫描工程根目录全部文件（跳过 .git/.svn/.hg 等 VCS 目录）。
    bool RefreshFileTree();
    // 用系统默认程序打开当前文件（ShellExecuteW，失败回退 notepad；打开的是磁盘当前内容，
    // 未保存修改需先保存）。
    bool OpenExternalCurrent(std::string& err);
    // 在当前/指定已打开标签中定位符号并滚动（等价于 OpenFile 的 focusSymbol）。
    bool RevealSymbol(const std::string& relPath, const std::string& symbol);

    // App 每帧可选调用：处理 Ctrl+S / Ctrl+Shift+S（SDL3 动态查询）与状态行光标刷新。
    void Tick(double deltaSeconds);
    // 拖动标题/空白区移动窗口（已嵌入主界面工作区，保留空入口兼容 App 调用）。
    void Drag(float x, float y, bool down);
    // 聚合脏状态变化回调（供窗口标题 "*" 刷新）。
    void SetDirtyNotify(std::function<void()> dirtyNotify);
    // 状态提示回调（打开失败/保存结果等；宿主同步到可见的全局状态栏）。
    void SetStatusHintNotify(std::function<void(const std::string&)> statusHintNotify) {
        m_statusHintNotify = std::move(statusHintNotify);
    }

    // 自测/集成用 UI 访问器。
    Control WorkspaceTabsHandle() const { return m_workspaceTabs; }
    Control TreeHandle() const { return m_tree; }
    Control TabCloseButtonHandle(int fileIndex) const;   // 文件页签 trailingControl 关闭按钮
    Control EditAreaHandle() const { return m_edit; }
    Control StatusLabelHandle() const { return m_status; }
    Control ConfirmDialogHandle() const { return m_confirmDlg; }
    Control ConfirmSaveButtonHandle() const { return m_confirmSaveBtn; }
    Control ConfirmDiscardButtonHandle() const { return m_confirmDiscardBtn; }
    Control ConfirmCancelButtonHandle() const { return m_confirmCancelBtn; }
    // 阶段 2 UI 探针访问器（确认框懒建）。
    Control ExternalPromptDialogHandle() const { return m_externalDlg; }
    Control ExternalReloadButtonHandle() const { return m_externalReloadBtn; }
    Control ExternalKeepButtonHandle() const { return m_externalKeepBtn; }
    Control SaveConflictDialogHandle() const { return m_saveConflictDlg; }
    Control SaveConflictOverwriteButtonHandle() const { return m_saveConflictOverwriteBtn; }
    Control SaveConflictReloadButtonHandle() const { return m_saveConflictReloadBtn; }
    Control SaveConflictCancelButtonHandle() const { return m_saveConflictCancelBtn; }
    std::string StatusText() const { return m_statusCache; }

private:
    struct Buffer {
        std::string rel;          // 相对工程根，'/' 分隔
        std::string text;         // 内存规范化文本（无 BOM、\n）
        std::string savedText;    // 最近载入/保存的规范化文本
        // 原始磁盘字节 FNV-1a 64 基线（阶段 2 watcher/保存前外部修改冲突校验使用）
        std::uint64_t diskHash = 0;
        bool diskExists = false;       // 基线：磁盘上存在（新建未落盘=false）
        bool dirty = false;
        bool externalChanged = false;  // 外部已变更（待处理/已保留/保存冲突/缺失）
        bool externalPending = false;  // 当前在外部变更 pending 提示列表中
        bool externalMissing = false;  // 最近观察/保留时磁盘缺失（保守陈旧标记）
        // 最近一次已通知/已保留的外部磁盘状态（抑制同一外部状态重复弹窗）
        bool observedExternalValid = false;
        bool observedExternalExists = false;
        std::uint64_t observedExternalHash = 0;
        bool virtualDoc = false;       // 虚拟文档（不落盘；Save 调用 virtualApply）
        std::string title;             // 虚拟文档标签标题
        std::string language;          // 虚拟文档语法语言："json" / "cpp"
        std::function<bool(const std::string&, std::string&)> virtualApply;
        bool utf8Bom = true;
        bool crlf = false;
        bool crOnly = false;
        int cursor = 0;
        int scrollX = 0;
        int scrollY = 0;
        // CR20261226001：非活动页签的撤销/重做历史快照（切走时保存，切回恢复后释放）
        UICornerstone::EditHistoryState history;
    };
    struct DiskState {
        bool exists = false;
        bool readable = true;
        std::uint64_t hash = 0;
        std::string error;
    };
    enum class ReloadResult { Loaded, Missing, Failed };

    bool EnsureUi();
    void AttachCallbacks();
    void DetachCallbacks();
    void ReleaseUiForSwitch();
    void ResetUiHandles();
    void ClearProjectData();
    void ApplyPageVisibility();
    void Layout();
    Control EnsureCloseButton(const std::string& rel);
    void OnWorkspaceTabChanged(int index);
    void RefreshTree();
    void PopulateTreeDir(const std::string& relDir, const std::string& parentNodeId,
                         std::size_t& nodeCount);
    void AddTreePlaceholder(const std::string& relDir, const std::string& parentNodeId,
                            std::size_t& nodeCount);
    void RefreshEditor(bool preserveHistory = false);
    void ApplyTextToEditor(const std::string& text);
    bool SetEditorCursor(Buffer& buf, int desiredCursor);
    void SetActiveEditorReadOnly();
    void ApplyOptionsToEditor();
    void ApplySyntaxHighlight();
    void RefreshTabs();
    void RefreshStatus();
    void RefreshAll();
    void SetStatusNote(const std::string& note, bool error);
    void OnTextChanged(const std::string& raw);
    void RollbackActiveEditor(Buffer& buf, const std::string& message);
    void OnTreeSelect(const std::string& nodeId);
    void OnTreeFolderState(const std::string& nodeId, bool expanded);
    void RequestCloseTab(const std::string& rel);
    void RequestCloseActiveTab();
    void ShowCloseConfirm(const std::string& rel);
    void ShowWindowCloseConfirm();
    void RevertAllDirtyBuffers();
    void CloseConfirm();
    bool EnsureConfirmDialog();
    void OnConfirmSave();
    void OnConfirmDiscard();
    void OnConfirmCancel();
    bool ApplySymbolFocus(Buffer& buf, const std::string& symbol);

    // 阶段 2：外部变更提示 / 保存冲突
    DiskState ReadDiskState(const std::string& absUtf8) const;
    bool DiskMatchesBaseline(const Buffer& buf, const DiskState& disk) const;
    bool WriteBufferToDisk(Buffer& buf, const std::string& absUtf8, std::string& err);
    ReloadResult ReloadBufferFromDisk(Buffer& buf, std::string& err);
    int FindTabByRel(const std::string& rel) const;
    bool IsPendingExternal(const std::string& rel) const;
    void RemovePendingExternal(const std::string& rel);
    void ClearSaveConflictState();
    void AfterSaveConflictCleared();
    void RestoreSuppressedConfirm();
    void UpdatePromptDialogs();
    void HidePromptDialogs();
    void ShowExternalPromptDialog();
    void ShowSaveConflictDialog();
    void RefreshExternalPromptText();
    void RefreshSaveConflictText();
    bool EnsureExternalPromptDialog();
    bool EnsureSaveConflictDialog();

    int ActiveIndex() const;
    int FindTab(const std::string& relOrAbs) const;
    bool NormalizePath(const std::string& relOrAbs, bool requireSourceExt,
                       std::string& outRel, std::string& outAbs, std::string& err) const;
    bool IsReadOnlyRel(const std::string& rel) const;
    void SaveActiveCursor();
    void SaveActiveHistory();
    bool ReadFileBytes(const std::string& absUtf8, std::string& bytes, bool& exists,
                       std::string& err) const;
    bool AtomicWriteFile(const std::string& absUtf8, const std::string& bytes,
                         std::string& err) const;
    bool AnyDirty() const;
    void NotifyDirty();
    std::string ComposeStatus() const;

    UICornerstone::UICornerstone* m_ui = nullptr;
    bool m_projectOpened = false;
    bool m_uiReady = false;
    std::string m_rootAbs;                    // 工程根绝对规范路径（UTF-8）
    std::vector<std::string> m_sourceRoots;   // 归一化源码根相对路径（含 include）
    std::vector<Buffer> m_tabs;
    std::string m_activeRel;
    std::unordered_set<std::string> m_readOnlyPaths;
    std::unordered_set<std::string> m_expandedDirs;    // 当前展开目录（懒加载状态；根 "."）
    std::unordered_set<std::string> m_treeLoadedDirs;  // 本次树构建已枚举子节点的目录
    std::size_t m_treeNodeCount = 0;                   // 本次树构建已挂树节点（含懒加载占位）
    std::string m_statusNote;
    bool m_statusNoteError = false;
    std::string m_statusCache;
    bool m_updatingUi = false;
    bool m_syncingTree = false;
    bool m_callbacksBound = false;
    bool m_syncingWorkspaceTab = false;
    bool m_lastNotifiedDirty = false;
    std::function<void()> m_dirtyNotify;
    std::function<void(const std::string&)> m_statusHintNotify;

    Control m_canvasArea, m_workspaceTabs;
    Control m_tree, m_edit, m_status;
    std::vector<std::pair<std::string, Control>> m_tabCloseButtons;  // rel -> 页签 trailingControl 关闭按钮
    std::vector<std::string> m_syncedTabTitles;   // TabControl 当前索引对应标题（含索引 0 画布）
    std::vector<std::string> m_syncedTabCloseRels; // TabControl 当前索引已挂载关闭按钮 rel（索引 0 空）
    int m_syncedTabCount = 0;
    std::function<void(bool)> m_pageChangedNotify;
    bool m_pageActive = false;
    Control m_confirmDlg, m_confirmLabel;
    Control m_confirmSaveBtn, m_confirmDiscardBtn, m_confirmCancelBtn;
    std::string m_confirmRel;
    bool m_confirmCloseWindow = false;
    bool m_confirmSuppressedByConflict = false;   // 保存冲突期间临时隐藏关闭确认框

    // 阶段 2：外部变更提示 / 保存冲突确认（对话框懒建）
    std::vector<std::string> m_pendingExternal;   // 发现顺序、归一化去重
    bool m_externalPromptDirty = false;
    Control m_externalDlg, m_externalLabel;
    Control m_externalReloadBtn, m_externalKeepBtn;
    std::string m_saveConflictRel;
    std::string m_saveConflictReason;
    std::string m_saveConflictLastError;
    bool m_saveConflictPromptDirty = false;
    Control m_saveConflictDlg, m_saveConflictLabel;
    Control m_saveConflictOverwriteBtn, m_saveConflictReloadBtn, m_saveConflictCancelBtn;
    std::function<void(const std::string&)> m_fileWrittenNotify;

    int m_syntaxLanguage = -1;   // 最近加载到引擎的样式定义表语言（-1 未加载）
    CodeEditorOptions m_options;
    float m_lastRootW = 0.0f;
    float m_lastRootH = 0.0f;
    bool m_prevSaveCombo = false;
    int m_lastStatusCursor = -1;
};

}  // namespace Designer
