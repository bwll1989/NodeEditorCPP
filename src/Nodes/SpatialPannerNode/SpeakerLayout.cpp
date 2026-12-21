#include "SpeakerLayout.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Nodes
{
    namespace
    {
        // 凸包在计算平面（XY，Z 为高度）上的二维叉积
        double cross2(const QVector3D& a, const QVector3D& b, const QVector3D& c)
        {
            return (b.x() - a.x()) * (c.y() - a.y())
                 - (b.y() - a.y()) * (c.x() - a.x());
        }
    }

    SpeakerLayout::SpeakerLayout(QObject* parent)
        : QObject(parent)
    {
        applyDefaultLayout();
    }

    void SpeakerLayout::setSelectedIndex(int index)
    {
        if (index < -1 || index >= count()) {
            return;
        }
        if (m_selected == index) {
            return;
        }
        m_selected = index;
        Q_EMIT selectionChanged(index);
    }

    void SpeakerLayout::setSpeakerPosition(int index, const QVector3D& position)
    {
        if (index < 0 || index >= count()) {
            return;
        }
        if (m_speakers[static_cast<size_t>(index)].position == position) {
            return;
        }
        m_speakers[static_cast<size_t>(index)].position = position;
        Q_EMIT layoutChanged();
    }

    void SpeakerLayout::setSpeakerCalibration(int index, double linearGain, double delayMs)
    {
        if (index < 0 || index >= count()) {
            return;
        }
        Speaker& sp = m_speakers[static_cast<size_t>(index)];
        sp.gainCalib = qMax(0.0, linearGain);
        sp.delayMs = qMax(0.0, delayMs);
        Q_EMIT layoutChanged();
    }

    void SpeakerLayout::addSpeaker(const QVector3D& position)
    {
        Speaker sp;
        sp.position = position;
        sp.id = m_nextId++;
        sp.name = QStringLiteral("SPK%1").arg(sp.id);
        m_speakers.append(sp);
        m_selected = m_speakers.size() - 1;
        Q_EMIT layoutChanged();
        Q_EMIT selectionChanged(m_selected);
    }

    void SpeakerLayout::removeSpeaker(int index)
    {
        if (index < 0 || index >= count()) {
            return;
        }
        m_speakers.removeAt(index);
        if (m_selected >= count()) {
            m_selected = count() - 1;
        }
        Q_EMIT layoutChanged();
        Q_EMIT selectionChanged(m_selected);
    }

    void SpeakerLayout::clear()
    {
        m_speakers.clear();
        m_selected = -1;
        Q_EMIT layoutChanged();
        Q_EMIT selectionChanged(-1);
    }

    void SpeakerLayout::resetToDefault()
    {
        m_rolloffDb = 4.0;
        m_spatialBlur = 0.35;
        m_nextId = 1;
        m_speakers.clear();
        applyDefaultLayout();
    }

    void SpeakerLayout::applyDefaultLayout()
    {
        // 半径 4 米的 8 只水平环绕阵列（听者在原点，Z 为高度）
        // 便于直接演示 DBAP 的"声源绕圈→增益在相邻扬声器间流动"。
        constexpr int kCount = 8;
        constexpr double kRadius = 4.0;
        constexpr double kHeight = 1.2;
        for (int i = 0; i < kCount; ++i) {
            const double angle = (2.0 * 3.14159265358979323846 * i) / kCount;
            Speaker sp;
            sp.position = QVector3D(
                static_cast<float>(kRadius * std::cos(angle)),
                static_cast<float>(kRadius * std::sin(angle)),
                static_cast<float>(kHeight));
            sp.id = m_nextId++;
            sp.name = QStringLiteral("SPK%1").arg(sp.id);
            m_speakers.append(sp);
        }
        m_selected = 0;
        Q_EMIT layoutChanged();
        Q_EMIT selectionChanged(m_selected);
    }

    void SpeakerLayout::setRolloffDb(double db)
    {
        const double next = qBound(0.0, db, 48.0);
        if (qFuzzyCompare(m_rolloffDb, next)) {
            return;
        }
        m_rolloffDb = next;
        Q_EMIT layoutChanged();
    }

    void SpeakerLayout::setSpatialBlur(double meters)
    {
        const double next = qBound(0.0, meters, 10.0);
        if (qFuzzyCompare(m_spatialBlur, next)) {
            return;
        }
        m_spatialBlur = next;
        Q_EMIT layoutChanged();
    }

    int SpeakerLayout::findSpeakerIndexById(int id) const
    {
        for (int i = 0; i < count(); ++i) {
            if (m_speakers[static_cast<size_t>(i)].id == id) {
                return i;
            }
        }
        return -1;
    }

    QVector3D SpeakerLayout::projectToHull(const QVector3D& source, double* outsideDistance) const
    {
        if (outsideDistance) {
            *outsideDistance = 0.0;
        }
        if (count() < 3) {
            return source;
        }

        // Andrew monotone chain，按 XY 排序
        QVector<QVector3D> sorted;
        sorted.reserve(count());
        for (const Speaker& sp : m_speakers) {
            sorted.append(sp.position);
        }
        std::sort(sorted.begin(), sorted.end(), [](const QVector3D& a, const QVector3D& b) {
            if (!qFuzzyCompare(a.x(), b.x())) {
                return a.x() < b.x();
            }
            return a.y() < b.y();
        });
        QVector<QVector3D> pts;
        for (const QVector3D& v : sorted) {
            if (pts.isEmpty() || !qFuzzyCompare(v.x(), pts.last().x())
                || !qFuzzyCompare(v.y(), pts.last().y())) {
                pts.append(v);
            }
        }
        if (pts.size() < 3) {
            return source;
        }

        QVector<QVector3D> lower, upper;
        for (const QVector3D& v : pts) {
            while (lower.size() >= 2
                   && cross2(lower[lower.size() - 2], lower.last(), v) <= 0.0) {
                lower.removeLast();
            }
            lower.append(v);
        }
        for (int i = pts.size() - 1; i >= 0; --i) {
            const QVector3D& v = pts[static_cast<size_t>(i)];
            while (upper.size() >= 2
                   && cross2(upper[upper.size() - 2], upper.last(), v) <= 0.0) {
                upper.removeLast();
            }
            upper.append(v);
        }
        lower.removeLast();
        upper.removeLast();
        QVector<QVector3D> hull = lower;
        hull.append(upper);
        if (hull.size() < 3) {
            return source;
        }

        bool inside = true;
        for (int i = 0; i < hull.size(); ++i) {
            const QVector3D& a = hull[static_cast<size_t>(i)];
            const QVector3D& b = hull[static_cast<size_t>((i + 1) % hull.size())];
            if (cross2(a, b, source) < 0.0) {
                inside = false;
                break;
            }
        }
        if (inside) {
            return source;
        }

        // 射影到最近的凸包边（保留声源高度）
        QVector3D best = source;
        double bestD2 = std::numeric_limits<double>::max();
        for (int i = 0; i < hull.size(); ++i) {
            const QVector3D a = hull[static_cast<size_t>(i)];
            const QVector3D b = hull[static_cast<size_t>((i + 1) % hull.size())];
            const double dx = b.x() - a.x();
            const double dy = b.y() - a.y();
            const double len2 = dx * dx + dy * dy;
            if (len2 < 1e-12) {
                continue;
            }
            double t = ((source.x() - a.x()) * dx + (source.y() - a.y()) * dy) / len2;
            t = qBound(0.0, t, 1.0);
            QVector3D proj(a.x() + t * dx, a.y() + t * dy, source.z());
            const double ox = proj.x() - source.x();
            const double oy = proj.y() - source.y();
            const double d2 = ox * ox + oy * oy;
            if (d2 < bestD2) {
                bestD2 = d2;
                best = proj;
            }
        }
        if (outsideDistance) {
            *outsideDistance = std::sqrt(bestD2);
        }
        return best;
    }

    QVector<double> SpeakerLayout::rawWeights(const QVector3D& source) const
    {
        QVector<double> weights(count(), 0.0);
        if (count() == 0) {
            return weights;
        }

        double outside = 0.0;
        const QVector3D effective = projectToHull(source, &outside);
        const double exponent = m_rolloffDb / (20.0 * std::log10(2.0));
        const double blur2 = m_spatialBlur * m_spatialBlur;
        // 凸包外声源做温和衰减，避免远处仍"满场响"
        const double outsideFactor = std::exp(-outside * 0.5);

        for (int i = 0; i < count(); ++i) {
            const Speaker& sp = m_speakers[static_cast<size_t>(i)];
            const double dx = sp.position.x() - effective.x();
            const double dy = sp.position.y() - effective.y();
            const double dz = sp.position.z() - effective.z();
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz + blur2);
            if (dist < 1e-6) {
                weights[static_cast<size_t>(i)] = 1e6 * sp.gainCalib;
                continue;
            }
            weights[static_cast<size_t>(i)] =
                sp.gainCalib * outsideFactor * std::pow(dist, -exponent);
        }
        return weights;
    }

    QVector<float> SpeakerLayout::computeGains(const QVector3D& source) const
    {
        const QVector<double> weights = rawWeights(source);
        QVector<float> gains(count(), 0.0f);
        double sumSquares = 0.0;
        for (double w : weights) {
            sumSquares += w * w;
        }
        if (sumSquares <= 1e-18) {
            return gains;
        }
        const double norm = 1.0 / std::sqrt(sumSquares);
        for (int i = 0; i < count(); ++i) {
            gains[static_cast<size_t>(i)] =
                static_cast<float>(weights[static_cast<size_t>(i)] * norm);
        }
        return gains;
    }

    QVector<float> SpeakerLayout::distances(const QVector3D& source) const
    {
        QVector<float> result(count(), 0.0f);
        for (int i = 0; i < count(); ++i) {
            result[static_cast<size_t>(i)] =
                float((source - m_speakers[static_cast<size_t>(i)].position).length());
        }
        return result;
    }

    QJsonObject SpeakerLayout::toJson() const
    {
        QJsonObject obj;
        obj.insert(QStringLiteral("rolloff"), m_rolloffDb);
        obj.insert(QStringLiteral("blur"), m_spatialBlur);
        obj.insert(QStringLiteral("nextId"), m_nextId);
        obj.insert(QStringLiteral("selected"), m_selected);

        QJsonArray arr;
        for (const Speaker& sp : m_speakers) {
            QJsonObject item;
            item.insert(QStringLiteral("id"), sp.id);
            QJsonArray pos;
            pos.append(sp.position.x());
            pos.append(sp.position.y());
            pos.append(sp.position.z());
            item.insert(QStringLiteral("pos"), pos);
            item.insert(QStringLiteral("calib"), sp.gainCalib);
            item.insert(QStringLiteral("delayMs"), sp.delayMs);
            item.insert(QStringLiteral("name"), sp.name);
            arr.append(item);
        }
        obj.insert(QStringLiteral("speakers"), arr);
        return obj;
    }

    void SpeakerLayout::fromJson(const QJsonObject& obj)
    {
        m_rolloffDb = qBound(0.0, obj.value(QStringLiteral("rolloff")).toDouble(4.0), 48.0);
        m_spatialBlur = qBound(0.0, obj.value(QStringLiteral("blur")).toDouble(0.35), 10.0);
        m_nextId = qMax(1, obj.value(QStringLiteral("nextId")).toInt(1));

        m_speakers.clear();
        const QJsonArray arr = obj.value(QStringLiteral("speakers")).toArray();
        for (const QJsonValue& v : arr) {
            const QJsonObject item = v.toObject();
            Speaker sp;
            sp.id = item.value(QStringLiteral("id")).toInt(m_nextId);
            const QJsonArray pos = item.value(QStringLiteral("pos")).toArray();
            if (pos.size() >= 3) {
                sp.position = QVector3D(
                    static_cast<float>(pos.at(0).toDouble()),
                    static_cast<float>(pos.at(1).toDouble()),
                    static_cast<float>(pos.at(2).toDouble()));
            }
            sp.gainCalib = qMax(0.0, item.value(QStringLiteral("calib")).toDouble(1.0));
            sp.delayMs = qMax(0.0, item.value(QStringLiteral("delayMs")).toDouble(0.0));
            sp.name = item.value(QStringLiteral("name")).toString(
                QStringLiteral("SPK%1").arg(sp.id));
            m_speakers.append(sp);
            m_nextId = qMax(m_nextId, sp.id + 1);
        }
        m_selected = obj.value(QStringLiteral("selected")).toInt(-1);
        if (m_selected >= count()) {
            m_selected = count() - 1;
        }
        Q_EMIT layoutChanged();
        Q_EMIT selectionChanged(m_selected);
    }
}
