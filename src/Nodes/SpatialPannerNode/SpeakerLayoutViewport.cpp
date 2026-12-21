#include "SpeakerLayoutViewport.hpp"

#include <QCoreApplication>
#include <QFont>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPainter>
#include <QToolTip>
#include <QWheelEvent>

#include <QtMath>

#include <algorithm>
#include <cmath>

namespace
{
const char* kVertexShader = R"(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aColor;
uniform mat4 uMvp;
out vec3 vColor;
void main() {
    gl_Position = uMvp * vec4(aPos, 1.0);
    vColor = aColor;
}
)";

const char* kFragmentShader = R"(#version 330 core
in vec3 vColor;
out vec4 fragColor;
void main() {
    fragColor = vec4(vColor, 1.0);
}
)";

QVector3D rgb(int r, int g, int b)
{
    return QVector3D(r / 255.0f, g / 255.0f, b / 255.0f);
}

struct NavigationBall
{
    QVector3D direction;
    QPointF center;
    float facing = 0.0f;
    float radius = 0.0f;
    int index = 0;
    QString label;
    QColor color;
};

QString navigationName(int index)
{
    switch (index) {
    case 0: return QStringLiteral("Right");
    case 1: return QStringLiteral("Left");
    case 2: return QStringLiteral("Front");
    case 3: return QStringLiteral("Back");
    case 4: return QStringLiteral("Top");
    case 5: return QStringLiteral("Bottom");
    default: return {};
    }
}

QList<NavigationBall> navigationBalls(const QPointF& center, const QVector3D& right,
                                      const QVector3D& up, const QVector3D& forward, int hover)
{
    static const QVector3D kDirections[6] = {
        QVector3D(1, 0, 0), QVector3D(-1, 0, 0),
        QVector3D(0, 1, 0), QVector3D(0, -1, 0),
        QVector3D(0, 0, 1), QVector3D(0, 0, -1),
    };
    static const QColor kColors[6] = {
        QColor(214, 64, 64), QColor(122, 48, 48),
        QColor(64, 186, 96), QColor(40, 108, 58),
        QColor(58, 138, 214), QColor(40, 74, 118),
    };
    static const char* kLabels[6] = { "X", "", "Y", "", "Z", "" };
    constexpr float kArm = 34.0f;
    QList<NavigationBall> balls;
    for (int index = 0; index < 6; ++index) {
        NavigationBall ball;
        ball.index = index;
        ball.direction = kDirections[index];
        ball.facing = QVector3D::dotProduct(kDirections[index], -forward);
        const float screenX = QVector3D::dotProduct(kDirections[index], right);
        const float screenY = QVector3D::dotProduct(kDirections[index], up);
        ball.center = QPointF(center.x() + screenX * kArm, center.y() - screenY * kArm);
        const bool positive = kLabels[index][0] != '\0';
        ball.radius = (positive ? 12.0f : 8.5f) + (hover == index ? 1.6f : 0.0f);
        QColor color = kColors[index];
        if (ball.facing < 0.0f) {
            color = color.darker(145);
        }
        if (hover == index) {
            color = color.lighter(125);
        }
        ball.color = color;
        ball.label = QString::fromLatin1(kLabels[index]);
        balls.push_back(ball);
    }
    std::sort(balls.begin(), balls.end(), [](const NavigationBall& a, const NavigationBall& b) {
        return a.facing < b.facing;
    });
    return balls;
}

float screenDistance(const QPointF& a, const QPointF& b)
{
    return std::hypot(float(a.x() - b.x()), float(a.y() - b.y()));
}

QVector3D axisVector(SpeakerLayoutViewport::AxisLock axis)
{
    switch (axis) {
    case SpeakerLayoutViewport::AxisLock::X: return QVector3D(1, 0, 0);
    case SpeakerLayoutViewport::AxisLock::Y: return QVector3D(0, 1, 0);
    case SpeakerLayoutViewport::AxisLock::Z: return QVector3D(0, 0, 1);
    default: return {};
    }
}
}

// ------------------------------------------------------------------ lifecycle

SpeakerLayoutViewport::SpeakerLayoutViewport(QWidget* parent)
    : QOpenGLWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setToolTip(QCoreApplication::translate("Nodes::SpeakerLayoutViewport", "左键拖动扬声器，按住 X/Y/Z 锁定轴向；双击地面添加扬声器；右键旋转，中键或 Shift+左键平移，滚轮缩放；Delete 删除选中"));
}

SpeakerLayoutViewport::~SpeakerLayoutViewport()
{
    releaseResources();
}

void SpeakerLayoutViewport::releaseResources()
{
    if (m_program) {
        delete m_program;
        m_program = nullptr;
    }
}

void SpeakerLayoutViewport::setLayout(Nodes::SpeakerLayout* layout)
{
    if (m_layout == layout) {
        return;
    }
    m_layout = layout;
    update();
}

void SpeakerLayoutViewport::setSourcePosition(const QVector3D& position, bool visible)
{
    m_sourcePosition = position;
    m_sourceVisible = visible;
    update();
}

void SpeakerLayoutViewport::setShowRays(bool show)
{
    if (m_showRays == show) {
        return;
    }
    m_showRays = show;
    update();
}

// ------------------------------------------------------------------ GL

void SpeakerLayoutViewport::Mesh::addVertex(QList<float>* target, const QVector3D& position, const QVector3D& color)
{
    target->push_back(position.x());
    target->push_back(position.y());
    target->push_back(position.z());
    target->push_back(color.x());
    target->push_back(color.y());
    target->push_back(color.z());
}

void SpeakerLayoutViewport::Mesh::addLine(const QVector3D& a, const QVector3D& b, const QVector3D& color)
{
    addVertex(&lines, a, color);
    addVertex(&lines, b, color);
}

void SpeakerLayoutViewport::Mesh::addTriangle(const QVector3D& a, const QVector3D& b, const QVector3D& c, const QVector3D& color)
{
    addVertex(&triangles, a, color);
    addVertex(&triangles, b, color);
    addVertex(&triangles, c, color);
}

void SpeakerLayoutViewport::Mesh::addQuad(const QVector3D& center, const QVector3D& right,
                                          const QVector3D& up, const QVector3D& color)
{
    const QVector3D a = center - right - up;
    const QVector3D b = center + right - up;
    const QVector3D c = center + right + up;
    const QVector3D d = center - right + up;
    addTriangle(a, b, c, color);
    addTriangle(a, c, d, color);
}

void SpeakerLayoutViewport::initializeGL()
{
    if (!initializeOpenGLFunctions()) {
        return;
    }
    m_program = new QOpenGLShaderProgram();
    if (!m_program->addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader)
        || !m_program->addShaderFromSourceCode(QOpenGLShader::Fragment, kFragmentShader)
        || !m_program->link()) {
        delete m_program;
        m_program = nullptr;
        return;
    }
    m_mvpLocation = m_program->uniformLocation("uMvp");
    m_vao.create();
    m_vbo.create();
    m_vao.bind();
    m_vbo.bind();
    m_vbo.setUsagePattern(QOpenGLBuffer::DynamicDraw);
    m_program->bind();
    m_program->enableAttributeArray(0);
    m_program->setAttributeBuffer(0, GL_FLOAT, 0, 3, 6 * int(sizeof(float)));
    m_program->enableAttributeArray(1);
    m_program->setAttributeBuffer(1, GL_FLOAT, 3 * int(sizeof(float)), 3, 6 * int(sizeof(float)));
    m_vao.release();
    m_vbo.release();
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_MULTISAMPLE);
    glDisable(GL_CULL_FACE);
    m_glReady = true;
    if (QOpenGLContext* ctx = context()) {
        connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this,
                &SpeakerLayoutViewport::releaseResources, Qt::DirectConnection);
    }
}

void SpeakerLayoutViewport::resizeGL(int width, int height)
{
    const qreal ratio = devicePixelRatioF();
    glViewport(0, 0, int(width * ratio), int(std::max(height, 1) * ratio));
}

void SpeakerLayoutViewport::paintGL()
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.beginNativePainting();
    if (!m_glReady) {
        glClearColor(0.10f, 0.11f, 0.13f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        painter.endNativePainting();
        return;
    }

    updateCamera();
    const qreal ratio = devicePixelRatioF();
    glViewport(0, 0, int(width() * ratio), int(std::max(height(), 1) * ratio));
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glClearColor(0.10f, 0.11f, 0.13f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    Mesh baseMesh;
    appendGrid(&baseMesh);
    drawMesh(baseMesh, m_projection * m_view, 1.0f);

    Mesh rayMesh;
    appendRays(&rayMesh);
    drawMesh(rayMesh, m_projection * m_view, 1.0f);

    Mesh speakerMesh;
    appendSpeakers(&speakerMesh);
    drawMesh(speakerMesh, m_projection * m_view, 1.0f);

    painter.endNativePainting();
    paintNavigationGizmo(&painter);
    paintLabels(&painter);
    paintReadout(&painter);
}

void SpeakerLayoutViewport::updateCamera()
{
    const float yaw = qDegreesToRadians(m_yaw);
    const float pitch = qDegreesToRadians(m_pitch);
    const QVector3D offset(
        m_distance * std::cos(pitch) * std::cos(yaw),
        m_distance * std::cos(pitch) * std::sin(yaw),
        m_distance * std::sin(pitch));
    m_eye = m_target + offset;
    m_forward = (m_target - m_eye).normalized();
    QVector3D upHint = m_upHint;
    m_right = QVector3D::crossProduct(m_forward, upHint);
    if (m_right.lengthSquared() < 1.0e-8f) {
        upHint = std::abs(m_forward.z()) > 0.9f ? QVector3D(0, 1, 0) : QVector3D(0, 0, 1);
        m_right = QVector3D::crossProduct(m_forward, upHint);
    }
    m_right.normalize();
    m_up = QVector3D::crossProduct(m_right, m_forward).normalized();

    m_view.setToIdentity();
    m_view.lookAt(m_eye, m_target, m_up);
    const float aspect = float(std::max(width(), 1)) / float(std::max(height(), 1));
    const float halfHeight = m_distance * std::tan(qDegreesToRadians(22.5f));
    m_projection.setToIdentity();
    if (m_orthographic) {
        const float halfWidth = halfHeight * aspect;
        m_projection.ortho(-halfWidth, halfWidth, -halfHeight, halfHeight, 0.05f, 800.0f);
    } else {
        m_projection.perspective(45.0f, aspect, 0.05f, 800.0f);
    }
}

void SpeakerLayoutViewport::appendGrid(Mesh* mesh) const
{
    const QVector3D minor = rgb(46, 52, 64);
    const QVector3D major = rgb(68, 76, 92);
    constexpr int kExtent = 20;
    for (int i = -kExtent; i <= kExtent; ++i) {
        const QVector3D color = (i % 5 == 0) ? major : minor;
        mesh->addLine(QVector3D(float(-kExtent), float(i), 0), QVector3D(float(kExtent), float(i), 0), color);
        mesh->addLine(QVector3D(float(i), float(-kExtent), 0), QVector3D(float(i), float(kExtent), 0), color);
    }
    mesh->addLine(QVector3D(-kExtent, 0, 0), QVector3D(kExtent, 0, 0), rgb(196, 86, 86));
    mesh->addLine(QVector3D(0, -kExtent, 0), QVector3D(0, kExtent, 0), rgb(86, 168, 104));
    mesh->addLine(QVector3D(0, 0, 0), QVector3D(0, 0, 3), rgb(86, 146, 214));
}

void SpeakerLayoutViewport::appendPoint(Mesh* mesh, const QVector3D& position,
                                        const QVector3D& color, float pixelSize) const
{
    const float distance = std::max(0.05f, (position - m_eye).length());
    const float half = worldPerPixel(distance) * pixelSize * 0.5f;
    mesh->addQuad(position - m_forward * half, m_right * half, m_up * half, color);
}

void SpeakerLayoutViewport::appendAxes(Mesh* mesh, const QVector3D& origin, float length) const
{
    mesh->addLine(origin, origin + QVector3D(length, 0, 0), rgb(214, 90, 90));
    mesh->addLine(origin, origin + QVector3D(0, length, 0), rgb(96, 186, 112));
    mesh->addLine(origin, origin + QVector3D(0, 0, length), rgb(84, 150, 224));
}

void SpeakerLayoutViewport::appendSpeakers(Mesh* mesh) const
{
    if (!m_layout) {
        return;
    }
    const QList<Nodes::Speaker>& speakers = m_layout->speakers();

    // 阵列连线（虚线语义用低亮度实线近似）：把扬声器按顺序围成环，帮助看清布局
    if (speakers.size() >= 2) {
        const QVector3D linkColor = rgb(60, 92, 92);
        for (int i = 0; i < speakers.size(); ++i) {
            const QVector3D a = speakers.at(static_cast<size_t>(i)).position;
            const QVector3D b = speakers.at(static_cast<size_t>((i + 1) % speakers.size())).position;
            mesh->addLine(a, b, linkColor);
        }
    }

    for (int i = 0; i < speakers.size(); ++i) {
        const Nodes::Speaker& sp = speakers.at(static_cast<size_t>(i));
        const bool selected = (i == m_layout->selectedIndex());
        const QVector3D color = selected ? rgb(255, 196, 72)
                              : (i == m_hoverIndex ? rgb(120, 200, 255) : rgb(96, 214, 170));
        appendPoint(mesh, sp.position, color, selected ? 15.0f : 11.0f);
        // 竖直短杆显示扬声器高度
        appendLineVertical(mesh, sp.position, rgb(70, 120, 100));
    }

    // 坐标轴长度取场景尺度的一小部分（米），与相机距离无关
    const float axisLen = qBound(0.4f, m_distance * 0.08f, 2.0f);
    if (m_layout->selectedIndex() >= 0 && m_layout->selectedIndex() < speakers.size()) {
        const QVector3D origin = speakers.at(static_cast<size_t>(m_layout->selectedIndex())).position;
        appendAxes(mesh, origin, axisLen);
    }

    // 声源 marker
    if (m_sourceVisible) {
        appendPoint(mesh, m_sourcePosition, rgb(255, 92, 92), 13.0f);
        appendAxes(mesh, m_sourcePosition, axisLen);
    }
}

void SpeakerLayoutViewport::appendLineVertical(Mesh* mesh, const QVector3D& position, const QVector3D& color) const
{
    mesh->addLine(position, QVector3D(position.x(), position.y(), 0.0f), color);
}

void SpeakerLayoutViewport::appendRays(Mesh* mesh) const
{
    if (!m_showRays || !m_layout || !m_sourceVisible) {
        return;
    }
    const QVector<float> gains = m_layout->computeGains(m_sourcePosition);
    const QList<Nodes::Speaker>& speakers = m_layout->speakers();
    for (int i = 0; i < speakers.size() && i < gains.size(); ++i) {
        // 连线亮度随增益变化：增益越大越亮，直观显示 DBAP 能量分布
        const float g = gains[static_cast<size_t>(i)];
        mesh->addLine(m_sourcePosition, speakers.at(static_cast<size_t>(i)).position,
                      rgb(int(40 + 180 * g), int(70 + 130 * g), int(60 + 90 * g)));
    }
}

void SpeakerLayoutViewport::drawMesh(const Mesh& mesh, const QMatrix4x4& mvp, float lineWidth)
{
    if (m_mvpLocation < 0) {
        return;
    }
    m_program->bind();
    m_program->setUniformValue(m_mvpLocation, mvp);
    m_vao.bind();

    if (!mesh.lines.isEmpty()) {
        m_vbo.bind();
        m_vbo.allocate(mesh.lines.constData(), mesh.lines.size() * int(sizeof(float)));
        m_program->setAttributeBuffer(0, GL_FLOAT, 0, 3, 6 * int(sizeof(float)));
        m_program->setAttributeBuffer(1, GL_FLOAT, 3 * int(sizeof(float)), 3, 6 * int(sizeof(float)));
        glLineWidth(lineWidth);
        glDrawArrays(GL_LINES, 0, mesh.lines.size() / 6);
        m_vbo.release();
    }
    if (!mesh.triangles.isEmpty()) {
        m_vbo.bind();
        m_vbo.allocate(mesh.triangles.constData(), mesh.triangles.size() * int(sizeof(float)));
        m_program->setAttributeBuffer(0, GL_FLOAT, 0, 3, 6 * int(sizeof(float)));
        m_program->setAttributeBuffer(1, GL_FLOAT, 3 * int(sizeof(float)), 3, 6 * int(sizeof(float)));
        glDrawArrays(GL_TRIANGLES, 0, mesh.triangles.size() / 6);
        m_vbo.release();
    }
    m_vao.release();
}

void SpeakerLayoutViewport::paintNavigationGizmo(QPainter* painter) const
{
    const QPointF center = navigationCenter();
    const QList<NavigationBall> balls = navigationBalls(center, m_right, m_up, m_forward, m_navHover);
    for (const NavigationBall& ball : balls) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(ball.color);
        painter->drawEllipse(ball.center, ball.radius, ball.radius);
        if (!ball.label.isEmpty()) {
            painter->setPen(Qt::white);
            painter->setFont(QFont(QStringLiteral("Sans Serif"), 8));
            painter->drawText(QRectF(ball.center.x() - ball.radius, ball.center.y() - ball.radius,
                                     ball.radius * 2, ball.radius * 2),
                              Qt::AlignCenter, ball.label);
        }
    }
}

void SpeakerLayoutViewport::paintLabels(QPainter* painter) const
{
    if (!m_layout) {
        return;
    }
    const QList<Nodes::Speaker>& speakers = m_layout->speakers();
    painter->setFont(QFont(QStringLiteral("Sans Serif"), 9));
    for (int i = 0; i < speakers.size(); ++i) {
        QPointF screen;
        if (!projectToScreen(speakers.at(static_cast<size_t>(i)).position, &screen)) {
            continue;
        }
        painter->setPen(i == m_layout->selectedIndex() ? QColor(255, 196, 72) : QColor(220, 232, 240));
        const QString label = speakers.at(static_cast<size_t>(i)).name.isEmpty()
            ? QString::number(i + 1) : speakers.at(static_cast<size_t>(i)).name;
        painter->drawText(QRectF(screen.x() + 8, screen.y() - 20, 60, 18), Qt::AlignLeft | Qt::AlignVCenter, label);
    }
    if (m_sourceVisible) {
        QPointF screen;
        if (projectToScreen(m_sourcePosition, &screen)) {
            painter->setPen(QColor(255, 110, 110));
            painter->drawText(QRectF(screen.x() + 8, screen.y() - 20, 60, 18),
                              Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("SRC"));
        }
    }
}

void SpeakerLayoutViewport::paintReadout(QPainter* painter) const
{
    painter->setPen(QColor(180, 194, 210));
    painter->setFont(QFont(QStringLiteral("Sans Serif"), 9));
    int y = height() - 10;
    if (m_layout) {
        const int sel = m_layout->selectedIndex();
        const QList<Nodes::Speaker>& speakers = m_layout->speakers();
        if (sel >= 0 && sel < speakers.size()) {
            const QVector3D p = speakers.at(static_cast<size_t>(sel)).position;
            painter->drawText(12, y, QStringLiteral("SPK%1  X:%2  Y:%3  Z:%4 m")
                              .arg(sel + 1)
                              .arg(p.x(), 0, 'f', 2)
                              .arg(p.y(), 0, 'f', 2)
                              .arg(p.z(), 0, 'f', 2));
            y -= 16;
        }
        if (m_sourceVisible) {
            painter->setPen(QColor(255, 110, 110));
            painter->drawText(12, y, QStringLiteral("SRC  X:%1  Y:%2  Z:%3 m")
                              .arg(m_sourcePosition.x(), 0, 'f', 2)
                              .arg(m_sourcePosition.y(), 0, 'f', 2)
                              .arg(m_sourcePosition.z(), 0, 'f', 2));
        }
    }
}

// ------------------------------------------------------------------ picking

bool SpeakerLayoutViewport::projectToScreen(const QVector3D& world, QPointF* screen) const
{
    if (width() <= 0 || height() <= 0) {
        return false;
    }
    const QVector4D clip = (m_projection * m_view) * QVector4D(world, 1.0f);
    if (clip.w() <= 0.001f) {
        return false;
    }
    const float ndcX = clip.x() / clip.w();
    const float ndcY = clip.y() / clip.w();
    const float ndcZ = clip.z() / clip.w();
    if (ndcZ < -1.0f || ndcZ > 1.0f) {
        return false;
    }
    *screen = QPointF((ndcX * 0.5f + 0.5f) * float(width()),
                      (1.0f - (ndcY * 0.5f + 0.5f)) * float(height()));
    return true;
}

int SpeakerLayoutViewport::pickSpeaker(const QPoint& position) const
{
    if (!m_layout) {
        return -1;
    }
    int best = -1;
    float bestDistance = 16.0f;
    const QList<Nodes::Speaker>& speakers = m_layout->speakers();
    for (int i = 0; i < speakers.size(); ++i) {
        QPointF screen;
        if (!projectToScreen(speakers.at(static_cast<size_t>(i)).position, &screen)) {
            continue;
        }
        const float distance = screenDistance(screen, QPointF(position));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

SpeakerLayoutViewport::AxisLock SpeakerLayoutViewport::pickAxis(const QPoint& position) const
{
    if (!m_layout || m_layout->selectedIndex() < 0
        || m_layout->selectedIndex() >= m_layout->count()) {
        return AxisLock::None;
    }
    const QVector3D origin = m_layout->speakers().at(static_cast<size_t>(m_layout->selectedIndex())).position;
    const float length = worldPerPixel(std::max(0.05f, (origin - m_eye).length())) * 78.0f;
    QPointF start;
    if (!projectToScreen(origin, &start)) {
        return AxisLock::None;
    }
    const QPointF click(position);
    if (screenDistance(click, start) <= 14.0f) {
        return AxisLock::None;
    }
    AxisLock best = AxisLock::None;
    float bestDistance = 10.0f;
    const AxisLock axes[3] = { AxisLock::X, AxisLock::Y, AxisLock::Z };
    for (AxisLock axis : axes) {
        QPointF tip;
        if (!projectToScreen(origin + axisVector(axis) * length, &tip)) {
            continue;
        }
        const QPointF delta = tip - start;
        const float lengthSquared = float(QPointF::dotProduct(delta, delta));
        float along = 0.0f;
        if (lengthSquared > 1.0e-4f) {
            along = std::clamp(float(QPointF::dotProduct(click - start, delta) / lengthSquared), 0.0f, 1.0f);
        }
        const float distance = screenDistance(click, start + delta * along);
        if (along > 0.2f && distance < bestDistance) {
            bestDistance = distance;
            best = axis;
        }
    }
    return best;
}

bool SpeakerLayoutViewport::rayFrom(const QPoint& position, QVector3D* origin, QVector3D* direction) const
{
    if (width() <= 0 || height() <= 0) {
        return false;
    }
    const float x = (2.0f * float(position.x()) / float(width())) - 1.0f;
    const float y = 1.0f - (2.0f * float(position.y()) / float(height()));
    const QMatrix4x4 inverse = (m_projection * m_view).inverted();
    QVector4D nearPoint = inverse * QVector4D(x, y, -1.0f, 1.0f);
    QVector4D farPoint = inverse * QVector4D(x, y, 1.0f, 1.0f);
    if (std::abs(nearPoint.w()) < 1.0e-6f || std::abs(farPoint.w()) < 1.0e-6f) {
        return false;
    }
    nearPoint /= nearPoint.w();
    farPoint /= farPoint.w();
    *origin = nearPoint.toVector3D();
    *direction = (farPoint.toVector3D() - *origin).normalized();
    return true;
}

bool SpeakerLayoutViewport::intersectPlane(const QVector3D& origin, const QVector3D& direction,
                                           const QVector3D& planePoint, const QVector3D& planeNormal,
                                           QVector3D* hit) const
{
    const float denominator = QVector3D::dotProduct(direction, planeNormal);
    if (std::abs(denominator) < 1.0e-6f) {
        return false;
    }
    const float t = QVector3D::dotProduct(planePoint - origin, planeNormal) / denominator;
    if (t < 0.0f) {
        return false;
    }
    *hit = origin + direction * t;
    return true;
}

float SpeakerLayoutViewport::worldPerPixel(float distance) const
{
    const float pixels = float(std::max(height(), 1));
    const float depth = m_orthographic ? m_distance : std::max(distance, 0.05f);
    return 2.0f * depth * std::tan(qDegreesToRadians(22.5f)) / pixels;
}

void SpeakerLayoutViewport::applyAxisLock(QVector3D* position) const
{
    if (m_axis == AxisLock::X) {
        position->setY(m_pressPosition.y());
        position->setZ(m_pressPosition.z());
    } else if (m_axis == AxisLock::Y) {
        position->setX(m_pressPosition.x());
        position->setZ(m_pressPosition.z());
    } else if (m_axis == AxisLock::Z) {
        position->setX(m_pressPosition.x());
        position->setY(m_pressPosition.y());
    }
}

bool SpeakerLayoutViewport::dragPosition(const QPoint& position, QVector3D* result) const
{
    QVector3D origin;
    QVector3D direction;
    QVector3D hit;
    if (!rayFrom(position, &origin, &direction)) {
        return false;
    }
    const AxisLock axis = m_dragAxis != AxisLock::None ? m_dragAxis : m_axis;
    if (axis != AxisLock::None) {
        const QVector3D axisDir = axisVector(axis);
        QVector3D planeNormal = QVector3D::crossProduct(axisDir, QVector3D::crossProduct(axisDir, m_forward));
        if (planeNormal.lengthSquared() < 1.0e-8f) {
            planeNormal = QVector3D::crossProduct(axisDir, m_right);
        }
        planeNormal.normalize();
        if (!intersectPlane(origin, direction, m_pressPosition, planeNormal, &hit)) {
            return false;
        }
        const float travel = QVector3D::dotProduct(hit - m_pressPosition, axisDir);
        *result = m_pressPosition + axisDir * (travel - m_pressT);
        return true;
    }
    if (!intersectPlane(origin, direction, m_pressPosition, m_forward, &hit)) {
        return false;
    }
    *result = hit + m_dragOffset;
    return true;
}

// ------------------------------------------------------------------ interaction

void SpeakerLayoutViewport::mousePressEvent(QMouseEvent* event)
{
    updateCamera();
    m_lastMouse = event->pos();
    setFocus(Qt::MouseFocusReason);

    if (event->button() == Qt::MiddleButton
        || (event->button() == Qt::LeftButton && (event->modifiers() & Qt::ShiftModifier))) {
        m_panning = true;
        setCursor(Qt::SizeAllCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton
        || (event->button() == Qt::LeftButton && (event->modifiers() & Qt::AltModifier))) {
        m_orbiting = event->button() != Qt::RightButton;
        m_rightMoved = false;
        m_rightDistance = 0;
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && navigationAt(event->pos()) >= 0) {
        static const QVector3D kDirections[6] = {
            QVector3D(1, 0, 0), QVector3D(-1, 0, 0),
            QVector3D(0, 1, 0), QVector3D(0, -1, 0),
            QVector3D(0, 0, 1), QVector3D(0, 0, -1),
        };
        alignView(kDirections[navigationAt(event->pos())]);
        event->accept();
        return;
    }
    if (!m_layout || event->button() != Qt::LeftButton) {
        QOpenGLWidget::mousePressEvent(event);
        return;
    }

    const AxisLock axis = pickAxis(event->pos());
    const int index = axis == AxisLock::None ? pickSpeaker(event->pos()) : m_layout->selectedIndex();
    if (index < 0) {
        m_layout->setSelectedIndex(-1);
        return;
    }
    m_layout->setSelectedIndex(index);
    m_draggingPoint = true;
    m_dragAxis = axis;
    m_pressPosition = m_layout->speakers().at(static_cast<size_t>(index)).position;
    QVector3D origin;
    QVector3D direction;
    QVector3D hit;
    m_dragOffset = {};
    m_pressT = 0.0f;
    if (rayFrom(event->pos(), &origin, &direction)) {
        if (axis == AxisLock::None && intersectPlane(origin, direction, m_pressPosition, m_forward, &hit)) {
            m_dragOffset = m_pressPosition - hit;
        } else if (axis != AxisLock::None) {
            const QVector3D axisDir = axisVector(axis);
            QVector3D planeNormal = QVector3D::crossProduct(axisDir, QVector3D::crossProduct(axisDir, m_forward));
            if (planeNormal.lengthSquared() < 1.0e-8f) {
                planeNormal = QVector3D::crossProduct(axisDir, m_right);
            }
            planeNormal.normalize();
            if (intersectPlane(origin, direction, m_pressPosition, planeNormal, &hit)) {
                m_pressT = QVector3D::dotProduct(hit - m_pressPosition, axisDir);
            }
        }
    }
    grabMouse();
    setCursor(Qt::SizeAllCursor);
    event->accept();
}

void SpeakerLayoutViewport::mouseMoveEvent(QMouseEvent* event)
{
    updateCamera();
    const QPoint delta = event->pos() - m_lastMouse;
    m_lastMouse = event->pos();

    if (m_panning) {
        const float scale = worldPerPixel(m_distance);
        m_target -= m_right * float(delta.x()) * scale;
        m_target += m_up * float(delta.y()) * scale;
        update();
        return;
    }
    if ((event->buttons() & Qt::RightButton) || m_orbiting) {
        if (event->buttons() & Qt::RightButton) {
            m_rightDistance += std::abs(delta.x()) + std::abs(delta.y());
            m_rightMoved = m_rightDistance >= 4;
        }
        m_upHint = QVector3D(0, 0, 1);
        m_yaw -= float(delta.x()) * 0.35f;
        m_pitch = std::clamp(m_pitch + float(delta.y()) * 0.35f, -89.0f, 89.0f);
        setCursor(Qt::ClosedHandCursor);
        update();
        return;
    }
    if (m_draggingPoint && m_layout && m_layout->selectedIndex() >= 0) {
        QVector3D position;
        if (dragPosition(event->pos(), &position)) {
            if (m_dragAxis == AxisLock::None) {
                applyAxisLock(&position);
            }
            m_layout->setSpeakerPosition(m_layout->selectedIndex(), position);
        }
        return;
    }

    const int navigation = navigationAt(event->pos());
    if (navigation != m_navHover) {
        m_navHover = navigation;
        if (navigation >= 0) {
            QToolTip::showText(event->globalPosition().toPoint(), navigationName(navigation), this);
        } else {
            QToolTip::hideText();
        }
        update();
    }
    if (navigation >= 0) {
        setCursor(Qt::PointingHandCursor);
        return;
    }
    const int hover = pickSpeaker(event->pos());
    const AxisLock axis = hover < 0 ? pickAxis(event->pos()) : AxisLock::None;
    if (hover != m_hoverIndex) {
        m_hoverIndex = hover;
        update();
    }
    setCursor(hover >= 0 || axis != AxisLock::None ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void SpeakerLayoutViewport::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_draggingPoint && event->button() == Qt::LeftButton) {
        m_draggingPoint = false;
        m_dragAxis = AxisLock::None;
        releaseMouse();
        setCursor(Qt::ArrowCursor);
        update();
    }
    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && m_panning)) {
        m_panning = false;
        setCursor(Qt::ArrowCursor);
    }
    if (event->button() == Qt::RightButton) {
        const bool showMenu = !m_rightMoved && !m_orbiting;
        m_orbiting = false;
        setCursor(Qt::ArrowCursor);
        if (showMenu) {
            showContextMenu(event->pos());
        }
    }
    if (event->button() == Qt::LeftButton) {
        m_orbiting = false;
        m_panning = false;
    }
}

void SpeakerLayoutViewport::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton
        || (event->modifiers() & (Qt::AltModifier | Qt::ShiftModifier))) {
        return;
    }
    updateCamera();
    if (navigationAt(event->pos()) >= 0 || pickSpeaker(event->pos()) >= 0
        || pickAxis(event->pos()) != AxisLock::None) {
        return;
    }
    addSpeakerOnGround(event->pos());
}

void SpeakerLayoutViewport::wheelEvent(QWheelEvent* event)
{
    const float steps = event->angleDelta().y() / 120.0f;
    m_distance = std::clamp(m_distance * std::pow(0.85f, steps), 0.4f, 300.0f);
    update();
}

void SpeakerLayoutViewport::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_X || event->key() == Qt::Key_Y || event->key() == Qt::Key_Z) {
        m_axis = event->key() == Qt::Key_X ? AxisLock::X
               : event->key() == Qt::Key_Y ? AxisLock::Y : AxisLock::Z;
        if (m_draggingPoint && m_dragAxis == AxisLock::None) {
            m_dragAxis = m_axis;
        }
        update();
        return;
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && m_layout) {
        m_layout->removeSpeaker(m_layout->selectedIndex());
        return;
    }
    if (event->key() == Qt::Key_F) {
        frameAll(false);
        return;
    }
    QOpenGLWidget::keyPressEvent(event);
}

void SpeakerLayoutViewport::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_X || event->key() == Qt::Key_Y || event->key() == Qt::Key_Z) {
        m_axis = AxisLock::None;
        if (m_draggingPoint) {
            m_dragAxis = AxisLock::None;
        }
        update();
        return;
    }
    QOpenGLWidget::keyReleaseEvent(event);
}

void SpeakerLayoutViewport::addSpeakerOnGround(const QPoint& position)
{
    if (!m_layout || pickSpeaker(position) >= 0) {
        return;
    }
    updateCamera();
    QVector3D origin;
    QVector3D direction;
    QVector3D hit;
    const float planeZ = m_layout->selectedIndex() >= 0
        ? m_layout->speakers().at(static_cast<size_t>(m_layout->selectedIndex())).position.z()
        : 0.0f;
    if (!rayFrom(position, &origin, &direction)
        || !intersectPlane(origin, direction, QVector3D(0, 0, planeZ), QVector3D(0, 0, 1), &hit)) {
        return;
    }
    if (hit.length() > 200.0f) {
        return;
    }
    m_layout->addSpeaker(hit);
}

void SpeakerLayoutViewport::showContextMenu(const QPoint& position)
{
    QMenu menu(this);
    QAction* addAction = menu.addAction(QCoreApplication::translate("Nodes::SpeakerLayoutViewport", "在地面添加扬声器"));
    QAction* deleteAction = menu.addAction(QCoreApplication::translate("Nodes::SpeakerLayoutViewport", "删除选中扬声器"));
    deleteAction->setEnabled(m_layout && m_layout->selectedIndex() >= 0 && m_layout->count() > 1);
    menu.addSeparator();
    QMenu* views = menu.addMenu(QStringLiteral("View"));
    const auto addView = [this, views](const QString& text, const QVector3D& direction) {
        connect(views->addAction(text), &QAction::triggered, this, [this, direction] { alignView(direction); });
    };
    addView(QStringLiteral("Top"), QVector3D(0, 0, 1));
    addView(QStringLiteral("Bottom"), QVector3D(0, 0, -1));
    addView(QStringLiteral("Front"), QVector3D(0, 1, 0));
    addView(QStringLiteral("Back"), QVector3D(0, -1, 0));
    addView(QStringLiteral("Right"), QVector3D(1, 0, 0));
    addView(QStringLiteral("Left"), QVector3D(-1, 0, 0));
    views->addSeparator();
    QAction* projectionAction = views->addAction(m_orthographic ? QStringLiteral("Perspective") : QStringLiteral("Orthographic"));
    QAction* frameAction = menu.addAction(QCoreApplication::translate("Nodes::SpeakerLayoutViewport", "适应视图"));
    QAction* chosen = menu.exec(mapToGlobal(position));
    if (chosen == addAction) {
        addSpeakerOnGround(position);
    } else if (chosen == deleteAction && m_layout) {
        m_layout->removeSpeaker(m_layout->selectedIndex());
    } else if (chosen == projectionAction) {
        m_orthographic = !m_orthographic;
        update();
    } else if (chosen == frameAction) {
        frameAll(false);
    }
}

void SpeakerLayoutViewport::alignView(const QVector3D& fromDirection)
{
    const QVector3D dir = fromDirection.normalized();
    m_yaw = qRadiansToDegrees(std::atan2(dir.y(), dir.x()));
    m_pitch = qRadiansToDegrees(std::asin(qBound(-1.0f, dir.z(), 1.0f)));
    if (qFuzzyCompare(std::abs(dir.z()), 1.0f)) {
        m_upHint = QVector3D(0, 1, 0);
    } else {
        m_upHint = QVector3D(0, 0, 1);
    }
    update();
}

QPointF SpeakerLayoutViewport::navigationCenter() const
{
    return QPointF(width() - 46.0, 46.0);
}

int SpeakerLayoutViewport::navigationAt(const QPoint& position) const
{
    const QPointF center = navigationCenter();
    const QList<NavigationBall> balls = navigationBalls(center, m_right, m_up, m_forward, -1);
    for (const NavigationBall& ball : balls) {
        if (screenDistance(QPointF(position), ball.center) <= ball.radius + 2.0f) {
            return ball.index;
        }
    }
    return -1;
}

void SpeakerLayoutViewport::frameAll(bool resetAngles)
{
    if (!m_layout || m_layout->count() == 0) {
        m_target = QVector3D(0, 0, 1);
        m_distance = 14.0f;
        update();
        return;
    }
    QVector3D minP(1e9f, 1e9f, 1e9f);
    QVector3D maxP(-1e9f, -1e9f, -1e9f);
    const QList<Nodes::Speaker>& speakers = m_layout->speakers();
    for (const Nodes::Speaker& sp : speakers) {
        minP = QVector3D(qMin(minP.x(), sp.position.x()),
                         qMin(minP.y(), sp.position.y()),
                         qMin(minP.z(), sp.position.z()));
        maxP = QVector3D(qMax(maxP.x(), sp.position.x()),
                         qMax(maxP.y(), sp.position.y()),
                         qMax(maxP.z(), sp.position.z()));
    }
    m_target = (minP + maxP) * 0.5f;
    const float extent = qMax(4.0f, (maxP - minP).length());
    m_distance = qBound(4.0f, extent * 1.6f, 300.0f);
    if (resetAngles) {
        m_yaw = -55.0f;
        m_pitch = 28.0f;
        m_upHint = QVector3D(0, 0, 1);
    }
    update();
}
