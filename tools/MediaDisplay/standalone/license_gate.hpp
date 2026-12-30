// ============================================================================
//  license_gate —— display（MergePlayer）授权基座（零 Qt，licensingclient C ABI）
//
//  定位（2026-12-24 授权定案）：display 全功能免费，**唯一授权点 = MPCDI
//  输出校正**（投影校正包的 upload/enable/启动恢复）。所有授权 UI 闭环在
//  网页面板（display 无原生对话框）：
//      面板展示 机器码 + 激活链接（自拼二维码 URL，开发人员示例同款）
//        → 手机扫码在平台完成签发并下载 license.lic
//        → 网页导入（POST /api/v1/license/import，raw .lic 文本）
//        → 后端 verify_token_embedded 预检 → 临时文件 + rename 原子落盘
//        → verify_license_embedded 回验 → MPCDI 写操作解锁。
//
//  实现策略（与编辑端 LicenseClientSdk 同构，去 Qt 化）：
//    * 运行期 LoadLibrary 加载 licensingclient.dll（exe 同目录优先）——
//      不链接导入库，DLL 缺失不阻断启动（fail-closed：恒未授权，仅锁
//      MPCDI 配置写操作，播放/编排/媒体库全链不受影响）；
//    * 启动即 lc_set_app_info(产品编码, 版本编码)——SDK 2026-12-16 铁律：
//      任何 token/.lic 校验前必须注入，且与 .lic 的 productCode/editionCode
//      逐字一致（大小写敏感），否则校验恒败（"请先传入产品名称和版本号"）；
//    * 授权文件路径：写入目标 = <文档>\MergePlayer\license.lic（统一数据区，
//      UAC 安全）；exe 同目录 license.lic 作为运维放置的兜底同样参与校验
//     （导入路径优先——网页导入的授权总是立即生效）。
//
//  授权语义边界（owner 定案 2026-12-24）：
//    * 运行中到期不中断当前会话（现场演出中撤几何是事故）——只拦截**新写
//      操作** + 启动恢复不自动启用（授权后网页重新 enable 即可）。
//  线程模型：init() 在 main 启动期调用一次（先于 HTTP/渲染线程使用点）；
//  其后 authorized()/machineCode() 无锁只读（SDK 校验自身线程安全），
//  import/clear 由 REST 层串行（io_mutex_ 同域）。
// ============================================================================

#pragma once

#include <string>

namespace media_api {
namespace license_gate {

/// 启动初始化（进程级一次；幂等）：加载 DLL → 解析核心导出 → 注入产品/
/// 版本编码 → 留档日志。DLL 缺失/导出不全 = available()==false（恒未授权）。
void init();

/// SDK 是否可用（DLL 加载 + 核心导出齐全）。false 时授权功能整体不可用。
bool available();

/// 当前是否已授权（每次重验授权文件——网页导入后立即生效，无需重启；
/// RSA 验签毫秒级，MPCDI 写操作与状态轮询的频度无压力）。
bool authorized();

/// 机器码（Windows MachineGuid → 16 位 Crockford Base32；不可用返回空）。
std::string machineCode();

/// 产品编码（授权平台签发 .lic 的 productCode 必须与之逐字一致）。
std::string productCode();

/// 自拼激活页 URL（开发人员示例格式，默认二维码只编码 m/n/v）：
/// https://technology.fangte.com/?m={机器码}&n={产品编码}&v={版本编码}
/// SDK 不可用/机器码为空返回空串。
std::string activationUrl();

/// 导入授权内容（.lic 文本 = 平台签发的 token）。开发人员示例闭环：
/// verify_token_embedded 预检（含机器码绑定/产品版本比对）→ 临时文件 →
/// rename 原子落盘 → verify_license_embedded 回验。任一步失败返回 false
/// 并给出 SDK 拒绝原因（原样透传网页展示）。
bool importContent(const std::string& content, std::string& err);

/// 清除授权：删除数据区 license.lic（exe 旁运维放置的授权文件不删——
/// 那是部署形态，删文件需要文件系统权限，网页面板管不到）。
bool clearLicense(std::string& err);

/// 授权写入目标路径（<文档>\MergePlayer\license.lic；Documents 解析失败
/// 返回空——此时导入不可用，仅 exe 旁只读授权有效）。
std::string licenseDataPath();

/// 当前生效的授权文件路径（校验优先序：数据区导入件 → exe 旁运维件；
/// 无授权文件返回空）。
std::string licenseFilePath();

/// 授权载荷 JSON（.lic 内 payload 原文，camelCase 键：type/expiresAt/
/// customerCode/...；仅供网页展示，不校验签名——校验走 verify）。
std::string payloadJson();

}  // namespace license_gate
}  // namespace media_api
