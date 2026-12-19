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
#include <QMatrix4x4>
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
#include <QSGTextureMaterial>
#include <QSGMaterial>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QSGFlatColorMaterial>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGNode>
#include <QVector4D>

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

// A textured rectangle (a triangle strip of four TexturedPoint2D vertices)
// that shows the part `source` of a buffer upright in `target`: each corner
// of target samples the corner of source that the buffer's transform put there.
void updateTransformedRectGeometry(QSGGeometry *geometry, const QRectF &target, const QRectF &source,
                                   const BufferTransform &transform)
{
    const auto corners = transform.textureCorners(source);
    QSGGeometry::TexturedPoint2D *v = geometry->vertexDataAsTexturedPoint2D();
    v[0].set(target.left(), target.top(), corners[0].x(), corners[0].y());
    v[1].set(target.left(), target.bottom(), corners[2].x(), corners[2].y());
    v[2].set(target.right(), target.top(), corners[1].x(), corners[1].y());
    v[3].set(target.right(), target.bottom(), corners[3].x(), corners[3].y());
}

/*
 * A client buffer whose content its client turned or mirrored (a buffer
 * transform other than normal: Android layers that Waydroid hands over as
 * they are, a camera's or a video decoder's frames), in an ordinary RGBA
 * texture. The default image node draws a texture upright only; this one
 * gives each corner its texture coordinates.
 */
class TransformedImageNode : public QSGGeometryNode
{
public:
    TransformedImageNode() :
        m_geometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4)
    {
        m_geometry.setDrawingMode(QSGGeometry::DrawTriangleStrip);
        setGeometry(&m_geometry);
        setMaterial(&m_material);
        setOpaqueMaterial(&m_opaqueMaterial);
        for (QSGOpaqueTextureMaterial *material : {&m_opaqueMaterial, static_cast<QSGOpaqueTextureMaterial *>(&m_material)}) {
            material->setMipmapFiltering(QSGTexture::None);
            material->setHorizontalWrapMode(QSGTexture::ClampToEdge);
            material->setVerticalWrapMode(QSGTexture::ClampToEdge);
        }
    }

    // target in item coordinates; source in the texture's normalised coordinates
    void set(QSGTexture *texture, const QRectF &target, const QRectF &source,
             const BufferTransform &transform, bool linear)
    {
        updateTransformedRectGeometry(&m_geometry, target, source, transform);
        markDirty(QSGNode::DirtyGeometry);
        const QSGTexture::Filtering filtering = linear ? QSGTexture::Linear : QSGTexture::Nearest;
        for (QSGOpaqueTextureMaterial *material : {&m_opaqueMaterial, static_cast<QSGOpaqueTextureMaterial *>(&m_material)}) {
            material->setTexture(texture);
            material->setFiltering(filtering);
        }
        // The scene graph draws the opaque material while the node is fully
        // opaque: only for a texture without alpha
        setOpaqueMaterial(texture->hasAlphaChannel() ? nullptr : &m_opaqueMaterial);
        markDirty(QSGNode::DirtyMaterial);
    }

private:
    QSGGeometry m_geometry;
    QSGTextureMaterial m_material;
    QSGOpaqueTextureMaterial m_opaqueMaterial;
};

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
    // coordinates, as QSGDefaultInternalImageNode's sub source rect; the
    // content of the buffer is drawn upright in target
    void set(MirBufferSGTexture *texture, const QRectF &target, const QRectF &source,
             const BufferTransform &transform, bool linear)
    {
        updateTransformedRectGeometry(&m_geometry, target, source, transform);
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
/* Where a protected client buffer (a secure video decoder's output) is. It
 * is never sampled: the GPU may not read it.
 *
 * A hole: transparent pixels wherever it is, in place of whatever lies below
 * in the scene. The sink shows the buffer there, below the shell's frame
 * (clientbufferpassthrough.h). What the scene draws above the hole is
 * blended onto those transparent pixels as onto any others, so the frame
 * holds it with its coverage (premultiplied alpha), and the display blends
 * it over the buffer: the hole needs no shape other than the buffer's own.
 *
 * Or, when the buffer cannot be handed on as it is placed (part way through
 * a rotation; cropped or turned, with a sink that shows whole upright
 * buffers only; in a layer, whose texture the window's frame gets instead of
 * the hole): black.
 *
 * Which of the two, and where the sink shows the buffer, is decided for each
 * frame as the scene is in that frame (PassthroughHoleNode::preprocess()):
 * the item is not updated when only an ancestor moves, is scaled or turned,
 * or when the sink changes. */
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
class ProtectedContentMaterial;

class ProtectedContentShader : public QSGMaterialShader
{
public:
    const char *vertexShader() const override
    {
        return "uniform highp mat4 qt_Matrix;\n"
               "attribute highp vec4 qt_VertexPosition;\n"
               "void main()\n"
               "{\n"
               "    gl_Position = qt_Matrix * qt_VertexPosition;\n"
               "}\n";
    }

    const char *fragmentShader() const override
    {
        return "uniform lowp vec4 color;\n"
               "void main()\n"
               "{\n"
               "    gl_FragColor = color;\n"
               "}\n";
    }

    char const *const *attributeNames() const override
    {
        static char const *const names[] = {"qt_VertexPosition", nullptr};
        return names;
    }

    void initialize() override
    {
        m_matrix = program()->uniformLocation("qt_Matrix");
        m_color = program()->uniformLocation("color");
    }

    void updateState(const RenderState &state, QSGMaterial *newMaterial, QSGMaterial *oldMaterial) override;

    void deactivate() override
    {
        restoreBlending(QOpenGLContext::currentContext()->functions());
        QSGMaterialShader::deactivate();
    }

private:
    // The scene graph's blending, for the materials after this one
    void restoreBlending(QOpenGLFunctions *f)
    {
        if (m_blendingChanged) {
            m_blendingChanged = false;
            f->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
    }

    int m_matrix{-1};
    int m_color{-1};
    bool m_blendingChanged{false};
};

class ProtectedContentMaterial : public QSGMaterial
{
public:
    QSGMaterialType *type() const override
    {
        static QSGMaterialType type;
        return &type;
    }

    QSGMaterialShader *createShader() const override { return new ProtectedContentShader; }

    int compare(const QSGMaterial *other) const override
    {
        return int(m_hole) - int(static_cast<const ProtectedContentMaterial *>(other)->m_hole);
    }

    void setHole(bool hole) { m_hole = hole; }
    bool hole() const { return m_hole; }

private:
    bool m_hole{true};
};

void ProtectedContentShader::updateState(const RenderState &state, QSGMaterial *newMaterial, QSGMaterial *)
{
    if (state.isMatrixDirty())
        program()->setUniformValue(m_matrix, state.combinedMatrix());

    QOpenGLFunctions *f = state.context()->functions();
    bool const hole = static_cast<ProtectedContentMaterial *>(newMaterial)->hole();
    float const opacity = state.opacity();
    if (hole && f->glIsEnabled(GL_BLEND)) {
        // Blended, as the scene graph draws what is not fully opaque (the
        // item fading in or out): the scene below keeps what the item's
        // opacity leaves of it, colour and coverage alike, and nothing is
        // added; the display shows the buffer through the rest. The scene
        // graph's own blending would add the hole's alpha as coverage.
        f->glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
        m_blendingChanged = true;
        program()->setUniformValue(m_color, QVector4D(0, 0, 0, opacity));
    } else {
        restoreBlending(f);
        // Not blended: transparent in place of what was there. Black is a
        // colour like any other (premultiplied).
        program()->setUniformValue(m_color, QVector4D(0, 0, 0, hole ? 0 : opacity));
    }
}
#else
// Qt 6 (RHI): a flat colour drawn without blending. Under an item that is
// not fully opaque it is blended after all, and then the hole is not there.
class ProtectedContentMaterial : public QSGFlatColorMaterial
{
public:
    ProtectedContentMaterial()
    {
        setHole(true);
    }

    void setHole(bool hole)
    {
        setColor(hole ? QColor(Qt::transparent) : QColor(Qt::black));
        // setColor() turns blending on for the transparent one
        setFlag(QSGMaterial::Blending, false);
    }
};
#endif

class PassthroughHoleNode : public QSGGeometryNode
{
public:
    PassthroughHoleNode() :
        m_geometry(QSGGeometry::defaultAttributes_Point2D(), 4)
    {
        setGeometry(&m_geometry);
        setMaterial(&m_material);
        // preprocess() runs each time a renderer is about to draw the node
        // (not when hidden): each frame, before anything of it is drawn
        setFlag(QSGNode::UsePreprocess);
    }

    ~PassthroughHoleNode() override
    {
        if (m_window)
            ClientBufferPassthrough::instance().withdraw(m_window, this);
    }

    // From the item (updatePaintNode()): the buffer and what the item shows
    // of it, in the item's own coordinates, as
    // MirSurfaceItem::passThroughPlacement() takes them; the window's device
    // pixel ratio and its size in pixels.
    void set(QWindow *window, std::shared_ptr<mir::graphics::Buffer> const &buffer,
             MirSurfaceItem::TexturePlacement const &placement, QRectF const &shown,
             qreal devicePixelRatio, QSize const &windowPixels)
    {
        if (m_window && m_window != window)
            ClientBufferPassthrough::instance().withdraw(m_window, this);
        m_window = window;
        m_buffer = buffer;
        m_shown = shown;
        m_devicePixelRatio = devicePixelRatio;
        m_windowPixels = windowPixels;
        if (placement.targetRect != m_placement.targetRect) {
            QSGGeometry::updateRectGeometry(&m_geometry, placement.targetRect);
            markDirty(QSGNode::DirtyGeometry);
        }
        m_placement = placement;
    }

    // Render thread, in each frame the node is drawn in, before it is drawn
    void preprocess() override
    {
        if (!m_window)
            return;
        ClientBufferPassthrough::Placement where;
        bool const hole = m_buffer && placeInWindow(&where);
        if (hole != m_hole) {
            m_hole = hole;
            m_material.setHole(hole);
            markDirty(QSGNode::DirtyMaterial);
        }
        if (hole) {
            ClientBufferPassthrough::instance().offer(m_window, this, m_buffer, where);
        } else {
            // Black now: not what an earlier rendering of this frame offered
            ClientBufferPassthrough::instance().withdraw(m_window, this);
            // Not shown, but its client must not wait for a frame callback forever
            passThroughConsumed(m_buffer);
        }
    }

private:
    // Whether the sink can show the buffer where the node is in the window's
    // frame, as the scene is now, and where that is.
    bool placeInWindow(ClientBufferPassthrough::Placement *where) const
    {
        if (!canPassThrough(m_buffer))
            return false;

        // The item's place in the window: the transform nodes above, up to
        // the window's root, as the scene graph has them for this frame
        // (QQuickItem::itemTransform() is the GUI thread's, and the item is
        // not asked when an ancestor moves).
        QMatrix4x4 toWindow;
        for (QSGNode const *node = parent(); node; node = node->parent()) {
            // Not drawn into the window's frame itself, though a renderer
            // draws it: the hidden source of an effect or a layer. The frame
            // gets that texture, blended; transparent pixels in it make no
            // hole in the frame.
            if (node->isSubtreeBlocked())
                return false;
            if (node->type() == QSGNode::TransformNodeType)
                toWindow = static_cast<QSGTransformNode const *>(node)->matrix() * toWindow;
        }
        QTransform itemToWindow = toWindow.toTransform();
        itemToWindow *= QTransform::fromScale(m_devicePixelRatio, m_devicePixelRatio);

        auto const size = m_buffer->size();
        return MirSurfaceItem::passThroughPlacement(
            m_placement, m_shown, QSize(size.width.as_int(), size.height.as_int()), itemToWindow,
            m_windowPixels, ClientBufferPassthrough::instance().canPlace(m_window), where);
    }

    QSGGeometry m_geometry;
    ProtectedContentMaterial m_material;
    QWindow *m_window{nullptr};
    std::shared_ptr<mir::graphics::Buffer> m_buffer;
    MirSurfaceItem::TexturePlacement m_placement;
    QRectF m_shown;
    qreal m_devicePixelRatio{1};
    QSize m_windowPixels;
    bool m_hole{true};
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
    // shown: the part the item shows of what the client shows in the extent
    // (placement.subSourceRect before the client's own source rectangle)
    struct Painted { QSGTexture *texture; TexturePlacement placement; QRectF shown; };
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
        const QRectF shown = placement.subSourceRect;
        BufferTransform transform = sub.transform;
        QRectF source = sub.source;
        auto *const mirBuffer = dynamic_cast<MirBufferSGTexture*>(sub.texture.data());
        if (mirBuffer && mirBuffer->rowsInverted()) {
            // The rows of this texture are the other way up: the client's
            // part of the buffer and the way the content lies in it, in
            // texture rows
            transform = transform.withRowsInverted();
            source = QRectF(source.x(), 1 - source.y() - source.height(), source.width(), source.height());
        }
        placement.transform = transform;
        if (source != wholeTexture || !transform.upright()) {
            // The client shows a part of its buffer in the extent (wp_viewport),
            // or turned or mirrored the content (buffer transform): the part
            // the item shows of the extent, as it lies in the buffer
            const QRectF part = transform.toBuffer(placement.subSourceRect);
            placement.subSourceRect = QRectF(source.x() + part.x() * source.width(),
                                             source.y() + part.y() * source.height(),
                                             part.width() * source.width(),
                                             part.height() * source.height());
        }
        painted.push_back({sub.texture.data(), placement, shown});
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
        auto *mirTexture = dynamic_cast<MirBufferSGTexture*>(p.texture);
        if (mirTexture && !mirTexture->hasBuffer())
            continue;   // a subsurface's buffer Mir has no texture for
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
        if (mirTexture && mirTexture->isProtected()) {
            // Protected video, never sampled: a hole the sink shows the
            // buffer in, or black where it cannot be shown as it is placed.
            // Which, the node finds out in each frame, from where it is then.
            auto *hole = dynamic_cast<PassthroughHoleNode*>(child);
            if (hole) {
                child = child->nextSibling();
            } else {
                hole = new PassthroughHoleNode;
                replace(child, hole);
            }
            qreal const dpr = window()->effectiveDevicePixelRatio();
            hole->set(window(), mirTexture->buffer(), p.placement, p.shown, dpr, window()->size() * dpr);
            continue;
        }
#endif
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
            external->set(mirTexture, p.placement.targetRect, p.placement.subSourceRect,
                          p.placement.transform, smooth());
            continue;
        }
#endif
        if (!p.placement.transform.upright()) {
            // Turned or mirrored by its client: drawn upright
            auto *transformed = dynamic_cast<TransformedImageNode*>(child);
            if (transformed) {
                child = child->nextSibling();
            } else {
                transformed = new TransformedImageNode;
                replace(child, transformed);
            }
            // texture is kept alive by m_subSurfaceTextures below
            transformed->set(p.texture, p.placement.targetRect, p.placement.subSourceRect,
                             p.placement.transform, smooth());
            continue;
        }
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
bool MirSurfaceItem::passThroughPlacement(const TexturePlacement &placement,
                                          const QRectF &shown,
                                          const QSize &bufferSize,
                                          const QTransform &itemToWindow,
                                          const QSize &windowSize,
                                          bool sinkPlaces,
                                          PassThroughPlacement *out)
{
    if (!out)
        return false;
    if (sinkPlaces)
        return computePassThroughPlacement(placement, bufferSize, itemToWindow, windowSize, out);

    // A sink that only shows whole upright buffers (the host compositor,
    // nested): exactly what a sink is given without placements. The
    // buffer goes there when the item shows all of what the client shows,
    // unturned, and the sink scales the whole buffer into that box, also
    // when it is partly outside the window. A source rectangle of the
    // client's is not said (the sink has no word for it) and does not keep
    // the buffer from being handed on; the box is rounded by corner and
    // size, not by its two corners, as pass_below() without placements has it.
    //
    // When the sink cannot place a turned or mirrored protected buffer (its
    // buffer transform, or rows the other way up), pass the buffer as stored,
    // scaled into the item's box. Try the combined transform first: the
    // item may already compensate for the client's transform.
    PassThroughPlacement whole;
    if (!computePassThroughPlacement(TexturePlacement{placement.targetRect, shown, placement.transform},
                                     bufferSize, itemToWindow, QSize(), &whole)
            || !whole.plain()) {
        if (!computePassThroughPlacement(TexturePlacement{placement.targetRect, shown, BufferTransform{}},
                                         bufferSize, itemToWindow, QSize(), &whole)
                || !whole.plain())
            return false;
    }
    QRectF const box = itemToWindow.mapRect(placement.targetRect);
    whole.position = QRect(qRound(box.x()), qRound(box.y()), qRound(box.width()), qRound(box.height()));
    if (whole.position.isEmpty())
        return false;
    *out = whole;
    return true;
}

bool MirSurfaceItem::computePassThroughPlacement(const TexturePlacement &placement,
                                                 const QSize &bufferSize,
                                                 const QTransform &itemToWindow,
                                                 const QSize &windowSize,
                                                 PassThroughPlacement *out)
{
    const QRectF &rect = placement.targetRect;
    if (!out || rect.isEmpty() || bufferSize.isEmpty() || !itemToWindow.isAffine())
        return false;

    // Where the texture's axes point in the window: x along u, y along v.
    // In the item they run from the corner of rect that shows the top left
    // of the buffer's part, as its client turned or mirrored the content.
    const auto axes = placement.transform.bufferAxes(rect);
    const QPointF topLeft = itemToWindow.map(axes[0]);
    const QPointF u = itemToWindow.map(axes[1]) - topLeft;
    const QPointF v = itemToWindow.map(axes[2]) - topLeft;
    // Within a hundredth of a pixel of an axis
    auto const none = [](qreal length) { return qAbs(length) < 0.01; };

    int rotation;
    bool mirrored;
    if (none(u.y()) && none(v.x())) {
        if (none(u.x()) || none(v.y()))
            return false;
        rotation = v.y() > 0 ? 0 : 180;
        mirrored = (u.x() > 0) != (v.y() > 0);
    } else if (none(u.x()) && none(v.y())) {
        if (none(u.y()) || none(v.x()))
            return false;
        rotation = u.y() > 0 ? 90 : 270;
        mirrored = (u.y() > 0) == (v.x() > 0);
        // The flip comes before the turn: flipped, the same x axis is
        // reached by the opposite quarter turn
        if (mirrored)
            rotation = 360 - rotation;
    } else {
        return false;
    }

    // The part of the buffer the texture shows in rect, in buffer pixels
    const QRectF &part = placement.subSourceRect;
    QRectF source(part.x() * bufferSize.width(), part.y() * bufferSize.height(),
                  part.width() * bufferSize.width(), part.height() * bufferSize.height());
    if (source.isEmpty())
        return false;

    QRectF box = itemToWindow.mapRect(rect);
    if (!windowSize.isEmpty()) {
        const QRectF visible = box & QRectF(QPointF(0, 0), QSizeF(windowSize));
        if (visible.isEmpty())
            return false;
        if (visible != box) {
            // Cut to the window; the source loses the same share on the
            // edges that lie there (rect's edges are the source's, as the
            // buffer's transform lays them)
            const QRectF shown = itemToWindow.inverted().mapRect(visible) & rect;
            if (shown.isEmpty())
                return false;
            const QRectF kept = placement.transform.toBuffer(
                QRectF((shown.x() - rect.x()) / rect.width(), (shown.y() - rect.y()) / rect.height(),
                       shown.width() / rect.width(), shown.height() / rect.height()));
            source = QRectF(source.x() + kept.x() * source.width(),
                            source.y() + kept.y() * source.height(),
                            kept.width() * source.width(),
                            kept.height() * source.height());
            box = visible;
        }
    }

    // Edges to whole pixels, as the hole's are rasterised
    const QPoint boxTopLeft(qRound(box.left()), qRound(box.top()));
    const QPoint boxBottomRight(qRound(box.right()), qRound(box.bottom()));
    const QRect position(boxTopLeft, QSize(boxBottomRight.x() - boxTopLeft.x(), boxBottomRight.y() - boxTopLeft.y()));
    if (position.isEmpty())
        return false;

    // All of the buffer is said with no source at all
    const qreal slack = 1e-3;
    const bool whole = qAbs(source.left()) < slack && qAbs(source.top()) < slack
            && qAbs(source.right() - bufferSize.width()) < slack
            && qAbs(source.bottom() - bufferSize.height()) < slack;

    out->position = position;
    out->source = whole ? QRectF() : source;
    out->mirrored = mirrored;
    out->rotation = rotation;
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
