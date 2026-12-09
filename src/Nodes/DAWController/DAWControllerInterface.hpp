//
// Created by Administrator on 2023/12/13.
//

#include <QCoreApplication>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>

#include "QWidget"
#include "QLabel"
#include "QLayout"
#include "QPushButton"
#include "QComboBox"
#include "QSpinBox"
#include "QLineEdit"
#include "QTextBrowser"
#include "QGroupBox"
#include "QVBoxLayout"
#include "QHBoxLayout"
#include "QGridLayout"
#include "QDateTime"
#include "QListWidget"
#include "QAbstractItemView"

using namespace std;

namespace Nodes
{
    /**
     * @brief DAW控制器界面类
     *
     * 提供DAW播放列表控制的用户界面，包括：
     * - 连接设置（IP地址，端口固定为2004）
     * - 刷新播放列表 / 全部停止按钮
     * - 播放列表显示（普通播放器=播放/停止图标按钮 + bgm 上一首/下一首；点播播放器=8 个数字按钮）
     * - 连接状态与消息状态显示
     */
    class DAWControllerInterface: public QGroupBox{
    public:
        /**
         * @brief 构造函数，初始化界面
         * @param parent 父控件
         */
        explicit DAWControllerInterface(QWidget *parent = nullptr){
            setTitle(QCoreApplication::translate("Nodes::DAWControllerInterface", "DAW 播放控制器"));

            auto *mainLayout = new QVBoxLayout(this);
            mainLayout->setContentsMargins(8, 8, 8, 8);
            mainLayout->setSpacing(6);

            hostEdit->setText(QStringLiteral("127.0.0.1"));

            refreshButton->setText(QCoreApplication::translate("Nodes::DAWControllerInterface", "刷新列表"));
            refreshButton->setToolTip(QCoreApplication::translate("Nodes::DAWControllerInterface", "GET /api/daily/playlist 获取当天播放列表"));

            stopAllButton->setText(QCoreApplication::translate("Nodes::DAWControllerInterface", "全部停止"));
            stopAllButton->setToolTip(QCoreApplication::translate("Nodes::DAWControllerInterface",
                "POST /api/player/control {\"operate\":\"stop_all\"}\n停止当天全部播放器"));

            connectionStatusLabel->setFlat(true);
            connectionStatusLabel->setCheckable(true);
            connectionStatusLabel->setEnabled(false);
            connectionStatusLabel->setText(QCoreApplication::translate("Nodes::DAWControllerInterface", "连接: 未连接"));
            connectionStatusLabel->setStyleSheet(QStringLiteral("color: red; font-weight: bold;"));

            statusLabel->setWordWrap(true);
            statusLabel->setStyleSheet(QStringLiteral("color: gray;"));
            statusLabel->setText(QCoreApplication::translate("Nodes::DAWControllerInterface", "状态: —"));

            auto *hostRow = new QWidget();
            auto *hostRowLayout = new QHBoxLayout(hostRow);
            hostRowLayout->setContentsMargins(0, 0, 0, 0);
            hostRowLayout->setSpacing(8);
            hostRowLayout->addWidget(new QLabel(QCoreApplication::translate("Nodes::DAWControllerInterface", "主机:")));
            hostRowLayout->addWidget(hostEdit, 1);
            mainLayout->addWidget(hostRow);

            auto *btnRow = new QWidget();
            auto *btnLayout = new QHBoxLayout(btnRow);
            btnLayout->setContentsMargins(0, 0, 0, 0);
            btnLayout->setSpacing(8);
            btnLayout->addWidget(refreshButton, 1);
            btnLayout->addWidget(stopAllButton, 1);
            mainLayout->addWidget(btnRow);

            mainLayout->addWidget(connectionStatusLabel);
            mainLayout->addWidget(statusLabel);

            mainLayout->addWidget(new QLabel(QCoreApplication::translate("Nodes::DAWControllerInterface",
                "播放器列表 (每行一个控制通道, 点击图标播放/停止):")));
            playlistWidget->setMinimumHeight(160);
            playlistWidget->setSelectionMode(QAbstractItemView::SingleSelection);
            mainLayout->addWidget(playlistWidget, 1);

            setMinimumSize(320, 460);
        }

    public:
        QLineEdit* hostEdit = new QLineEdit("127.0.0.1");

        /**
         * @brief 更新连接状态显示
         * @param connected 连接状态（HTTP 接口可达）
         */
        void updateConnectionStatus(bool connected) {
            connectionStatusLabel->setChecked(connected);
            connectionStatusLabel->setText(connected
                ? QCoreApplication::translate("Nodes::DAWControllerInterface", "连接: 已连接")
                : QCoreApplication::translate("Nodes::DAWControllerInterface", "连接: 未连接"));
            connectionStatusLabel->setStyleSheet(connected
                ? QStringLiteral("color: green; font-weight: bold;")
                : QStringLiteral("color: red; font-weight: bold;"));
        }

    private:
        QLabel *hostLabel = new QLabel(QCoreApplication::translate("Nodes::DAWControllerInterface", "主机地址:"));

    public:
        QPushButton* refreshButton = new QPushButton();
        QPushButton* stopAllButton = new QPushButton();
        QPushButton *connectionStatusLabel = new QPushButton(QCoreApplication::translate("Nodes::DAWControllerInterface", "断开"));
        QLabel *statusLabel = new QLabel();
        QListWidget *playlistWidget = new QListWidget();
    };
}
