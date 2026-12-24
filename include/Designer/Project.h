// Project.h
// CornerstoneDesigner
//
// 工程清单（.cdproj）、新建工程骨架、生成文件防覆盖守卫、派生布局严格校验与工程模板（设计 21 阶段 1）。

#pragma once

#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Designer {

// 工程清单常量（设计 §4.2 / §6.3）
inline constexpr const char* kProjectFormat = "cornerstone.project";
inline constexpr int kProjectVersion = 1;
inline constexpr const char* kProjectOwnershipGenerated = "generated";
inline constexpr const char* kProjectOwnershipUser = "user";
inline constexpr int kDefaultProjectWindowWidth = 1280;
inline constexpr int kDefaultProjectWindowHeight = 800;

// 生成/受管文件基线记录：.cdproj generated.files[rel] = { hash, ownership }
struct GeneratedFileRecord {
    std::string hash;
    std::string ownership = kProjectOwnershipGenerated;   // "generated" | "user"
};

struct ProjectBuildConfig {
    std::string system = "cmake";
    std::string file = "CMakeLists.txt";
    std::string outputDir = "build";
};

struct ProjectGeneratedConfig {
    std::string outputDir = "build/generated";
    std::map<std::string, GeneratedFileRecord> files;
};

struct ProjectManifest {
    std::string format = kProjectFormat;
    int version = kProjectVersion;
    std::string name;
    std::string language = "c";                          // "c" | "cpp"，创建后固定
    std::string layout = "ui/main.csd";
    std::vector<std::string> sourceRoots{ "src" };
    ProjectBuildConfig build;
    ProjectGeneratedConfig generated;

    // 运行时路径（不写入 JSON）
    std::string projectRoot;
    std::string manifestPath;

    bool isCpp() const { return language == "cpp"; }
    bool validate(std::string& err) const;
    nlohmann::json toJson() const;

    // .cdproj 读写
    static bool load(const std::string& cdprojPath, ProjectManifest& out, std::string& err);
    bool save(std::string& err) const;
    bool saveTo(const std::string& cdprojPath, std::string& err) const;

    // 相对工程根的安全路径解析
    bool resolvePath(const std::string& relPath, std::string& absPathOut, std::string& err) const;
    bool relativePath(const std::string& pathOrAbs, std::string& relOut, std::string& err) const;
};

// 工程名/语言/相对路径校验与路径工具
bool isValidProjectName(const std::string& name, std::string* reason = nullptr);
bool isValidProjectLanguage(const std::string& language);
std::string normalizeRelativePath(const std::string& path);   // 非法路径返回空串（禁止绝对路径/.. /盘符等）
bool isSafeRelativePath(const std::string& path);
bool resolveProjectPath(const std::string& projectRoot, const std::string& relPath,
                        std::string& absPathOut, std::string& err);
bool makeProjectRelativePath(const std::string& projectRoot, const std::string& pathOrAbs,
                             std::string& relOut, std::string& err);

// 语言相关的工程相对路径约定
std::string projectSourceExtension(const std::string& language);   // "c" | "cpp"
std::string projectMainSourceRel(const std::string& language);     // "src/main.c(pp)"
std::string projectEventsSourceRel(const std::string& language);   // "src/events.c(pp)"

// 内容变更检测 hash（64 位 FNV-1a，十六进制 16 字符）
std::string computeContentHash(const std::string& bytes);

// 创建工程骨架（父目录 + 工程名 + 语言 + 设计器 share/发布包目录）
// 目标目录必须不存在或为空；sdk/（include/binding/runtime）、assets/（含 fonts 默认字体）从 shareDir 映射复制。
bool createProjectSkeleton(const std::string& parentDir,
                           const std::string& projectName,
                           const std::string& language,
                           const std::string& shareDir,
                           std::string& projectDirOut,
                           std::string& err,
                           ProjectManifest* manifestOut = nullptr);

// 受管生成文件防覆盖守卫：hash + ownership 基线存储在 ProjectManifest::generated.files
class GeneratedFileGuard {
public:
    explicit GeneratedFileGuard(ProjectManifest& manifest) : m_manifest(manifest) {}

    // 目标不存在：写入并记录 generated；已存在：仅 baseline hash 匹配且 ownership=generated 才覆盖；
    // hash 不一致：标记 user（如已存在）并返回 false（conflict=true）；ownership=user：始终拒绝自动写。
    bool writeGeneratedFile(const std::string& relPath, const std::string& content,
                            std::string& err, bool* conflict = nullptr);
    // 用户接管：ownership 设为 user，并记录当前磁盘 hash（文件存在时）
    bool takeoverGeneratedFile(const std::string& relPath, std::string& err);
    // 显式确认覆盖：存在则先备份为 <path>.bak，再写新内容并重置 hash/ownership=generated
    bool replaceGeneratedFileWithBackup(const std::string& relPath, const std::string& content,
                                        std::string& err);
    // 写 build/generated/layout.json（自动校验纯布局无设计器字段、无重复控件 id，按 guard 落盘）
    // validatorExe 非空时先写临时文件调用 validate_layout --strict，失败不落盘。
    bool writeGeneratedRuntimeLayout(const std::string& layoutJson,
                                     std::string& err, bool* conflict = nullptr,
                                     const std::string& validatorExe = std::string());

    ProjectManifest& manifest() { return m_manifest; }
    const ProjectManifest& manifest() const { return m_manifest; }

private:
    ProjectManifest& m_manifest;
};

// 纯派生布局校验：拒绝设计器元数据键与重复控件 id。
// 作用域（按引擎 LayoutParser 注册进 controlsById 的语义）：
// - 宿主作用域：viewport.id + controls/layouts + dialogs + 所有递归槽控件
//   + menu-bar menus[].items（含嵌套子菜单）、控件内嵌 context-menu.items（含嵌套 items）、
//     status-bar items[].menu.items 的菜单项 id；以上 id 共享宿主表，重复阻断。
// - 不纳入控件 id：树节点 items[].id、status-bar 外层条目自身 id、独立 type:context-menu 外层条目自身 id
//   （引擎不把其注册进 controlsById；其 leadingControl 槽控件仍校验）。
// - 每个 components 模板各自独立作用域（同模板内唯一，跨模板/与宿主可同名；运行时实例 id 前缀隔离）。
// 递归覆盖 children/leadingControl/editorControl/tabs[].page/tabs[].leadingControl/
// list-view columns/rows leadingControl 与 rows[].cellControls[].control/菜单项/树节点/内嵌 context-menu 等。
bool validateDerivedLayoutJson(const nlohmann::json& layout, std::string& err);

// 调用外部 validate_layout --strict（validatorExe 为空时跳过并返回日志提示）
bool validateLayoutStrict(const std::string& layoutPath,
                          const std::string& validatorExe,
                          std::string& log,
                          std::string& err);

// 工程模板文本生成器
// buildProjectMainText/buildProjectEventsSourceText 返回 UTF-8 文本（不含 BOM，落盘源码时加 BOM）；
// buildProjectCMakeText 使用固定 ASCII target cornerstone_app（OUTPUT_NAME 保留工程名，支持中文工程名）。
std::string buildProjectMainText(const std::string& language,
                                 const std::string& windowTitle = std::string(),
                                 int width = kDefaultProjectWindowWidth,
                                 int height = kDefaultProjectWindowHeight);
std::string buildProjectEventsSourceText(const std::string& language);
std::string buildProjectCMakeText(const std::string& language, const std::string& projectName);

// 复制工程另存为后同步 CMakeLists.txt 的 project()/OUTPUT_NAME 工程名：
// 只精确替换生成模板中的 project("<oldEscaped>" 与 OUTPUT_NAME "<oldEscaped>"；
// 保留原换行（LF/CRLF）/其余字节/自定义 CMake 内容；old==new 或无模板匹配时 changed=false 且成功返回。
// 文件不存在/读取/写入失败或参数非法（空路径/空工程名）返回 false 并写 err。
bool updateProjectCmakeProjectName(const std::string& cmakePath,
                                   const std::string& oldProjectName,
                                   const std::string& newProjectName,
                                   bool& changed,
                                   std::string& err);

}  // namespace Designer
