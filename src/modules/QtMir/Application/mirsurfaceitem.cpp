/*
 * Copyright (C) 2013-2016 Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3, as published by
 * the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranties of MERCHANTABILITY,
 * SATISFACTORY QUALITY, or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// local
#include "application.h"
#include "session.h"
#include "mirsurfaceitem.h"
#include "logging.h"
#include "tracepoints.h" // generated from tracepoints.tp
#include "timestamp.h"

// common
#include <debughelpers.h>

// Qt
#include <QDebug>
#include <QGuiApplication>
#include <QMutexLocker>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QScreen>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEventPoint>
#include <private/qeventpoint_p.h>
#include <private/qquickwindow_p.h>
#include <private/qsgdefaultrendercontext_p.h>
#include <private/qsgdefaultinternalimagenode_p.h>
#elif QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
#include <private/qquickwindow_p.h>
#include <private/qsgdefaultrendercontext_p.h>
#include <private/qsgdefaultinternalimagenode_p.h>
#else
#include <private/qsgdefaultinternalimagenode_p.h>
#endif
#include <QTimer>
#include <QSGTexture>
#include <QSGMaterial>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QSGFlatColorMaterial>
#include <QSGGeometry>
#include <QSGGeometryNode>

#include "clientbufferpassthrough.h"
#include "mirbuffersgtexture.h"
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
#include <mir/graphics/buffer.h>
#endif
#include <QRunnable>

namespace qtmir {

namespace {

// Carries shared pointers to the render thread so that ~MirGlBuffer runs with a
// current GL context.
class MirSurfaceItemTextureReleaseJob : public QRunnable
{
public:
    void run() override {
        subSurfaceTextures.clear();
    }
    qtmir::MirSurfaceInterface::SubSurfaceTextures subSurfaceTextures;
};

QSGDefaultInternalImageNode *createImageNode(QQuickWindow *window)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QSGRenderContext *rc = QQuickWindowPrivate::get(window)->context;
    auto *node = new QSGDefaultInternalImageNode(static_cast<QSGDefaultRenderContext *>(rc));
#else
    Q_UNUSED(window)
    auto *node = new QSGDefaultInternalImageNode;
#endif
    node->setMipmapFiltering(QSGTexture::None);
    node->setHorizontalWrapMode(QSGTexture::ClampToEdge);
    node->setVerticalWrapMode(QSGTexture::ClampToEdge);
    return node;
}

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
/*
 * YUV client buffers (a video decoder's output, such as Waydroid's per-app
 * window hands over as a layer of its own) are images GLES samples only
 * through samplerExternalOES. The default image node samples a sampler2D,
 * for which Mir draws an RGBA copy of each one (mir2 patch 4004); this node
 * samples the image itself, so nothing is copied. Qt 5's GL scene graph
 * only: with Qt 6 (RHI) the copy stays.
 *
 * A linux-dmabuf buffer in an external-only format (NV12, and on panfrost
 * NV12 in MediaTek's 16x32 tiles, which Mesa untiles on the GPU when it is
 * sampled: a V4L2 decoder's output with Mir on the display hardware) is such
 * an image too (mir2 patch 4011), and this node is the only way it is
 * drawn: Mir has no RGBA copy of those.
 */
#ifndef GL_TEXTURE_EXTERNAL_OES
#define GL_TEXTURE_EXTERNAL_OES 0x8D65
#endif

char const *const externalImageVertexShader =
    "uniform highp mat4 qt_Matrix;\n"
    "attribute highp vec4 qt_VertexPosition;\n"
    "attribute highp vec2 qt_VertexTexCoord;\n"
    "varying highp vec2 qt_TexCoord;\n"
    "void main()\n"
    "{\n"
    "    qt_TexCoord = qt_VertexTexCoord;\n"
    "    gl_Position = qt_Matrix * qt_VertexPosition;\n"
    "}\n";

char const *const externalImageFragmentShader =
    "#extension GL_OES_EGL_image_external : require\n"
    "varying highp vec2 qt_TexCoord;\n"
    "uniform samplerExternalOES qt_Texture;\n"
    "uniform lowp float qt_Opacity;\n"
    "void main()\n"
    "{\n"
    "    gl_FragColor = texture2D(qt_Texture, qt_TexCoord) * qt_Opacity;\n"
    "}\n";

/* Whether this context can draw external images: GLES with
 * GL_OES_EGL_image_external, and the shaders above compile and link. Asked
 * once, on the render thread. QTMIR_EXTERNAL_IMAGES=0 turns it off (the RGBA
 * copies are then drawn as before). */
bool externalImagesUsable()
{
    static int usable{-1};
    if (usable >= 0)
        return usable;
    usable = 0;

    if (qgetenv("QTMIR_EXTERNAL_IMAGES") == "0") {
        qCInfo(QTMIR_SURFACES) << "External images (YUV client buffers): RGBA copies (QTMIR_EXTERNAL_IMAGES=0)";
        return false;
    }
    QOpenGLContext *context = QOpenGLContext::currentContext();
    if (!context || !context->isOpenGLES() || !context->hasExtension("GL_OES_EGL_image_external")) {
        qCInfo(QTMIR_SURFACES) << "External images (YUV client buffers): RGBA copies (no GL_OES_EGL_image_external)";
        return false;
    }
    QOpenGLShaderProgram program;
    program.bindAttributeLocation("qt_VertexPosition", 0);
    program.bindAttributeLocation("qt_VertexTexCoord", 1);
    if (!program.addShaderFromSourceCode(QOpenGLShader::Vertex, externalImageVertexShader)
            || !program.addShaderFromSourceCode(QOpenGLShader::Fragment, externalImageFragmentShader)
            || !program.link()) {
        qCWarning(QTMIR_SURFACES) << "External images (YUV client buffers): RGBA copies; shader:" << program.log();
        return false;
    }
    usable = 1;
    qCInfo(QTMIR_SURFACES) << "External images (YUV client buffers) are sampled directly";
    return true;
}

class ExternalImageMaterial;

class ExternalImageShader : public QSGMaterialShader
{
public:
    const char *vertexShader() const override { return externalImageVertexShader; }
    const char *fragmentShader() const override { return externalImageFragmentShader; }

    char const *const *attributeNames() const override
    {
        static char const *const names[] = {"qt_VertexPosition", "qt_VertexTexCoord", nullptr};
        return names;
    }

    void initialize() override
    {
        m_matrix = program()->uniformLocation("qt_Matrix");
        m_opacity = program()->uniformLocation("qt_Opacity");
        // qt_Texture stays on unit 0, a sampler's default
    }

    void updateState(const RenderState &state, QSGMaterial *newMaterial, QSGMaterial *oldMaterial) override;

private:
    int m_matrix{-1};
    int m_opacity{-1};
};

class ExternalImageMaterial : public QSGMaterial
{
public:
    QSGMaterialType *type() const override
    {
        static QSGMaterialType type;
        return &type;
    }

    QSGMaterialShader *createShader() const override { return new ExternalImageShader; }

    int compare(const QSGMaterial *other) const override
    {
        auto const *o = static_cast<const ExternalImageMaterial *>(other);
        if (textureId != o->textureId)
            return textureId < o->textureId ? -1 : 1;
        return int(linear) - int(o->linear);
    }

    // Kept alive by MirSurfaceItem::m_subSurfaceTextures while it is drawn
    MirBufferSGTexture *texture{nullptr};
    GLuint textureId{0};
    bool linear{true};
};

void ExternalImageShader::updateState(const RenderState &state, QSGMaterial *newMaterial, QSGMaterial *)
{
    if (state.isMatrixDirty())
        program()->setUniformValue(m_matrix, state.combinedMatrix());
    if (state.isOpacityDirty())
        program()->setUniformValue(m_opacity, state.opacity());

    auto *material = static_cast<ExternalImageMaterial *>(newMaterial);
    if (!material->texture)
        return;
    QOpenGLFunctions *f = state.context()->functions();
    f->glActiveTexture(GL_TEXTURE0);
    material->texture->bindExternal();
    GLint const filter = material->linear ? GL_LINEAR : GL_NEAREST;
    f->glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, filter);
    f->glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, filter);
}

class ExternalImageNode : public QSGGeometryNode
{
public:
    ExternalImageNode() :
        m_geometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4)
    {
        m_geometry.setDrawingMode(QSGGeometry::DrawTriangleStrip);
        setGeometry(&m_geometry);
        setMaterial(&m_material);
    }

    // target in item coordinates; source in the texture's normalised
    // coordinates, as QSGDefaultInternalImageNode's sub source rect
    void set(MirBufferSGTexture *texture, const QRectF &target, const QRectF &source, bool linear)
    {
        QSGGeometry::updateTexturedRectGeometry(&m_geometry, target, source);
        markDirty(QSGNode::DirtyGeometry);
        m_material.texture = texture;
        m_material.textureId = texture->externalTextureId();
        m_material.linear = linear;
        m_material.setFlag(QSGMaterial::Blending, texture->hasAlphaChannel());
        markDirty(QSGNode::DirtyMaterial);
    }

private:
    QSGGeometry m_geometry;
    ExternalImageMaterial m_material;
};
#endif

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
/* Transparent pixels wherever it is, over whatever lies below (a flat colour
 * drawn without blending): the hole the host compositor shows a
 * passed-through client buffer in, below the shell's frame. */
class HoleMaterial : public QSGFlatColorMaterial
{
public:
    HoleMaterial()
    {
        setColor(Qt::transparent);
        setFlag(QSGMaterial::Blending, false);
    }
};

class PassthroughHoleNode : public QSGGeometryNode
{
public:
    PassthroughHoleNode() :
        m_geometry(QSGGeometry::defaultAttributes_Point2D(), 4)
    {
        setGeometry(&m_geometry);
        setMaterial(&m_material);
        // preprocess() runs each frame the node is rendered (not when hidden)
        setFlag(QSGNode::UsePreprocess);
    }

    void set(QWindow *window, std::shared_ptr<mir::graphics::Buffer> const &buffer,
             QRectF const &rect, QRect const &windowPixels)
    {
        m_window = window;
        m_buffer = buffer;
        m_windowPixels = windowPixels;
        if (rect != m_rect) {
            m_rect = rect;
            QSGGeometry::updateRectGeometry(&m_geometry, rect);
            markDirty(QSGNode::DirtyGeometry);
        }
    }

    void preprocess() override
    {
        if (m_window && m_buffer)
            ClientBufferPassthrough::instance().offer(m_window, m_buffer, m_windowPixels);
    }

private:
    QSGGeometry m_geometry;
    HoleMaterial m_material;
    QWindow *m_window{nullptr};
    std::shared_ptr<mir::graphics::Buffer> m_buffer;
    QRectF m_rect;
    QRect m_windowPixels;
};
#endif

} // namespace {

MirSurfaceItem::MirSurfaceItem(QQuickItem *parent)
    : MirSurfaceItemInterface(parent)
    , m_surface(nullptr)
    , m_window(nullptr)
    , m_lastTouchEvent(nullptr)
    , m_surfaceWidth(0)
    , m_surfaceHeight(0)
    , m_orientationAngle(nullptr)
    , m_consumesInput(false)
    , m_fillMode(Stretch)
{
    qCDebug(QTMIR_SURFACES) << "MirSurfaceItem::MirSurfaceItem";

    setSmooth(true);
    setFlag(QQuickItem::ItemHasContents, true); //so scene graph will render this item

    m_updateMirSurfaceSizeTimer.setSingleShot(true);
    m_updateMirSurfaceSizeTimer.setInterval(1);
    connect(&m_updateMirSurfaceSizeTimer, &QTimer::timeout, this, &MirSurfaceItem::updateMirSurfaceSize);

    connect(this, &QQuickItem::activeFocusChanged, this, &MirSurfaceItem::updateMirSurfaceActiveFocus);
    connect(this, &QQuickItem::visibleChanged, this, &MirSurfaceItem::updateMirSurfaceExposure);
    connect(this, &QQuickItem::windowChanged, this, &MirSurfaceItem::onWindowChanged);
    connect(this, &QQuickItem::smoothChanged, this, &QQuickItem::update);
}

MirSurfaceItem::~MirSurfaceItem()
{
    QMutexLocker mutexLocker(&m_mutex);

    qCDebug(QTMIR_SURFACES) << "MirSurfaceItem::~MirSurfaceItem - this=" << this;

    setSurfaceLocked(nullptr);

    // The textures belong to the scene graph thread: ~MirGlBuffer needs a current
    // GL context, so hand them over instead of destroying them here.
    auto *job = new MirSurfaceItemTextureReleaseJob;
    {
        QMutexLocker textureLocker(&m_textureMutex);
        job->subSurfaceTextures = std::move(m_subSurfaceTextures);
    }
    if (window()) {
        window()->scheduleRenderJob(job, QQuickWindow::AfterSynchronizingStage);
    }
    // Else: no window, so no way to reach a current context. The job, and with it the
    // textures, is leaked deliberately rather than destroyed on the wrong thread.

    delete m_lastTouchEvent;
    delete m_orientationAngle;
}

Mir::Type MirSurfaceItem::type() const
{
    if (m_surface) {
        return m_surface->type();
    } else {
        return Mir::UnknownType;
    }
}

Mir::OrientationAngle MirSurfaceItem::orientationAngle() const
{
    if (m_orientationAngle) {
        Q_ASSERT(!m_surface);
        return *m_orientationAngle;
    } else if (m_surface) {
        return m_surface->orientationAngle();
    } else {
        return Mir::Angle0;
    }
}

void MirSurfaceItem::setOrientationAngle(Mir::OrientationAngle angle)
{
    qCDebug(QTMIR_SURFACES, "MirSurfaceItem::setOrientationAngle(%d)", angle);

    if (m_surface) {
        Q_ASSERT(!m_orientationAngle);
        m_surface->setOrientationAngle(angle);
    } else if (!m_orientationAngle) {
        m_orientationAngle = new Mir::OrientationAngle;
        *m_orientationAngle = angle;
        Q_EMIT orientationAngleChanged(angle);
    } else if (*m_orientationAngle != angle) {
        *m_orientationAngle = angle;
        Q_EMIT orientationAngleChanged(angle);
    }
}

QString MirSurfaceItem::name() const
{
    if (m_surface) {
        return m_surface->name();
    } else {
        return QString();
    }
}

bool MirSurfaceItem::live() const
{
    return m_surface && m_surface->live();
}

Mir::ShellChrome MirSurfaceItem::shellChrome() const
{
    return m_surface ? m_surface->shellChrome() : Mir::NormalChrome;
}

bool MirSurfaceItem::computeTexturePlacement(const QRectF &extent,
                                             const QRectF &primaryExtent,
                                             const QSize &primaryTextureSize,
                                             const QRectF &itemRect,
                                             FillMode fillMode,
                                             TexturePlacement *out)
{
    if (!out || extent.isEmpty() || itemRect.isEmpty()
            || primaryExtent.width() <= 0 || primaryExtent.height() <= 0) {
        return false;
    }

    // One surface->item scale for every renderable, so subsurfaces move and scale with
    // the primary. Stretch maps the primary extent onto the whole item. PadOrCrop draws
    // buffer pixels 1:1, so its scale is the buffer scale - 1 whenever the primary's
    // extent and its texture agree, which is the usual case.
    qreal scaleX, scaleY;
    if (fillMode == PadOrCrop) {
        if (primaryTextureSize.isEmpty()) return false;
        scaleX = primaryTextureSize.width() / primaryExtent.width();
        scaleY = primaryTextureSize.height() / primaryExtent.height();
    } else {
        scaleX = itemRect.width() / primaryExtent.width();
        scaleY = itemRect.height() / primaryExtent.height();
    }

    const QRectF mapped(extent.x() * scaleX, extent.y() * scaleY,
                        extent.width() * scaleX, extent.height() * scaleY);

    const QRectF clipped = mapped & itemRect;
    if (clipped.isEmpty()) return false;

    out->targetRect = clipped;
    out->subSourceRect = QRectF((clipped.x() - mapped.x()) / mapped.width(),
                                (clipped.y() - mapped.y()) / mapped.height(),
                                clipped.width() / mapped.width(),
                                clipped.height() / mapped.height());
    return true;
}

QSGNode *MirSurfaceItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *)    // called by render thread
{
    QMutexLocker mutexLocker(&m_mutex);

    if (!m_surface) {
        // Render thread with a current context, so releasing here is fine.
        QMutexLocker textureLocker(&m_textureMutex);
        m_subSurfaceTextures.clear();
        delete oldNode;
        return nullptr;
    }

    const qintptr userId = (qintptr)window();
    if (!userId) {
        delete oldNode;
        return nullptr;
    }

    QMutexLocker textureLocker(&m_textureMutex);

    const bool hasContent = m_surface->updateTexture(userId);
    const auto subtextures = m_surface->textures(userId);

    if (!hasContent || subtextures.empty() || !subtextures[0].texture) {
        delete oldNode;
        return nullptr;
    }

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    if (m_surface->numBuffersReadyForCompositor(userId) > 0) {
        QTimer::singleShot(0, this, &MirSurfaceItem::update);
    }
#endif

    // One node per visible texture, index 0 included with no special case.
    struct Painted { QSGTexture *texture; TexturePlacement placement; };
    const QRectF wholeTexture(0, 0, 1, 1);
    std::vector<Painted> painted;
    painted.reserve(subtextures.size());

    // Entry 0 is the surface itself and its extent defines the surface->item mapping for
    // all of them. textures() reports nothing until a buffer was composited, and the same
    // step sets the extents, so both are valid here.
    const QSize primaryTextureSize = subtextures[0].texture->textureSize();
    const QRectF primaryExtent = subtextures[0].extent;

    for (auto const &sub : subtextures) {
        if (!sub.texture) continue;
        TexturePlacement placement;
        if (!computeTexturePlacement(sub.extent, primaryExtent, primaryTextureSize,
                                     boundingRect(), m_fillMode, &placement)) {
            continue;
        }
        if (sub.source != wholeTexture) {
            // The client shows a part of its buffer in the extent (wp_viewport)
            const QRectF &part = placement.subSourceRect;
            placement.subSourceRect = QRectF(sub.source.x() + part.x() * sub.source.width(),
                                             sub.source.y() + part.y() * sub.source.height(),
                                             part.width() * sub.source.width(),
                                             part.height() * sub.source.height());
        }
        painted.push_back({sub.texture.data(), placement});
    }

    // A plain root: it draws nothing, so children are all equal and drawn in the order
    // Mir returned them.
    QSGNode *root = oldNode ? oldNode : new QSGNode;

    const unsigned int frameNumber = m_surface->currentFrameNumber(userId);
    const bool frameAdvanced = !m_lastFrameNumberRendered || *m_lastFrameNumberRendered != frameNumber;

    // Puts a new node in the place of child (or at the end), dropping child.
    auto const replace = [root](QSGNode *&child, QSGNode *node) {
        if (child) {
            root->insertChildNodeBefore(node, child);
            QSGNode *next = child->nextSibling();
            root->removeChildNode(child);
            delete child;
            child = next;
        } else {
            root->appendChildNode(node);
        }
    };

    QSGNode *child = root->firstChild();
    for (auto const &p : painted) {
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
        QRect windowPixels;
        if (passThroughPlacement(p.texture, p.placement, &windowPixels)) {
            // Not drawn: a hole the host shows the buffer in (protected video).
            auto *hole = dynamic_cast<PassthroughHoleNode*>(child);
            if (hole) {
                child = child->nextSibling();
            } else {
                hole = new PassthroughHoleNode;
                replace(child, hole);
            }
            hole->set(window(), static_cast<MirBufferSGTexture*>(p.texture)->buffer(),
                      p.placement.targetRect, windowPixels);
            continue;
        }
#endif
        auto *mirTexture = dynamic_cast<MirBufferSGTexture*>(p.texture);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        bool const sampleExternal = mirTexture && mirTexture->hasExternalImage() && externalImagesUsable();
#else
        bool const sampleExternal = false;
#endif
        if (mirTexture && mirTexture->externalImageOnly() && !sampleExternal) {
            // A dma-buf GL samples only through samplerExternalOES, and no
            // RGBA copy of it: nothing a sampler2D could draw.
            static bool logged = false;
            if (!logged) {
                logged = true;
                qCWarning(QTMIR_SURFACES) << "External-only client buffers (YUV dma-bufs) cannot be drawn"
                                             " here (Qt 5's GL scene graph with GL_OES_EGL_image_external"
                                             " only); they are left out";
            }
            continue;
        }
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        if (sampleExternal) {
            // A YUV client buffer, sampled as it is (no RGBA copy)
            auto *external = dynamic_cast<ExternalImageNode*>(child);
            if (external) {
                child = child->nextSibling();
            } else {
                external = new ExternalImageNode;
                replace(child, external);
            }
            external->set(mirTexture, p.placement.targetRect, p.placement.subSourceRect, smooth());
            continue;
        }
#endif
        auto *node = dynamic_cast<QSGDefaultInternalImageNode*>(child);
        if (node) {
            if (frameAdvanced) {
                node->markDirty(QSGNode::DirtyMaterial);
            }
            child = child->nextSibling();
        } else {
            node = createImageNode(window());
            replace(child, node);
        }

        // texture is kept alive by m_subSurfaceTextures below
        node->setTexture(p.texture);
        node->setTargetRect(p.placement.targetRect);
        node->setInnerTargetRect(p.placement.targetRect);
        node->setSubSourceRect(p.placement.subSourceRect);
        node->setFiltering(smooth() ? QSGTexture::Linear : QSGTexture::Nearest);
        node->setAntialiasing(antialiasing());
        node->update();
    }

    // Trim the surplus: a subsurface went away or became fully clipped.
    while (child) {
        QSGNode *next = child->nextSibling();
        root->removeChildNode(child);
        delete child;
        child = next;
    }

    m_lastFrameNumberRendered = frameNumber;

    // Last: assigning this both keeps the new textures alive past this function and
    // drops the previous frame's, here on the render thread with a current context.
    m_subSurfaceTextures = subtextures;

    return root;
}

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
bool MirSurfaceItem::passThroughPlacement(QSGTexture *texture, TexturePlacement const &placement,
                                          QRect *windowPixels) const
{
    auto const mirTexture = dynamic_cast<MirBufferSGTexture*>(texture);
    if (!mirTexture || !canPassThrough(mirTexture->buffer()) || !window())
        return false;

    // Only whole and upright: the host shows the whole buffer, scaled to its
    // place (Mir refuses scaled ones when the host cannot scale).
    auto const &sub = placement.subSourceRect;
    if (!qFuzzyIsNull(sub.x()) || !qFuzzyIsNull(sub.y()) ||
            !qFuzzyCompare(sub.width(), 1.0) || !qFuzzyCompare(sub.height(), 1.0))
        return false;

    auto const &rect = placement.targetRect;
    QPointF const topLeft = mapToScene(rect.topLeft());
    QPointF const topRight = mapToScene(rect.topRight());
    QPointF const bottomLeft = mapToScene(rect.bottomLeft());
    if (!qFuzzyCompare(topLeft.y() + 1, topRight.y() + 1) || !qFuzzyCompare(topLeft.x() + 1, bottomLeft.x() + 1) ||
            topRight.x() <= topLeft.x() || bottomLeft.y() <= topLeft.y())
        return false;

    qreal const dpr = window()->effectiveDevicePixelRatio();
    QRect const pixels(qRound(topLeft.x() * dpr), qRound(topLeft.y() * dpr),
                       qRound((topRight.x() - topLeft.x()) * dpr), qRound((bottomLeft.y() - topLeft.y()) * dpr));
    if (pixels.isEmpty())
        return false;

    *windowPixels = pixels;
    return true;
}
#endif

void MirSurfaceItem::mousePressEvent(QMouseEvent *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    auto mousePos = event->position().toPoint();
#else
    auto mousePos = event->localPos().toPoint();
#endif
    if (m_consumesInput && m_surface && m_surface->live() && m_surface->inputAreaContains(mousePos)) {
        m_surface->mousePressEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::mouseMoveEvent(QMouseEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->mouseMoveEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->mouseReleaseEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::wheelEvent(QWheelEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->wheelEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::hoverEnterEvent(QHoverEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->hoverEnterEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::hoverLeaveEvent(QHoverEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->hoverLeaveEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::hoverMoveEvent(QHoverEvent *event)
{
    // WORKAROUND for https://github.com/ubports/ubuntu-touch/issues/787
    // This is a improved workaround that allows "mouse" hover events to work correctly by
    // ignoring hover move events with no timestamp as these are bogus synthesized touch events
    if (m_consumesInput && m_surface && m_surface->live() && event->timestamp() != 0) {
        m_surface->hoverMoveEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::keyPressEvent(QKeyEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->keyPressEvent(event);
    } else {
        event->ignore();
    }
}

void MirSurfaceItem::keyReleaseEvent(QKeyEvent *event)
{
    if (m_consumesInput && m_surface && m_surface->live()) {
        m_surface->keyReleaseEvent(event);
    } else {
        event->ignore();
    }
}

QString MirSurfaceItem::appId() const
{
    if (m_surface) {
        return m_surface->appId();
    } else {
        return QStringLiteral("-");
    }
}

void MirSurfaceItem::endCurrentTouchSequence(ulong timestamp)
{
    Q_ASSERT(m_lastTouchEvent);
    Q_ASSERT(m_lastTouchEvent->type != QEvent::TouchEnd);
    Q_ASSERT(m_lastTouchEvent->touchPoints.count() > 0);

    TouchEvent touchEvent = *m_lastTouchEvent;
    touchEvent.timestamp = timestamp;

    // Remove all already released touch points
    int i = 0;
    while (i < touchEvent.touchPoints.count()) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const bool released = (touchEvent.touchPoints[i].state() == QEventPoint::State::Released);
#else
        const bool released = (touchEvent.touchPoints[i].state() == Qt::TouchPointReleased);
#endif
        if (released) {
            touchEvent.touchPoints.removeAt(i);
        } else {
            ++i;
        }
    }

    // And release the others one by one as Mir expects one press/release per event
    while (touchEvent.touchPoints.count() > 0) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        // Private api in Qt6, copy the point before modifying
        QMutableEventPoint::detach(touchEvent.touchPoints[0]);
        QMutableEventPoint::setState(touchEvent.touchPoints[0], QEventPoint::State::Released);
#else
        touchEvent.touchPoints[0].setState(Qt::TouchPointReleased);
#endif

        touchEvent.updateTouchPointStatesAndType();

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        m_surface->touchEvent(touchEvent.modifiers, touchEvent.touchPoints,
                               Qt::TouchPointStates(touchEvent.touchPointStates.toInt()), touchEvent.timestamp);
#else
        m_surface->touchEvent(touchEvent.modifiers, touchEvent.touchPoints,
                               touchEvent.touchPointStates, touchEvent.timestamp);
#endif

        *m_lastTouchEvent = touchEvent;

        touchEvent.touchPoints.removeAt(0);
    }
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void MirSurfaceItem::validateAndDeliverTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers mods,
            const QList<QEventPoint> &touchPoints,
            QEventPoint::States touchPointStates)
#else
void MirSurfaceItem::validateAndDeliverTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers mods,
            const QList<QTouchEvent::TouchPoint> &touchPoints,
            Qt::TouchPointStates touchPointStates)
#endif
{
    if (eventType == QEvent::TouchBegin && m_lastTouchEvent && m_lastTouchEvent->type != QEvent::TouchEnd) {
        qCWarning(QTMIR_SURFACES) << qPrintable(QStringLiteral("MirSurfaceItem(%1) - Got a QEvent::TouchBegin while "
            "there's still an active/unfinished touch sequence.").arg(appId()));
        // Qt forgot to end the last touch sequence. Let's do it ourselves.
        endCurrentTouchSequence(timestamp);
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_surface->touchEvent(mods, touchPoints, Qt::TouchPointStates(touchPointStates.toInt()), timestamp);
#else
    m_surface->touchEvent(mods, touchPoints, touchPointStates, timestamp);
#endif

    if (!m_lastTouchEvent) {
        m_lastTouchEvent = new TouchEvent;
    }
    m_lastTouchEvent->type = eventType;
    m_lastTouchEvent->timestamp = timestamp;
    m_lastTouchEvent->touchPoints = touchPoints;
    m_lastTouchEvent->touchPointStates = touchPointStates;

    tracepoint(qtmir, touchEventConsume_end, uncompressTimestamp<ulong>(timestamp).count());
}

void MirSurfaceItem::touchEvent(QTouchEvent *event)
{
    tracepoint(qtmir, touchEventConsume_start, uncompressTimestamp<ulong>(event->timestamp()).count());

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool accepted = processTouchEvent(event->type(),
            event->timestamp(),
            event->modifiers(),
            event->points(),
            event->touchPointStates());
#else
    bool accepted = processTouchEvent(event->type(),
            event->timestamp(),
            event->modifiers(),
            event->touchPoints(),
            event->touchPointStates());
#endif
    event->setAccepted(accepted);
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
bool MirSurfaceItem::processTouchEvent(
        int eventType,
        ulong timestamp,
        Qt::KeyboardModifiers mods,
        const QList<QEventPoint> &touchPoints,
        QEventPoint::States touchPointStates)
#else
bool MirSurfaceItem::processTouchEvent(
        int eventType,
        ulong timestamp,
        Qt::KeyboardModifiers mods,
        const QList<QTouchEvent::TouchPoint> &touchPoints,
        Qt::TouchPointStates touchPointStates)
#endif
{
    if (!m_consumesInput || !m_surface || !m_surface->live()) {
        return false;
    }

    if (eventType == QEvent::TouchBegin && !hasTouchInsideInputRegion(touchPoints)) {
        return false;
    }

    validateAndDeliverTouchEvent(eventType, timestamp, mods, touchPoints, touchPointStates);

    return true;
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
bool MirSurfaceItem::hasTouchInsideInputRegion(const QList<QEventPoint> &touchPoints)
{
    for (const QEventPoint &tp : touchPoints) {
        if (m_surface->inputAreaContains(tp.position().toPoint())) {
            return true;
        }
    }
    return false;
}
#else
bool MirSurfaceItem::hasTouchInsideInputRegion(const QList<QTouchEvent::TouchPoint> &touchPoints)
{
    for (int i = 0; i < touchPoints.count(); ++i) {
        QPoint pos = touchPoints.at(i).pos().toPoint();
        if (m_surface->inputAreaContains(pos)) {
            return true;
        }
    }
    return false;
}
#endif

Mir::State MirSurfaceItem::surfaceState() const
{
    if (m_surface) {
        return m_surface->state();
    } else {
        return Mir::UnknownState;
    }
}

void MirSurfaceItem::scheduleMirSurfaceSizeUpdate()
{
    if (!m_updateMirSurfaceSizeTimer.isActive()) {
        m_updateMirSurfaceSizeTimer.start();
    }
}

void MirSurfaceItem::updateMirSurfaceSize()
{
    if (!m_surface || !m_surface->live() || (m_surfaceWidth <= 0 && m_surfaceHeight <= 0)) {
        return;
    }

    // If one dimension is not set, fallback to the current value
    int width = m_surfaceWidth > 0 ? m_surfaceWidth : m_surface->size().width();
    int height = m_surfaceHeight > 0 ? m_surfaceHeight : m_surface->size().height();

    m_surface->resize(width, height);
}

void MirSurfaceItem::updateMirSurfaceExposure()
{
    if (!m_surface || !m_surface->live()) {
        return;
    }

    m_surface->setViewExposure((qintptr)this, isVisible());
}

void MirSurfaceItem::updateMirSurfaceActiveFocus()
{
    if (m_surface && m_surface->live()) {
        m_surface->setViewActiveFocus(qintptr(this), m_consumesInput && hasActiveFocus());
    }
}

void MirSurfaceItem::invalidateSceneGraph()
{
    // Swap out under the lock, destroy outside it.
    qtmir::MirSurfaceInterface::SubSurfaceTextures textures;
    {
        QMutexLocker textureLocker(&m_textureMutex);
        textures.swap(m_subSurfaceTextures);
    }
}

void MirSurfaceItem::TouchEvent::updateTouchPointStatesAndType()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    touchPointStates = QEventPoint::States();
    for (int i = 0; i < touchPoints.count(); ++i) {
        touchPointStates |= touchPoints.at(i).state();
    }
    if (touchPointStates == QEventPoint::State::Released) {
        type = QEvent::TouchEnd;
    } else if (touchPointStates == QEventPoint::State::Pressed) {
        type = QEvent::TouchBegin;
    } else {
        type = QEvent::TouchUpdate;
    }
#else
    touchPointStates = Qt::TouchPointStates();
    for (int i = 0; i < touchPoints.count(); ++i) {
        touchPointStates |= touchPoints.at(i).state();
    }
    if (touchPointStates == Qt::TouchPointReleased) {
        type = QEvent::TouchEnd;
    } else if (touchPointStates == Qt::TouchPointPressed) {
        type = QEvent::TouchBegin;
    } else {
        type = QEvent::TouchUpdate;
    }
#endif
}

bool MirSurfaceItem::consumesInput() const
{
    return m_consumesInput;
}

void MirSurfaceItem::setConsumesInput(bool value)
{
    if (m_consumesInput == value) {
        return;
    }

    m_consumesInput = value;
    if (m_consumesInput) {
        setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton | Qt::RightButton |
            Qt::ExtraButton1 | Qt::ExtraButton2 | Qt::ExtraButton3 | Qt::ExtraButton4 |
            Qt::ExtraButton5 | Qt::ExtraButton6 | Qt::ExtraButton7 | Qt::ExtraButton8 |
            Qt::ExtraButton9 | Qt::ExtraButton10 | Qt::ExtraButton11 |
            Qt::ExtraButton12 | Qt::ExtraButton13);
        setAcceptHoverEvents(true);
    } else {
        setAcceptedMouseButtons(Qt::NoButton);
        setAcceptHoverEvents(false);
    }

    updateMirSurfaceActiveFocus();
    Q_EMIT consumesInputChanged(value);
}

lomiri::shell::application::MirSurfaceInterface* MirSurfaceItem::surface() const
{
    return m_surface;
}

void MirSurfaceItem::setSurface(lomiri::shell::application::MirSurfaceInterface *lomiriShellSurface)
{
    QMutexLocker locker(&m_mutex);
    setSurfaceLocked(lomiriShellSurface);
}

void MirSurfaceItem::setSurfaceLocked(lomiri::shell::application::MirSurfaceInterface *lomiriShellSurface)
{
    auto surface = static_cast<qtmir::MirSurfaceInterface*>(lomiriShellSurface);
    qCDebug(QTMIR_SURFACES).nospace() << "MirSurfaceItem::setSurface surface=" << surface;

    if (surface == m_surface) {
        return;
    }

    if (m_surface) {
        disconnect(m_surface, nullptr, this, nullptr);
        m_surface->unregisterView((qintptr)this);
        unsetCursor();
    }

    m_surface = surface;
    // Frame numbers are per surface, so a colliding one must not skip the next repaint.
    m_lastFrameNumberRendered.reset();

    if (m_surface) {
        m_surface->registerView((qintptr)this);

        // When a new mir frame gets posted we notify the QML engine that this item needs redrawing,
        // schedules call to updatePaintNode() from the rendering thread
        connect(m_surface, &MirSurfaceInterface::framesPosted, this, &QQuickItem::update);

        connect(m_surface, &MirSurfaceInterface::stateChanged, this, &MirSurfaceItem::surfaceStateChanged);
        connect(m_surface, &MirSurfaceInterface::liveChanged, this, &MirSurfaceItem::liveChanged);
        connect(m_surface, &MirSurfaceInterface::sizeChanged, this, &MirSurfaceItem::onActualSurfaceSizeChanged);
        connect(m_surface, &MirSurfaceInterface::cursorChanged, this, &MirSurfaceItem::setCursor);
        connect(m_surface, &MirSurfaceInterface::shellChromeChanged, this, &MirSurfaceItem::shellChromeChanged);
        // Prevent compositor frame swapping to cause a crash due to invalid access
        connect(m_surface, &QObject::destroyed, this, [=, this](QObject*){
            setSurface(nullptr);
        }, Qt::DirectConnection);

        Q_EMIT typeChanged(m_surface->type());
        Q_EMIT liveChanged(true);
        Q_EMIT surfaceStateChanged(m_surface->state());

        updateMirSurfaceSize();
        setImplicitSize(m_surface->size().width(), m_surface->size().height());
        updateMirSurfaceExposure();

        // Qt::ArrowCursor is the default when no cursor has been explicitly set, so no point forwarding it.
        if (m_surface->cursor().shape() != Qt::ArrowCursor) {
            setCursor(m_surface->cursor());
        }

        if (m_orientationAngle) {
            m_surface->setOrientationAngle(*m_orientationAngle);
            connect(m_surface, &MirSurfaceInterface::orientationAngleChanged, this, &MirSurfaceItem::orientationAngleChanged);
            delete m_orientationAngle;
            m_orientationAngle = nullptr;
        } else {
            connect(m_surface, &MirSurfaceInterface::orientationAngleChanged, this, &MirSurfaceItem::orientationAngleChanged);
            Q_EMIT orientationAngleChanged(m_surface->orientationAngle());
        }

        updateMirSurfaceActiveFocus();
    }

    update();

    Q_EMIT surfaceChanged(m_surface);
}

void MirSurfaceItem::onWindowChanged(QQuickWindow *window)
{
    if (m_window) {
        disconnect(m_window, nullptr, this, nullptr);
    }
    m_window = window;
}

// Do not take m_mutex here: this is QQuickItemPrivate::derefWindow()'s hook, and it
// is reachable from setSurfaceLocked()'s QML re-entry while m_mutex is already held.
void MirSurfaceItem::releaseResources()
{
    auto *job = new MirSurfaceItemTextureReleaseJob;
    {
        QMutexLocker textureLocker(&m_textureMutex);
        if (m_subSurfaceTextures.empty()) {
            delete job;
            return;
        }
        job->subSurfaceTextures = std::move(m_subSurfaceTextures);
    }

    if (window()) {
        window()->scheduleRenderJob(job, QQuickWindow::AfterSynchronizingStage);
    }
    // Else: no window, so no way to reach a current context. The job, and with it the
    // textures, is leaked deliberately rather than destroyed on the wrong thread.
}

int MirSurfaceItem::surfaceWidth() const
{
    return m_surfaceWidth;
}

void MirSurfaceItem::setSurfaceWidth(int value)
{
    if (value != m_surfaceWidth) {
        m_surfaceWidth = value;
        scheduleMirSurfaceSizeUpdate();
        Q_EMIT surfaceWidthChanged(value);
    }
}

void MirSurfaceItem::onActualSurfaceSizeChanged(QSize size)
{
    setImplicitSize(size.width(), size.height());
}

int MirSurfaceItem::surfaceHeight() const
{
    return m_surfaceHeight;
}

void MirSurfaceItem::setSurfaceHeight(int value)
{
    if (value != m_surfaceHeight) {
        m_surfaceHeight = value;
        scheduleMirSurfaceSizeUpdate();
        Q_EMIT surfaceHeightChanged(value);
    }
}

MirSurfaceItem::FillMode MirSurfaceItem::fillMode() const
{
    return m_fillMode;
}

void MirSurfaceItem::setFillMode(FillMode value)
{
    if (m_fillMode != value) {
        m_fillMode = value;
        Q_EMIT fillModeChanged(m_fillMode);
    }
}

} // namespace qtmir
