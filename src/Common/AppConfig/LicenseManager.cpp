#include "LicenseManager.h"

#include "LicenseClientSdk.h"
#include "ConstantDefines.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

namespace {

/// 清理粘贴的令牌：去除 BOM 与全部空白字符（令牌本身只含 base64url 与 "."，
/// 邮件/文档换行粘贴混入的空格、换行、制表符一律剥除后再校验）
QString cleanToken(QString token)
{
    token.remove(QChar::ByteOrderMark);
    token.remove(QChar(' '));
    token.remove(QChar('\t'));
    token.remove(QChar('\r'));
    token.remove(QChar('\n'));
    return token.trimmed();
}

/// 载荷字段取值：兼容 PascalCase / camelCase 两种序列化风格
QJsonValue payloadValue(const QJsonObject& obj, const char* name)
{
    QJsonValue v = obj.value(QLatin1String(name));
    if (v.isUndefined() || v.isNull()) {
        std::string camel = name;
        camel[0] = static_cast<char>(::tolower(camel[0]));
        v = obj.value(QLatin1String(camel.c_str()));
    }
    return v;
}

/// 授权载荷 JSON → 状态行摘要：形如"试用授权 · 有效期至 2026-12-31 · 客户 XXX"。
/// 载荷为空/非对象时返回空串（不验签名，仅供展示；是否有效以 isAuthorized 为准）
QString summarizeLicensePayload(const QString& payloadJson)
{
    if (payloadJson.isEmpty()) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(payloadJson.toUtf8());
    if (!doc.isObject()) {
        return {};
    }
    const QJsonObject obj = doc.object();

    QString summary;
    const QString type = payloadValue(obj, "Type").toString().toLower();
    if (type == QLatin1String("trial")) {
        summary = QCoreApplication::translate("LicenseManager", "试用授权");
    } else if (type == QLatin1String("subscription")) {
        summary = QCoreApplication::translate("LicenseManager", "订阅授权");
    } else if (type == QLatin1String("perpetual")) {
        summary = QCoreApplication::translate("LicenseManager", "永久授权");
    } else {
        summary = QCoreApplication::translate("LicenseManager", "授权");
    }

    const QString expires = payloadValue(obj, "ExpiresAt").toString();
    if (!expires.isEmpty()) {
        QString datePart = expires;
        const int t = datePart.indexOf(QLatin1Char('T'));
        if (t > 0) {
            datePart.truncate(t);
        }
        summary += QCoreApplication::translate("LicenseManager", " · 有效期至 %1").arg(datePart);
    }

    const QString customer = payloadValue(obj, "CustomerCode").toString();
    if (!customer.isEmpty()) {
        summary += QCoreApplication::translate("LicenseManager", " · 客户 %1").arg(customer);
    }

    return summary;
}

} // namespace

QString LicenseManager::machineCode()
{
    return LicenseClientSdk::instance().machineCode();
}

bool LicenseManager::isCodeValid(const QString& code)
{
    const QString token = cleanToken(code);
    if (token.isEmpty()) {
        return false;
    }
    return LicenseClientSdk::instance().verifyToken(token).valid;
}

QString LicenseManager::licenseFilePath()
{
    if (!QCoreApplication::instance()) {
        return {};
    }
    return QCoreApplication::applicationDirPath() + QStringLiteral("/license.lic");
}

QString LicenseManager::licenseProductCode()
{
    // 平台侧产品编码（扫码页二维码 n= 参数；签发的 .lic productCode 与之逐字一致）。
    // 2026-12-16 起 SDK 校验授权时逐字比对，未传入或不一致即拒绝。
    return QStringLiteral("mergelink");
}

void LicenseManager::initAppInfo()
{
    // 产品编码 + 版本编码注入 SDK（进程级状态，启动调用一次即可）。
    // 版本号须与 .lic 的 editionCode 逐字一致；SDK 校验顺序：验签 → 机器码 →
    // 产品/版本编码 → 有效期，未注入时恒报「请先传入产品名称和版本号」。
    LicenseClientSdk::instance().setAppInfo(licenseProductCode(),
                                            QStringLiteral(PRODUCT_VERSION));
}

bool LicenseManager::isAuthorized()
{
    auto& sdk = LicenseClientSdk::instance();
    if (!sdk.available()) {
        return false;
    }

    // 来源 1：设置页粘贴并持久化的授权令牌
    const QString stored = cleanToken(ConfigManager::instance().getLicenseCode());
    if (!stored.isEmpty() && sdk.verifyToken(stored).valid) {
        return true;
    }

    // 来源 2：exe 旁的 license.lic 文件（部署/运维友好）。优先 SDK 原生文件级
    // 验证（lc_verify_license_embedded，与扫码页导入后的校验路径一致），
    // 失败再退内容级 token 验证（lic 内容 = LP1. 令牌，两者应等价）
    const QString path = licenseFilePath();
    if (!path.isEmpty() && QFile::exists(path)) {
        if (sdk.verifyLicenseFile(path).valid) {
            return true;
        }
        QFile file(path);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QString content = cleanToken(QString::fromUtf8(file.readAll()));
            if (!content.isEmpty() && sdk.verifyToken(content).valid) {
                return true;
            }
        }
    }
    return false;
}

bool LicenseManager::sdkAvailable()
{
    return LicenseClientSdk::instance().available();
}

QString LicenseManager::sdkStatusText()
{
    return LicenseClientSdk::instance().statusText();
}

QString LicenseManager::verifyMessage(const QString& code)
{
    return LicenseClientSdk::instance().verifyToken(code).message;
}

QString LicenseManager::tokenSummary(const QString& code)
{
    const QString token = cleanToken(code);
    if (token.isEmpty() || !LicenseClientSdk::instance().available()) {
        return {};
    }

    // SDK 的 lc_read_license_payload 只接受 .lic 文件路径：令牌写入临时文件再读载荷
    //（该接口不验签名，仅供展示；是否有效以 isCodeValid 为准）
    QTemporaryDir tempDir;
    if (!tempDir.isValid()) {
        return {};
    }
    const QString tempPath = tempDir.filePath(QStringLiteral("token.lic"));
    {
        QFile file(tempPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return {};
        }
        file.write(token.toUtf8());
    }

    const QString payloadJson = LicenseClientSdk::instance().licensePayload(tempPath);
    return summarizeLicensePayload(payloadJson);
}

QString LicenseManager::licenseFileSummary()
{
    // exe 旁 license.lic 的载荷摘要（与 tokenSummary 同一展示口径）。
    // lc_read_license_payload 直接接受文件路径，无需临时文件。
    auto& sdk = LicenseClientSdk::instance();
    if (!sdk.available()) {
        return {};
    }
    const QString path = licenseFilePath();
    if (path.isEmpty() || !QFile::exists(path)) {
        return {};
    }
    return summarizeLicensePayload(sdk.licensePayload(path));
}


int LicenseManager::openActivationWizardAsync(const QString& appName, const QString& appVersion)
{
    // 注入产品信息：SDK 默认二维码将编码 m=机器码 & n=软件名 & v=软件版本，
    // 平台扫码后按产品签发授权；返回值仅反映页面是否成功打开
    LicenseClientSdk::instance().setAppInfo(appName, appVersion);
    return LicenseClientSdk::instance().beginActivationPage();
}

int LicenseManager::takeActivationResult(int waitMs, QString* message)
{
    return LicenseClientSdk::instance().takePageResult(waitMs, message);
}


QString LicenseManager::embeddedKeySha256()
{
    return LicenseClientSdk::instance().embeddedKeySha256();
}
