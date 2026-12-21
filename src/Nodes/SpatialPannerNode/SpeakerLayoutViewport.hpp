#pragma once

// 扬声器布局 3D 编辑视口。
// 相机/射线拾取/拖拽/轴约束算法移植自 CurveViewport（经项目验证的成熟实现），
// 但渲染与数据模型针对"无序点云 + 声源 marker"重写，不依赖 CurvePath，
// 因此不受曲线家族三份副本哨兵约束。

#include "SpeakerLayout.hpp"

#include <QOpenGLBuffer>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>
#include <QPointer>

class QPainter;

class SpeakerLayoutViewport : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core
{
    Q_OBJECT

public:
    explicit SpeakerLayoutViewport(QWidget* parent = nullptr);
    ~SpeakerLayoutViewport() override;

    void setLayout(Nodes::SpeakerLayout* layout);
    Nodes::SpeakerLayout* layout() const { return m_layout; }

    /** 声源位置 marker（每帧刷新，只读显示，不参与拾取）。 */
    void setSourcePosition(const QVector3D& position, bool visible);

    /** 是否绘制声源到各扬声器的距离连线（DBAP 可视化）。 */
    void setShowRays(bool show);

    void frameAll(bool resetAngles = true);
    void releaseResources();

    enum class AxisLock { None, X, Y, Z };

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int width, int height) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    struct Mesh
    {
        QList<float> lines;
        QList<float> triangles;
        void addVertex(QList<float>* target, const QVector3D& position, const QVector3D& color);
        void addLine(const QVector3D& a, const QVector3D& b, const QVector3D& color);
        void addTriangle(const QVector3D& a, const QVector3D& b, const QVector3D& c, const QVector3D& color);
        void addQuad(const QVector3D& center, const QVector3D& right, const QVector3D& up, const QVector3D& color);
    };

    void updateCamera();
    void appendGrid(Mesh* mesh) const;
    void appendSpeakers(Mesh* mesh) const;
    void appendRays(Mesh* mesh) const;
    void appendPoint(Mesh* mesh, const QVector3D& position, const QVector3D& color, float pixelSize) const;
    void appendAxes(Mesh* mesh, const QVector3D& origin, float length) const;
    void appendLineVertical(Mesh* mesh, const QVector3D& position, const QVector3D& color) const;
    void drawMesh(const Mesh& mesh, const QMatrix4x4& mvp, float lineWidth = 1.0f);
    void paintNavigationGizmo(QPainter* painter) const;
    void paintReadout(QPainter* painter) const;
    void paintLabels(QPainter* painter) const;

    bool projectToScreen(const QVector3D& world, QPointF* screen) const;
    int pickSpeaker(const QPoint& position) const;
    AxisLock pickAxis(const QPoint& position) const;
    bool rayFrom(const QPoint& position, QVector3D* origin, QVector3D* direction) const;
    bool intersectPlane(const QVector3D& origin, const QVector3D& direction,
                        const QVector3D& planePoint, const QVector3D& planeNormal,
                        QVector3D* hit) const;
    bool dragPosition(const QPoint& position, QVector3D* result) const;
    float worldPerPixel(float distance) const;
    void applyAxisLock(QVector3D* position) const;
    void alignView(const QVector3D& fromDirection);
    void showContextMenu(const QPoint& position);
    void addSpeakerOnGround(const QPoint& position);
    QPointF navigationCenter() const;
    int navigationAt(const QPoint& position) const;

    QPointer<Nodes::SpeakerLayout> m_layout;
    QVector3D m_sourcePosition;
    bool m_sourceVisible = false;
    bool m_showRays = true;

    QOpenGLShaderProgram* m_program = nullptr;
    QOpenGLVertexArrayObject m_vao;
    QOpenGLBuffer m_vbo{ QOpenGLBuffer::VertexBuffer };
    int m_mvpLocation = -1;
    bool m_glReady = false;

    QVector3D m_target{ 0.0f, 0.0f, 1.0f };
    QVector3D m_eye;
    QVector3D m_forward{ 0, 1, 0 };
    QVector3D m_right{ 1, 0, 0 };
    QVector3D m_up{ 0, 0, 1 };
    QMatrix4x4 m_view;
    QMatrix4x4 m_projection;
    float m_yaw = -55.0f;
    float m_pitch = 28.0f;
    float m_distance = 14.0f;
    QVector3D m_upHint{ 0, 0, 1 };
    bool m_orthographic = false;
    int m_navHover = -1;

    bool m_draggingPoint = false;
    bool m_orbiting = false;
    bool m_panning = false;
    bool m_rightMoved = false;
    int m_rightDistance = 0;
    QPoint m_lastMouse;
    QVector3D m_pressPosition;
    QVector3D m_dragOffset;
    float m_pressT = 0.0f;
    int m_hoverIndex = -1;
    AxisLock m_axis = AxisLock::None;
    AxisLock m_dragAxis = AxisLock::None;
};
