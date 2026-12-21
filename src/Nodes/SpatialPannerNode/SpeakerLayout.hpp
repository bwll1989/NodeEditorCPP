#pragma once

// 空间音频扬声器布局数据模型 + DBAP 增益计算。
// 独立实现（有意不复用 CurvePath——扬声器是无序点云，无插值/闭合/弧长语义），
// 因此不受 tools/audit/check_curve_copies.py 的曲线家族副本哨兵约束。

#include <QObject>
#include <QJsonObject>
#include <QJsonArray>
#include <QString>
#include <QVector>
#include <QVector3D>
#include <QList>

namespace Nodes
{
    struct Speaker
    {
        QVector3D position;      // 世界坐标（米）
        double gainCalib = 1.0;  // 扬声器灵敏度校准（线性增益）
        double delayMs = 0.0;    // 距离对齐延时（毫秒，预留给 DSP）
        int id = 0;              // 稳定编号，删除时不重排其余扬声器
        QString name;
    };

    /**
     * @brief 扬声器点云 + DBAP(Distance-Based Amplitude Panning)增益求解。
     *
     * DBAP 公式（Lossius/Baltazar/de la Hogue, ICMC 2009）：
     *   d_i = |P_s - P_i|（含 spatial blur rs 防除零）
     *   w_i = gcalib_i / d_i^a,  a = R / (20 log10 2)
     *   g_i = w_i / sqrt(sum w_j^2)   =>  sum g_i^2 = 1（等功率）
     * 声源落到凸包外时，先投影到凸包边界再算距离，返回超出距离供上层做衰减。
     */
    class SpeakerLayout : public QObject
    {
        Q_OBJECT

    public:
        explicit SpeakerLayout(QObject* parent = nullptr);

        const QList<Speaker>& speakers() const { return m_speakers; }
        int count() const { return m_speakers.size(); }
        int selectedIndex() const { return m_selected; }

        void setSelectedIndex(int index);
        void setSpeakerPosition(int index, const QVector3D& position);
        void setSpeakerCalibration(int index, double linearGain, double delayMs);
        void addSpeaker(const QVector3D& position);
        void removeSpeaker(int index);
        void clear();
        void resetToDefault();

        /// 一层 5.1 + 顶置 4 只的演示布局（米），便于开箱试听
        void applyDefaultLayout();

        /** 按声源世界坐标算每只扬声器的线性增益（DBAP）。返回顺序与 speakers() 一致。 */
        QVector<float> computeGains(const QVector3D& source) const;

        /** 声源到各扬声器距离（米），用于视口可视化连线粗细。 */
        QVector<float> distances(const QVector3D& source) const;

        /** DBAP 参数（存盘随布局持久化） */
        double rolloffDb() const { return m_rolloffDb; }
        void setRolloffDb(double db);
        double spatialBlur() const { return m_spatialBlur; }
        void setSpatialBlur(double meters);

        QJsonObject toJson() const;
        void fromJson(const QJsonObject& obj);

    signals:
        void layoutChanged();
        void selectionChanged(int index);

    private:
        int findSpeakerIndexById(int id) const;
        QVector<double> rawWeights(const QVector3D& source) const;
        QVector3D projectToHull(const QVector3D& source, double* outsideDistance) const;

        QList<Speaker> m_speakers;
        int m_selected = -1;
        int m_nextId = 1;
        double m_rolloffDb = 4.0;    // 室内典型 3~5 dB/倍距
        double m_spatialBlur = 0.35; // 米
    };
}
