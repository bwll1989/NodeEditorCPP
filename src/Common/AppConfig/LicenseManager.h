#pragma once

#include <QString>
#include "ConfigManager.h"

/**
 * @brief 授权管理：基于 LicenseClient SDK（licensingclient.dll，C ABI）。
 *
 * 授权模型：
 *  - 机器码由 SDK 提供（Windows MachineGuid 派生，16 位 Crockford Base32），交由运营核对；
 *  - 授权凭证为平台签发的 LP1. 令牌（.lic 文件内容），SDK 用内嵌公钥做 RSA-PSS 验签，
 *    并校验机器码绑定与有效期（含时钟回拨防护），客户端无私钥、无法伪造；
 *  - 授权来源两处：设置页导入的令牌（存于配置 License/Code），或 exe 旁的 license.lic 文件；
 *  - 激活闭环（2026-12-16 起唯一通道，激活码/.ft 离线请求已废弃）：
 *    设置页"立即激活" → 注入软件名与版本（lc_set_app_info）→ SDK 打开浏览器扫码页
 *    （二维码 = 机器码 + 软件名 + 软件版本）→ 平台扫码签发并自动回写 license.lic。
 *
 * SDK 原生库缺失时 available()=false，isAuthorized() 恒为 false（fail-closed）。
 */
class APPCONFIG_EXPORT LicenseManager
{
public:
    /// 机器码（SDK 提供）；SDK 不可用时返回空串
    static QString machineCode();

    /// 校验授权令牌文本（.lic 文件内容，LP1. 开头；自动去首尾空白）
    static bool isCodeValid(const QString& code);

    /// 当前是否已授权：配置中的令牌有效，或 exe 旁 license.lic 有效
    static bool isAuthorized();

    /// SDK 原生库是否可用（缺失时授权校验恒为未授权）
    static bool sdkAvailable();

    /// SDK 诊断信息（未加载原因）
    static QString sdkStatusText();

    /// 令牌校验失败原因（供 UI 提示）
    static QString verifyMessage(const QString& code);

    /// 令牌摘要信息（不验签，仅供展示）：形如"订阅授权 · 有效期至 2026-12-31 · 客户 XXX"；
    /// 令牌无效、SDK 不可用或载荷解析失败时返回空串
    static QString tokenSummary(const QString& code);

    /// exe 旁 license.lic 的载荷摘要（与 tokenSummary 同一格式，供设置页展示）；
    /// 文件不存在、SDK 不可用或载荷解析失败时返回空串（不验签，有效性以 isAuthorized 为准）
    static QString licenseFileSummary();

    /// exe 旁授权文件的约定路径（license.lic）
    static QString licenseFilePath();

    /// 授权平台产品编码（须与平台签发的 .lic 载荷 productCode 逐字一致，区分大小写）
    static QString licenseProductCode();

    /// 进程启动后尽早调用（一次性）：向 SDK 注入产品编码与版本编码（lc_set_app_info）。
    /// SDK 2026-12-16 起校验 .lic/令牌时要求已传入且与载荷 productCode/editionCode
    /// 逐字一致，否则报「请先传入产品名称和版本号」——此前只在点击"立即激活"时
    /// 注入，重启后校验恒失败，是"激活成功、重启又变未授权"的根因。
    static void initAppInfo();

    /// 非阻塞打开 SDK 扫码授权页（浏览器）：先注入软件名与版本（lc_set_app_info），
    /// 二维码携带 机器码/软件名/软件版本；SDK 负责页面、下载与导入 license.lic 全流程。
    /// 返回 0=已打开，1=已有页面在开（同进程仅一个），-1=异常
    static int openActivationWizardAsync(const QString& appName, const QString& appVersion);

    /// 轮询激活页结果：0=有效，1=取消或未通过，3=页面还开着，4=无打开页面，-1=异常
    static int takeActivationResult(int waitMs, QString* message = nullptr);

    /// SDK 内嵌公钥 SHA-256 指纹（发布完整性核对；库不可用时返回空串）
    static QString embeddedKeySha256();

private:
    LicenseManager() = default;
};
