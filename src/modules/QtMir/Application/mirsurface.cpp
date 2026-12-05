/*
 * Copyright (C) 2015-2017 Canonical Ltd.
 * Copyright (C) 2020 UBports Foundation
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

#include "mirsurface.h"
#include "mirsurfacelistmodel.h"
#include "namedcursor.h"
#include "session_interface.h"
#include "surfacemanager.h"
#include "timer.h"
#include "timestamp.h"
#include "devicekeys.h"
#include "tracepoints.h"
#include "application.h"

// from common dir
#include <debughelpers.h>
#include "mirqtconversion.h"

// mirserver
#include <eventbuilder.h>
#include <surfaceobserver.h>

// Mir
#include <mir/geometry/rectangle.h>
#include <mir/version.h>
#include <mir_toolkit/cursors.h>

// miroil
#include <miroil/surface.h>
#include <miroil/surface_observer.h>

// mirserver
#include <logging.h>

// Qt
#include <QElapsedTimer>
#include <QQmlEngine>
#include <QPixmap>

// std
#include <limits>

using namespace qtmir;
namespace shellapp = lomiri::shell::application;

#define DEBUG_MSG qCDebug(QTMIR_SURFACES).nospace() << "MirSurface[" << (void*)this << "," << appId() << "]::" << __func__
#define INFO_MSG qCInfo(QTMIR_SURFACES).nospace() << "MirSurface[" << (void*)this << "," << appId() << "]::" << __func__
#define WARNING_MSG qCWarning(QTMIR_SURFACES).nospace() << "MirSurface[" << (void*)this << "," << appId() << "]::" << __func__

namespace {

enum class DirtyState {
    Clean = 0,
    Name = 1 << 1,
    Type = 1 << 2,
    State = 1 << 3,
    RestoreRect = 1 << 4,
    Children = 1 << 5,
    MinSize = 1 << 6,
    MaxSize = 1 << 7,
};
Q_DECLARE_FLAGS(DirtyStates, DirtyState)

qint64 msecsSinceReference()
{
    static QElapsedTimer elapsedTimer;
    elapsedTimer.start();
    return elapsedTimer.msecsSinceReference();
}

// Where a renderable is drawn, from the surface's top left
QRectF extentOf(mir::geometry::Rectangle const& streamPosition, mir::geometry::Point const& surfaceTopLeft)
{
    return QRectF(
        streamPosition.left().as_int() - surfaceTopLeft.x.as_int(),
        streamPosition.top().as_int() - surfaceTopLeft.y.as_int(),
        streamPosition.size.width.as_int(),
        streamPosition.size.height.as_int());
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
// The buffer transform of a renderable (a wl_surface's, which Mir gives each
// renderable of a window: its own surface and every subsurface). Mir's mirror
// mode comes before the turn; mirrored top to bottom is mirrored left to
// right and turned half way round.
BufferTransform transformOf(MirOrientation orientation, MirMirrorMode mirrorMode)
{
    BufferTransform transform;
    switch (orientation) {
    case mir_orientation_left:     transform.quarterTurns = 1; break;
    case mir_orientation_inverted: transform.quarterTurns = 2; break;
    case mir_orientation_right:    transform.quarterTurns = 3; break;
    default:                       transform.quarterTurns = 0; break;
    }
    if (mirrorMode == mir_mirror_mode_horizontal) {
        transform.mirrored = true;
    } else if (mirrorMode == mir_mirror_mode_vertical) {
        transform.mirrored = true;
        transform.quarterTurns = (transform.quarterTurns + 2) & 3;
    }
    return transform;
}

QRectF sourceOf(mir::geometry::RectangleD const& bounds, mir::geometry::Size const& bufferSize);

// Mir creates a new buffer for every frame. The same buffer comes again when
// its client commits only another buffer transform, viewport or scale: Mir
// then submits it with another transform, part of the buffer, or size.
bool renderableBufferChanged(const MirSurfaceInterface::SubSurfaceTextures &slots,
                             const mir::graphics::RenderableList &renderables,
                             mir::geometry::Point const& surfaceTopLeft)
{
    for (size_t i = 0; i < renderables.size() && i < slots.size(); i++) {
        auto texture = qSharedPointerDynamicCast<MirBufferSGTexture>(slots[i].texture);
        if (!texture) continue;
        auto const buffer = renderables[i]->buffer();
        if (texture->buffer() != buffer) return true;
        if (slots[i].transform != transformOf(renderables[i]->orientation(), renderables[i]->mirror_mode()))
            return true;
        if (buffer && slots[i].source != sourceOf(renderables[i]->src_bounds(), buffer->size()))
            return true;
        if (slots[i].extent != extentOf(renderables[i]->screen_position(), surfaceTopLeft))
            return true;
    }
    return false;
}
#endif

} // namespace {

class MirSurface::SurfaceObserverImpl : public SurfaceObserver, public miroil::SurfaceObserver
{
public:
    SurfaceObserverImpl();
    virtual ~SurfaceObserverImpl();

    void setListener(QObject *listener);

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 30, 0)
    void attrib_changed(mir::scene::Surface const*, MirWindowAttrib, int) override;
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(1, 6, 0)
    void content_resized_to(mir::scene::Surface const*, mir::geometry::Size const&) override;
    void window_resized_to(mir::scene::Surface const*, mir::geometry::Size const&) override {}
#else
    void resized_to(mir::scene::Surface const*, mir::geometry::Size const&) override;
#endif
    void moved_to(mir::scene::Surface const*, mir::geometry::Point const&) override {}
    void hidden_set_to(mir::scene::Surface const*, bool) override;

    // Get new frame notifications from Mir, called from a Mir thread.
    void frame_posted(mir::scene::Surface const*, int frames_available, mir::geometry::Size const& size ) override;

    void alpha_set_to(mir::scene::Surface const*, float) override {}
    void transformation_set_to(mir::scene::Surface const*, glm::mat4 const&) override {}
    void cursor_image_set_to(mir::scene::Surface const*, mir::graphics::CursorImage const&) override;
    void orientation_set_to(mir::scene::Surface const*, MirOrientation) override {}
    void client_surface_close_requested(mir::scene::Surface const*) override {}
    void keymap_changed(mir::scene::Surface const*, MirInputDeviceId, std::string const&, std::string const&,
                        std::string const&, std::string const&) override {}
    void renamed(mir::scene::Surface const*, char const * name) override;
    void cursor_image_removed(mir::scene::Surface const*) override;

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 25, 0)
    void placed_relative(mir::scene::Surface const*, mir::geometry::Rectangle const& placement) override;
#endif

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 27, 0)
    void input_consumed(mir::scene::Surface const*, MirEvent const* event) override;
    void start_drag_and_drop(mir::scene::Surface const*, std::vector<uint8_t> const& handle) override;
#endif

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(1, 4, 0)
    void depth_layer_set_to(mir::scene::Surface const*, MirDepthLayer) override {}
#endif

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(1, 5, 0)
    void application_id_set_to(mir::scene::Surface const* /* surf */, std::string const& /* application_id */) override {};
#endif

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 22, 0)
    void mirror_mode_set_to(mir::scene::Surface const*, MirMirrorMode) override {}
#endif

#else
    void attrib_changed(MirWindowAttrib, int) override;
    void resized_to(mir::geometry::Size const&) override;
    void moved_to(mir::geometry::Point const&) override {}
    void hidden_set_to(bool) override;

    // Get new frame notifications from Mir, called from a Mir thread.
    void frame_posted(int frames_available, mir::geometry::Size const& size ) override;

    void alpha_set_to(float) override {}
    void transformation_set_to(glm::mat4 const&) override {}
    void reception_mode_set_to(mir::input::InputReceptionMode) override {}
    void cursor_image_set_to(mir::graphics::CursorImage const&) override;
    void orientation_set_to(MirOrientation) override {}
    void client_surface_close_requested() override {}
    void keymap_changed(MirInputDeviceId, std::string const&, std::string const&,
                        std::string const&, std::string const&) override {}
    void renamed(char const * name) override;
    void cursor_image_removed() override;

    void placed_relative(mir::geometry::Rectangle const& placement) override;

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 27, 0)
    void input_consumed(MirEvent const* event) override;
    void start_drag_and_drop(std::vector<uint8_t> const& handle) override;
#endif
#endif

private:
    QCursor createQCursorFromMirCursorImage(const mir::graphics::CursorImage &cursorImage);
    QObject *m_listener;
    bool m_framesPosted;
    QMap<QByteArray, Qt::CursorShape> m_cursorNameToShape;
};

class MirSurface::WindowNotifierObserverImpl : public WindowNotifierObserver
{
public:
    WindowNotifierObserverImpl(MirSurface* surface, const miral::Window &window)
        : WindowNotifierObserver(window)
    {
        connect(this, &WindowNotifierObserver::windowRemoved, this, [surface]() {
            surface->setLive(false);
        });
        connect(this, &WindowNotifierObserver::windowReady, this, [surface]() {
            tracepoint(qtmir, firstFrameDrawn); // MirAL decides surface ready when it swaps its first frame
            surface->setReady();
        });
        connect(this, &WindowNotifierObserver::windowMoved, this, [surface](const QPoint topLeft) {
            surface->setPosition(topLeft);
        });
        connect(this, &WindowNotifierObserver::windowStateChanged, this, [surface](Mir::State state) {
            surface->updateState(state);
        });
        connect(this, &WindowNotifierObserver::windowFocusChanged,   this, [surface]( bool focused) {
            surface->setFocused(focused);
        });
        connect(this, &WindowNotifierObserver::windowRequestedRaise, this, [surface]() {
            surface->requestFocus();
        });
    }
};

MirSurface::MirSurface(NewWindow newWindowInfo,
        WindowControllerInterface* controller,
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
        mir::graphics::GLRenderingProvider& glProvider,
#endif
        SessionInterface *session,
        MirSurface *parentSurface)
    : MirSurfaceInterface()
    , m_window{newWindowInfo.windowInfo.window()}
    , m_extraInfo{getExtraInfo(newWindowInfo.windowInfo)}
    , m_name{QString::fromStdString(newWindowInfo.windowInfo.name())}
    , m_type{newWindowInfo.windowInfo.type()}
    , m_minWidth{newWindowInfo.windowInfo.min_width().as_int()}
    , m_minHeight{newWindowInfo.windowInfo.min_height().as_int()}
    , m_maxWidth{newWindowInfo.windowInfo.max_width().as_int()}
    , m_maxHeight{newWindowInfo.windowInfo.max_height().as_int()}
    , m_incWidth{newWindowInfo.windowInfo.width_inc().as_int()}
    , m_incHeight{newWindowInfo.windowInfo.height_inc().as_int()}
    , m_surface(std::make_shared<miroil::Surface>(newWindowInfo.surface))
    , m_session(session)
    , m_controller(controller)
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    , m_glProvider(glProvider)
#endif
    , m_orientationAngle(Mir::Angle0)
    , m_visible(newWindowInfo.windowInfo.is_visible())
    , m_live(true)
    , m_surfaceObserver(std::make_shared<SurfaceObserverImpl>())
    , m_windowModelObserver(std::make_shared<WindowNotifierObserverImpl>(this, m_window))
    , m_size(toQSize(m_window.size()))
    , m_state(toQtState(newWindowInfo.windowInfo.state()))
    , m_shellChrome(toQtShellChrome(newWindowInfo.windowInfo.shell_chrome()))
    , m_parentSurface(parentSurface)
    , m_childSurfaceList(new MirSurfaceListModel(this))
    , m_appId(newWindowInfo.windowInfo.application_id())
{
    DEBUG_MSG << "("
        << "type=" << mirSurfaceTypeToStr(m_type)
        << ",state=" << lomiriShellApiMirStateToStr(m_state)
        << ",size=(" << m_size.width() << "," << m_size.height() << ")"
        << ",parentSurface=" << m_parentSurface
        << ")";

    m_position = convertDisplayToLocalCoords(toQPoint(m_window.top_left()));

    SurfaceObserver::registerObserverForSurface(m_surfaceObserver.get(), m_surface->get_wrapped());
    m_surface->add_observer(m_surfaceObserver);

    connect(m_surfaceObserver.get(), &SurfaceObserver::framesPosted, this, &MirSurface::onFramesPostedObserved);
    connect(m_surfaceObserver.get(), &SurfaceObserver::attributeChanged, this, &MirSurface::onAttributeChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::nameChanged, this, &MirSurface::onNameChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::cursorChanged, this, &MirSurface::setCursor);
    connect(m_surfaceObserver.get(), &SurfaceObserver::hiddenChanged, this, &MirSurface::updateVisible);
    connect(m_surfaceObserver.get(), &SurfaceObserver::minimumWidthChanged, this, &MirSurface::onMinimumWidthChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::minimumHeightChanged, this, &MirSurface::onMinimumHeightChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::maximumWidthChanged, this, &MirSurface::onMaximumWidthChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::maximumHeightChanged, this, &MirSurface::onMaximumHeightChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::widthIncrementChanged, this, &MirSurface::onWidthIncrementChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::heightIncrementChanged, this, &MirSurface::onHeightIncrementChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::shellChromeChanged, this, [&](MirShellChrome shell_chrome) {
        setShellChrome(toQtShellChrome(shell_chrome));
    });
    connect(m_surfaceObserver.get(), &SurfaceObserver::inputBoundsChanged, this, &MirSurface::setInputBounds);
    connect(m_surfaceObserver.get(), &SurfaceObserver::confinesMousePointerChanged, this, &MirSurface::confinesMousePointerChanged);
    connect(m_surfaceObserver.get(), &SurfaceObserver::resized, this, [this](QSize const &size){
        m_size = size;
        m_sizePendingChange = false;
        QMetaObject::invokeMethod(this, "emitSizeChanged", Qt::QueuedConnection);
    });
    m_surfaceObserver->setListener(this);

    connect(session, &SessionInterface::stateChanged, this, [this]() {
        if (clientIsRunning() && m_pendingResize.isValid()) {
            resize(m_pendingResize.width(), m_pendingResize.height());
            m_pendingResize = QSize(-1, -1);
        }
    });

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    connect(&m_frameDropperTimer, &QTimer::timeout,
            this, &MirSurface::dropPendingBuffer);
    // Rationale behind the frame dropper and its interval value:
    //
    // We want to give ample room for Qt scene graph to have a chance to fetch and render
    // the next pending buffer before we take the drastic action of dropping it (so don't set
    // it anywhere close to our target render interval).
    //
    // We also want to guarantee a minimal frames-per-second (fps) frequency for client applications
    // as they get stuck on swap_buffers() if there's no free buffer to swap to yet (ie, they
    // are all pending consumption by the compositor, us). But on the other hand, we don't want
    // that minimal fps to be too high as that would mean this timer would be triggered way too often
    // for nothing causing unnecessary overhead as actually dropping frames from an app should
    // in practice rarely happen.
    m_frameDropperTimer.setInterval(200);
    m_frameDropperTimer.setSingleShot(false);
#endif

    QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);

    setCloseTimer(new Timer);

    m_requestedPosition.rx() = std::numeric_limits<int>::min();
    m_requestedPosition.ry() = std::numeric_limits<int>::min();
}

MirSurface::~MirSurface()
{
    DEBUG_MSG << "() viewCount=" << m_views.count();

    Q_ASSERT(m_views.isEmpty());

    QMutexLocker locker(&m_mutex);
    m_surface->remove_observer(m_surfaceObserver);

    delete m_closeTimer;

    Q_EMIT destroyed(this); // Early warning, while MirSurface methods can still be accessed.
}

void MirSurface::onFramesPostedObserved()
{
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    // restart the frame dropper so that items have enough time to render the next frame.
    m_frameDropperTimer.start();
#endif

    Q_EMIT framesPosted();
}

void MirSurface::onAttributeChanged(const MirWindowAttrib attribute, const int /*value*/)
{
    switch (attribute) {
    case mir_window_attrib_type:
        DEBUG_MSG << " type = " << mirSurfaceTypeToStr(type());
        Q_EMIT typeChanged(type());
        break;
    default:
        break;
    }
}

Mir::Type MirSurface::type() const
{
    switch (m_type) {
    case mir_window_type_normal:
        return Mir::NormalType;

    case mir_window_type_utility:
        return Mir::UtilityType;

    case mir_window_type_dialog:
        return Mir::DialogType;

    case mir_window_type_gloss:
        return Mir::GlossType;

    case mir_window_type_freestyle:
        return Mir::FreeStyleType;

    case mir_window_type_menu:
        return Mir::MenuType;

    case mir_window_type_inputmethod:
        return Mir::InputMethodType;

    case mir_window_type_satellite:
        return Mir::SatelliteType;

    case mir_window_type_tip:
        return Mir::TipType;

    default:
        return Mir::UnknownType;
    }
}

namespace {
QSize sizeOf(mir::geometry::Rectangle const& rect)
{
    return QSize{rect.size.width.as_int(), rect.size.height.as_int()};
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
// The part of its buffer a renderable shows (Renderable::src_bounds(), buffer
// pixels; a client's wp_viewport source rectangle), normalised to the buffer.
// All of it for anything that is not a proper part of the buffer, and always
// with QTMIR_VIEWPORT_SOURCE=0 in the environment: the whole buffer is then
// stretched over the extent, as a renderer that reads no source rectangle shows it.
QRectF sourceOf(mir::geometry::RectangleD const& bounds, mir::geometry::Size const& bufferSize)
{
    const QRectF whole(0, 0, 1, 1);
    static const bool honoured = qgetenv("QTMIR_VIEWPORT_SOURCE") != "0";
    if (!honoured)
        return whole;
    const qreal width = bufferSize.width.as_int();
    const qreal height = bufferSize.height.as_int();
    if (width <= 0 || height <= 0)
        return whole;
    const QRectF source(bounds.left().as_value() / width, bounds.top().as_value() / height,
                        bounds.size.width.as_value() / width, bounds.size.height.as_value() / height);
    const qreal slack = 1e-6;
    if (!(source.width() > 0) || !(source.height() > 0)
            || source.left() < -slack || source.top() < -slack
            || source.right() > 1 + slack || source.bottom() > 1 + slack)
        return whole;
    if (qAbs(source.left()) <= slack && qAbs(source.top()) <= slack
            && qAbs(source.width() - 1) <= slack && qAbs(source.height() - 1) <= slack)
        return whole;
    return source;
}
#endif
}

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
void MirSurface::dropPendingBuffer()
{
    QMutexLocker locker(&m_mutex);

    bool allStop = true;

    for (auto it = m_outputTextures.begin(); it != m_outputTextures.end(); ++it) {
        const qintptr userId = it.key();
        OutputTextures &output = it.value();

        int framesPending = m_surface->buffers_ready_for_compositor((void*)userId);
        if (framesPending == 0) continue;

        auto renderables = m_surface->generate_renderables((void*)userId);
        if (renderables.size() == 0) {
            // No renderables, so there is nothing to consume and nothing to drop.
            continue;
        }

        allStop = false;
        output.frameNumber++;

        // Cycle every stream, or the client stays blocked on it. Non-creating on
        // purpose: this runs on the GUI thread, and a texture created here would
        // later be destroyed without a GL context.
        for (size_t i = 0; i < renderables.size(); i++) {
            auto texture = i < output.slots.size()
                ? qSharedPointerCast<MirBufferSGTexture>(output.slots[i].texture)
                : QSharedPointer<MirBufferSGTexture>();
            if (!texture) { renderables[i]->buffer(); continue; } // consume
            // Avoid holding two buffers for the compositor at the same time. Thus
            // free the current before acquiring the next
            texture->freeBuffer();
            texture->setBuffer(renderables[i]->buffer());
            texture->setTextureSize(sizeOf(renderables[i]->screen_position()));
        }

        framesPending = m_surface->buffers_ready_for_compositor((void*)userId);
        if (framesPending > 0) {
            // restart the frame dropper to give MirSurfaceItems enough time to render the next frame.
            // queued since the timer lives in a different thread
            DEBUG_MSG << "() - there are still buffers ready for compositor. starting frame dropper";
            QMetaObject::invokeMethod(&m_frameDropperTimer, "start", Qt::QueuedConnection);
        }
        Q_EMIT frameDropped();
    }

    // only stop if all textures are updated
    if (allStop) {
        // The client can't possibly be blocked in swap buffers if the
        // queue is empty. So we can safely enter deep sleep now. If the
        // client provides any new frames, the timer will get restarted
        // via scheduleTextureUpdate()...
        m_frameDropperTimer.stop();
    }
}

void MirSurface::stopFrameDropper()
{
    DEBUG_MSG << "()";
    m_frameDropperTimer.stop();
}

void MirSurface::startFrameDropper()
{
    DEBUG_MSG << "()";
    if (!m_frameDropperTimer.isActive()) {
        m_frameDropperTimer.start();
    }
}
#endif

bool MirSurface::updateTexture(qintptr userId)
{
    QMutexLocker locker(&m_mutex);

    // Creates this output's texture set on first use.
    return updateTextureLocked(userId, m_outputTextures[userId]);
}

MirSurface::SubSurfaceTextures MirSurface::textures(qintptr userId) const
{
    QMutexLocker locker(&m_mutex);

    auto it = m_outputTextures.constFind(userId);
    if (it == m_outputTextures.constEnd()) return {};

    // Hand out nothing until slot 0 has composited a buffer:
    // MirSurfaceItem::updatePaintNode dereferences it unchecked.
    auto const primary = it->slots.empty()
        ? QSharedPointer<MirBufferSGTexture>()
        : qSharedPointerDynamicCast<MirBufferSGTexture>(it->slots[0].texture);
    if (!primary || !primary->hasBuffer()) return {};

    return it->slots;
}

bool MirSurface::updateTextureLocked(qintptr userId, OutputTextures &output)
{
    auto const primaryTexture = [&output]() {
        return output.slots.empty()
            ? QSharedPointer<MirBufferSGTexture>()
            : qSharedPointerDynamicCast<MirBufferSGTexture>(output.slots[0].texture);
    };

    auto renderables = m_surface->generate_renderables((void*)userId);

    if (renderables.size() > 0 &&
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
            (m_surface->buffers_ready_for_compositor((void*)userId) > 0
#else
            (renderableBufferChanged(output.slots, renderables, m_surface->top_left())
#endif
             || !primaryTexture() || !primaryTexture()->hasBuffer()
             // a subsurface appearing or disappearing must refresh even without a new buffer
             || output.slots.size() != renderables.size())
        ) {
        // Shrinking drops the strong refs, which is how a vanished subsurface is released.
        output.slots.resize(renderables.size());
        output.frameNumber++;

        auto const mirTopLeft = m_surface->top_left();

        for (size_t i = 0; i < renderables.size(); i++) {
            auto &slot = output.slots[i];
            if (!slot.texture) {
                // The factory may legitimately return null (test overrides do).
                slot.texture = QSharedPointer<QSGTexture>(m_textureFactory());
            }
            auto texture = qSharedPointerDynamicCast<MirBufferSGTexture>(slot.texture);
            if (!texture) { renderables[i]->buffer(); continue; } // consume; don't block the client
            // Avoid holding two buffers for the compositor at the same time. Thus
            // free the current before acquiring the next
            texture->freeBuffer();
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
            texture->setBuffer(renderables[i]->buffer());
#else
            auto const buffer = renderables[i]->buffer();
            texture->setBuffer(buffer, m_glProvider);
            slot.source = buffer
                ? sourceOf(renderables[i]->src_bounds(), buffer->size())
                : QRectF(0, 0, 1, 1);
            slot.transform = transformOf(renderables[i]->orientation(), renderables[i]->mirror_mode());
#endif
            // Mir scales the buffer to this extent; use it, not the raw buffer size.
            texture->setTextureSize(sizeOf(renderables[i]->screen_position()));
            slot.extent = extentOf(renderables[i]->screen_position(), mirTopLeft);

            if (i == 0) {
                // Per-output copy; the mirror keeps windowExtents() as it was.
                if (m_extents != slot.extent) {
                    m_extents = slot.extent;
                }
            }
        }
    }

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    if (m_surface->buffers_ready_for_compositor((void*)userId) > 0) {
        // restart the frame dropper to give MirSurfaceItems enough time to render the next frame.
        // queued since the timer lives in a different thread
        QMetaObject::invokeMethod(&m_frameDropperTimer, "start", Qt::QueuedConnection);
    }
#endif

    auto const primary = primaryTexture();
    return primary && primary->hasBuffer();
}

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
bool MirSurface::numBuffersReadyForCompositor(qintptr userId)
{
    QMutexLocker locker(&m_mutex);
    return m_surface->buffers_ready_for_compositor((void*)userId);
}
#endif

void MirSurface::setFocused(bool value)
{
    if (m_focused == value)
        return;

    DEBUG_MSG << "(" << value << ")";

    m_focused = value;
    Q_EMIT focusedChanged(value);

    if (m_focused) {
        /*
            Ensure the window that got a key down also gets the corresponding key up

            Otherwise it will be left in a inconsistent state (with a pressed key hanging around).

            QQuickWindow's input dispatching doesn't guarantee that for its QQuickItems.
            So we have to do it ourselves.

            This can happen when qml active focus changes in response to a key press.
            Eg: client creates a child window in response to a Ctrl+O. By the time the user
            releases the Ctrl, active focus will already be in the child window, so the child window
            will get the release event instead of the top-level one. To solve this, once the top-level
            window gets active focus again, we synthesize KeyRelease events for all keys this window
            thinks are still pressed.
        */
        releaseAllPressedKeys();
    }
}

void MirSurface::setViewActiveFocus(qintptr viewId, bool value)
{
    if (value && !m_activelyFocusedViews.contains(viewId)) {
        m_activelyFocusedViews.insert(viewId);
        updateActiveFocus();
    } else if (!value && (m_activelyFocusedViews.contains(viewId) || m_neverSetSurfaceFocus)) {
        m_activelyFocusedViews.remove(viewId);
        updateActiveFocus();
    }
}

bool MirSurface::activeFocus() const
{
    return !m_activelyFocusedViews.empty();
}

void MirSurface::updateActiveFocus()
{
    if (!m_session) {
        return;
    }

    // Temporary hotfix for http://pad.lv/1483752
    if (m_session->childSessions()->rowCount() > 0) {
        // has child trusted session, ignore any focus change attempts
        DEBUG_MSG << "() has child trusted session, ignore any focus change attempts";
        return;
    }

    // TODO Figure out what to do here
    /*
    if (m_activelyFocusedViews.isEmpty()) {
        DEBUG_MSG << "() unfocused";
        m_controller->setActiveFocus(m_window, false);
    } else {
        DEBUG_MSG << "() focused";
        m_controller->setActiveFocus(m_window, true);
    }
    */

    m_neverSetSurfaceFocus = false;
}

void MirSurface::updateVisible()
{
    const bool visible = !(m_state == Mir::HiddenState || m_state == Mir::MinimizedState) && m_surface->visible();

    if (m_visible != visible) {
        m_visible = visible;
        Q_EMIT visibleChanged(visible);
    }
}

void MirSurface::close()
{
    if (m_closingState == Closing) {
        return;
    }

    DEBUG_MSG << "()";

    m_closingState = Closing;
    Q_EMIT closeRequested();
    m_closeTimer->start();

    if (m_window) {
        m_controller->requestClose(m_window);
    }
}

void MirSurface::forceClose()
{
    DEBUG_MSG << "()";

    if (m_window) {
        m_controller->forceClose(m_window);
    }
}

void MirSurface::resize(int width, int height)
{
    if (!clientIsRunning()) {
        m_pendingResize = QSize(width, height);
        return;
    }

    bool mirSizeIsDifferent = width != m_size.width() || height != m_size.height();

    if (mirSizeIsDifferent || m_sizePendingChange) {
        m_controller->resize(m_window, QSize(width, height));
        m_sizePendingChange = true;
        DEBUG_MSG << " old (" << m_size.width() << "," << m_size.height() << ")"
                  << ", new (" << width << "," << height << ")";
    }
}

QPoint MirSurface::position() const
{
    return m_position;
}

void MirSurface::setPosition(const QPoint newDisplayPosition)
{
    QPoint newPosition = convertDisplayToLocalCoords(newDisplayPosition);
    if (m_position != newPosition) {
        m_position = newPosition;
        Q_EMIT positionChanged(newPosition);

        // Parent might have moved but children might stay put (in display coords). This
        // means different local child coords, hence the need to update them.
        for (int i = 0; i < m_childSurfaceList->count(); ++i) {
            auto childSurface = static_cast<MirSurface*>(m_childSurfaceList->get(i));
            childSurface->updatePosition();
        }
    }
}

QSize MirSurface::size() const
{
    return m_size;
}

QRectF MirSurface::windowExtents()
{
    return m_extents;
}

Mir::State MirSurface::state() const
{
    return m_state;
}

Mir::OrientationAngle MirSurface::orientationAngle() const
{
    return m_orientationAngle;
}

void MirSurface::setOrientationAngle(Mir::OrientationAngle angle)
{
    MirOrientation mirOrientation;

    if (angle == m_orientationAngle) {
        return;
    }

    m_orientationAngle = angle;

    switch (angle) {
    case Mir::Angle0:
        mirOrientation = mir_orientation_normal;
        break;
    case Mir::Angle90:
        mirOrientation = mir_orientation_right;
        break;
    case Mir::Angle180:
        mirOrientation = mir_orientation_inverted;
        break;
    case Mir::Angle270:
        mirOrientation = mir_orientation_left;
        break;
    default:
        qCWarning(QTMIR_SURFACES, "Unsupported orientation angle: %d", angle);
        return;
    }

    if (m_surface) {
        m_surface->set_orientation(mirOrientation);
    }

    Q_EMIT orientationAngleChanged(angle);
}

QString MirSurface::name() const
{
    return m_name;
}

QString MirSurface::persistentId() const
{
    return m_extraInfo->persistentId;
}

void MirSurface::requestState(Mir::State state)
{
    DEBUG_MSG << "(" << lomiriShellApiMirStateToStr(state) << ")";
    m_controller->requestState(m_window, state);
}

void MirSurface::setLive(bool value)
{
    if (value != m_live) {
        DEBUG_MSG << "(" << value << ")";
        m_live = value;
        Q_EMIT liveChanged(value);
    }
}

bool MirSurface::live() const
{
    return m_live;
}

bool MirSurface::visible() const
{
    return m_visible;
}

void MirSurface::mousePressEvent(QMouseEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::mouseMoveEvent(QMouseEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::mouseReleaseEvent(QMouseEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::hoverEnterEvent(QHoverEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::hoverLeaveEvent(QHoverEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::hoverMoveEvent(QHoverEvent *event)
{
    auto ev = EventBuilder::instance()->reconstructMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

void MirSurface::wheelEvent(QWheelEvent *event)
{
    auto ev = EventBuilder::instance()->makeMirEvent(event);
    auto ev1 = reinterpret_cast<MirPointerEvent const*>(ev.get());
    m_controller->deliverPointerEvent(m_window, ev1);
    event->accept();
}

namespace {
// keyGoesToClient() (devicekeys.h) for the Mir of this build. The keys that the
// shell makes are those of InputEventGenerator::sendKeyTo().
bool handedToClient(const QKeyEvent *qtEvent)
{
    return qtmir::keyGoesToClient(qtmir::mirDeliversDeviceKeys(), qtEvent->timestamp());
}
} // namespace

void MirSurface::keyPressEvent(QKeyEvent *qtEvent)
{
    if (!handedToClient(qtEvent)) {
        // The client has it from Mir. A press still brings Mir's keyboard
        // focus to this window when it is elsewhere, as handing the key over
        // does (deliverKeyboardEvent()); a minimised window stays as it is,
        // which activate() would change. Not recorded as pressed: its
        // release is not handed on either.
        if (!qtEvent->isAutoRepeat() && !m_focused && m_state != Mir::MinimizedState && m_controller)
            m_controller->activate(m_window);
        qtEvent->accept();
        return;
    }

    {
        if (!qtEvent->isAutoRepeat()) {
            Q_ASSERT(!isKeyPressed(qtEvent->nativeScanCode()));
            PressedKey pressedKey(qtEvent, msecsSinceReference());
            auto info = EventBuilder::instance()->find_info(qtEvent->timestamp());
            if (info) {
                pressedKey.deviceId = info->device_id;
            }
            m_pressedKeys.append(std::move(pressedKey));
        }
    }

    auto ev = EventBuilder::instance()->makeMirEvent(qtEvent);
    auto ev1 = reinterpret_cast<MirKeyboardEvent const*>(ev.get());
    m_controller->deliverKeyboardEvent(m_window, ev1);
    qtEvent->accept();
}

void MirSurface::keyReleaseEvent(QKeyEvent *qtEvent)
{
    // The same rule as for the press, so that the release of a key from a
    // device never takes the place of a shell key's.
    if (!handedToClient(qtEvent))
        return;

    if (isKeyPressed(qtEvent->nativeScanCode())) {
        forgetPressedKey(qtEvent->nativeScanCode());
        auto ev = EventBuilder::instance()->makeMirEvent(qtEvent);
        auto ev1 = reinterpret_cast<MirKeyboardEvent const*>(ev.get());
        m_controller->deliverKeyboardEvent(m_window, ev1);
    } else {
        // don't send a release event for a key for which we did not send a press in the first place
    }
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void MirSurface::touchEvent(Qt::KeyboardModifiers mods,
                            const QList<QEventPoint> &touchPoints,
                            Qt::TouchPointStates touchPointStates,
                            ulong timestamp)
#else
void MirSurface::touchEvent(Qt::KeyboardModifiers mods,
                            const QList<QTouchEvent::TouchPoint> &touchPoints,
                            Qt::TouchPointStates touchPointStates,
                            ulong timestamp)
#endif
{
    auto ev = EventBuilder::instance()->makeMirEvent(mods, touchPoints, touchPointStates, timestamp);
    if (mir_input_event_get_type(mir_event_get_input_event(ev.get())) == mir_input_event_type_pointer) {
        // A pen's tip comes back as a pointer event of the tool (see EventBuilder)
        m_controller->deliverPointerEvent(m_window, reinterpret_cast<MirPointerEvent const*>(ev.get()));
        return;
    }
    auto ev1 = reinterpret_cast<MirTouchEvent const*>(ev.get());
    m_controller->deliverTouchEvent(m_window, ev1);
}

bool MirSurface::clientIsRunning() const
{
    return (m_session &&
            (m_session->state() == SessionInterface::State::Running
             || m_session->state() == SessionInterface::State::Starting
             || m_session->state() == SessionInterface::State::Suspending))
        || !m_session;
}

bool MirSurface::isBeingDisplayed() const
{
    return !m_views.isEmpty();
}

void MirSurface::registerView(qintptr viewId)
{
    m_views.insert(viewId, MirSurface::View{false});
    DEBUG_MSG << "(" << viewId << ")" << " after=" << m_views.count();
    if (m_views.count() == 1) {
        Q_EMIT isBeingDisplayedChanged();
    }
}

void MirSurface::unregisterView(qintptr viewId)
{
    m_views.remove(viewId);
    DEBUG_MSG << "(" << viewId << ")" << " after=" << m_views.count() << " live=" << m_live;
    if (m_views.count() == 0) {
        Q_EMIT isBeingDisplayedChanged();
    }
    updateExposure();
    setViewActiveFocus(viewId, false);
}

void MirSurface::setViewExposure(qintptr viewId, bool exposed)
{
    if (!m_views.contains(viewId)) return;

    m_views[viewId].exposed = exposed;
    updateExposure();
}

void MirSurface::updateExposure()
{
    // Only update exposure after client has swapped a frame (aka surface is "ready"). MirAL only considers
    // a surface visible after it has drawn something
    if (!m_ready) {
        return;
    }

    bool newExposed = false;
    QHashIterator<qintptr, View> i(m_views);
    while (i.hasNext()) {
        i.next();
        newExposed |= i.value().exposed;
    }

    const bool oldExposed = (m_surface->query(mir_window_attrib_visibility) == mir_window_visibility_exposed);

    if (newExposed != oldExposed) {
        DEBUG_MSG << "(" << newExposed << ")";

        m_surface->configure(mir_window_attrib_visibility,
                             newExposed ? mir_window_visibility_exposed : mir_window_visibility_occluded);
    }
}

unsigned int MirSurface::currentFrameNumber(qintptr userId) const
{
    QMutexLocker locker(&m_mutex);
    auto it = m_outputTextures.constFind(userId);
    return it == m_outputTextures.constEnd() ? 0 : it->frameNumber;
}

void MirSurface::emitSizeChanged()
{
    qCDebug(QTMIR_SURFACES).nospace() << "MirSurface[" << (void*)this << "," << appId() << "]::sizeChanged(" << m_size << ")";
    Q_EMIT sizeChanged(m_size);
}

QString MirSurface::appId() const
{
    QString appId = QString::fromStdString(m_appId);
    return appId;
}

void MirSurface::setKeymap(const QString &layoutPlusVariant)
{
    if (m_keymap == layoutPlusVariant) {
        return;
    }

    DEBUG_MSG << "(" << layoutPlusVariant << ")";

    m_keymap = layoutPlusVariant;
    Q_EMIT keymapChanged(m_keymap);

    applyKeymap();
}

QString MirSurface::keymap() const
{
    return m_keymap;
}

void MirSurface::applyKeymap()
{
    QStringList stringList = m_keymap.split('+', Qt::SkipEmptyParts);

    QString layout = stringList[0];
    QString variant;

    if (stringList.count() > 1) {
        variant = stringList[1];
    }

    if (layout.isEmpty()) {
        WARNING_MSG << "Setting keymap with empty layout is not supported";
        return;
    }

    try
    {
        m_surface->set_keymap(MirInputDeviceId(), "", layout.toStdString(), variant.toStdString(), "");
    }
    catch(std::exception const& e)
    {
        WARNING_MSG << "Setting keymap failed:" << e.what();
    }
}

QCursor MirSurface::cursor() const
{
    return m_cursor;
}

Mir::ShellChrome MirSurface::shellChrome() const
{
    return m_shellChrome;
}

void MirSurface::setShellChrome(Mir::ShellChrome shellChrome)
{
    if (m_shellChrome != shellChrome) {
        m_shellChrome = shellChrome;

        Q_EMIT shellChromeChanged(shellChrome);
    }
}

bool MirSurface::inputAreaContains(const QPoint &point) const
{
    bool result;


    // Can't use it due to https://bugs.launchpad.net/mir/+bug/1598936
    // FIXME: Use the line below instead of m_inputBounds once this bug gets fixed.
    //result = m_surface->input_area_contains(mir::geometry::Point(point.x(), point.y()));

    if (m_inputBounds.isNull()) {
        result = true;
    } else {
        result = m_inputBounds.contains(point);
    }

    return result;
}

void MirSurface::updateState(Mir::State newState)
{
    if (newState == m_state) {
        return;
    }
    DEBUG_MSG << "(" << lomiriShellApiMirStateToStr(newState) << ")";

    m_state = newState;
    Q_EMIT stateChanged(state());

    // Mir determines visibility from the state, it may have changed
    updateVisible();
}

void MirSurface::setReady()
{
    if (!m_ready) {
        DEBUG_MSG << "()";
        m_ready = true;
        // X11 override-redirect windows (e.g. GTK menus) are created hidden miral-side but
        // BasicSurface::hidden stays false, so Mir never fires advise_state_change to restore them.
        if (m_state == Mir::HiddenState && m_surface->visible()) {
            m_state = Mir::RestoredState;
            Q_EMIT stateChanged(state());
        }
        updateVisible(); // as Mir can change m_surface->visible() to true after first frame swap
        Q_EMIT ready();
        updateExposure();
    }
}

void MirSurface::setCursor(const QCursor &cursor)
{
    DEBUG_MSG << "(" << qtCursorShapeToStr(cursor.shape()) << ")";

    m_cursor = cursor;
    Q_EMIT cursorChanged(m_cursor);
}

int MirSurface::minimumWidth() const
{
    return m_minWidth;
}

int MirSurface::minimumHeight() const
{
    return m_minHeight;
}

int MirSurface::maximumWidth() const
{
    return m_maxWidth;
}

int MirSurface::maximumHeight() const
{
    return m_maxHeight;
}

int MirSurface::widthIncrement() const
{
    return m_incWidth;
}

int MirSurface::heightIncrement() const
{
    return m_incHeight;
}

bool MirSurface::focused() const
{
    return m_focused;
}

QRect MirSurface::inputBounds() const
{
    return m_inputBounds;
}

bool MirSurface::confinesMousePointer() const
{
    return m_surface->is_confined_to_window();
}

bool MirSurface::allowClientResize() const
{
    return m_extraInfo->allowClientResize;
}

void MirSurface::setAllowClientResize(bool value)
{
    if (m_extraInfo->allowClientResize != value) {
        QMutexLocker locker(&m_extraInfo->mutex);
        m_extraInfo->allowClientResize = value;
        Q_EMIT allowClientResizeChanged(value);
    }
}

void MirSurface::activate()
{
    DEBUG_MSG << "()";
    if (m_live) {
        m_controller->activate(m_window);
    }
}

void MirSurface::onCloseTimedOut()
{
    Q_ASSERT(m_closingState == Closing);

    DEBUG_MSG << "()";

    m_closingState = CloseOverdue;

    if (m_live) {
        if (m_session && m_session->application()) {
            Application *app = static_cast<Application*>(m_session->application());
            if (app->isClosing()) {
                // If the application is in progress of closing, we let the
                // applicationManager handle closing it.
                DEBUG_MSG << "(), app is in the process of closing, not " <<
                    "forcing to close.";
                return;
            } else {
                // Otherwise, it's ignoring our polite request to close. It
                // might be showing an "unsaved data, are you sure you want to
                // quit?" dialog, but on the phone the user has swiped the app
                // away. There's no convenient way to bring it back for the
                // dialog.
                // FIXME: We should have a way to ask the user if they'd like
                // to kill the app.
                // ref https://github.com/ubports/ubuntu-touch/issues/1417
                if (app->isTouchApp()) {
                    WARNING_MSG << "(), app with ID " << app->appId() << " has " <<
                        "ignored request to close a window. Terminating the " <<
                        "application. This could be a bug in the application.";
                    app->terminate();
                }
            }
        } else {
            // Weird zombie surface. Removing it may still cause problems later
            // since this should almost never occur.
            WARNING_MSG << "(), force closing surface with no app session. " <<
                "Expect strange behavior.";
            m_controller->forceClose(m_window);
        }
    } else {
        // In case this is a weird combie process, just try to remove the application it was related to
        if (m_session && m_session->application()) {
            Application *app = static_cast<Application*>(m_session->application());

            WARNING_MSG << "(), app with ID " << app->appId() << " has " <<
                    "ignored request to close a window. Maybe it is dead already?" <<
                    "Terminating the application anyway.";
            app->terminate();
        } else {
            WARNING_MSG << "() object is still alive despite being not live "
                    "and has no session. Something hold us up? Will now try to "
                    "ask Mir to force close this surface. Expect strange "
                    "behavior.";

            try {
                m_controller->forceClose(m_window);
            } catch (const std::out_of_range&) {
                WARNING_MSG << "() and Mir doesn't even have this surface "
                        "anymore. What on earth is happenning???";
                // At this point there's nothing else we can do...
            }
        }
    }
}

void MirSurface::setCloseTimer(AbstractTimer *timer)
{
    bool timerWasRunning = false;

    if (m_closeTimer) {
        timerWasRunning = m_closeTimer->isRunning();
        delete m_closeTimer;
    }

    m_closeTimer = timer;
    m_closeTimer->setInterval(3000);
    m_closeTimer->setSingleShot(true);
    connect(m_closeTimer, &AbstractTimer::timeout, this, &MirSurface::onCloseTimedOut);

    if (timerWasRunning) {
        m_closeTimer->start();
    }
}

std::shared_ptr<SurfaceObserver> MirSurface::surfaceObserver() const
{
    return m_surfaceObserver;
}

void MirSurface::setTextureFactory(std::function<QSGTexture*()> factory)
{
    QMutexLocker locker(&m_mutex);
    m_textureFactory = std::move(factory);
}

void MirSurface::setInputBounds(const QRect &rect)
{
    if (m_inputBounds != rect) {
        DEBUG_MSG << "(" << rect << ")";
        m_inputBounds = rect;
        Q_EMIT inputBoundsChanged(m_inputBounds);
    }
}

QPoint MirSurface::requestedPosition() const
{
    return m_requestedPosition;
}

void MirSurface::setRequestedPosition(const QPoint &point)
{
    if (point != m_requestedPosition) {
        DEBUG_MSG << "(" << point << ")";
        m_requestedPosition = point;
        Q_EMIT requestedPositionChanged(m_requestedPosition);

        if (m_live) {
            m_controller->move(m_window, convertLocalToDisplayCoords(m_requestedPosition));
        }
    }
}

void MirSurface::onMinimumWidthChanged(int minWidth)
{
    if (m_minWidth != minWidth)
    {
        m_minWidth = minWidth;
        Q_EMIT minimumWidthChanged(minWidth);
    }
}

void MirSurface::onMinimumHeightChanged(int minHeight)
{
    if (m_minHeight != minHeight)
    {
        m_minHeight = minHeight;
        Q_EMIT minimumHeightChanged(minHeight);
    }
}

void MirSurface::onMaximumWidthChanged(int maxWidth)
{
    if (m_maxWidth != maxWidth)
    {
        m_maxWidth = maxWidth;
        Q_EMIT maximumWidthChanged(maxWidth);
    }
}

void MirSurface::onMaximumHeightChanged(int maxHeight)
{
    if (m_maxHeight != maxHeight)
    {
        m_maxHeight = maxHeight;
        Q_EMIT maximumHeightChanged(maxHeight);
    }
}

void MirSurface::onWidthIncrementChanged(int incWidth)
{
    if (m_incWidth != incWidth)
    {
        m_incWidth = incWidth;
        Q_EMIT widthIncrementChanged(incWidth);
    }
}

void MirSurface::onHeightIncrementChanged(int incHeight)
{
    if (m_incHeight != incHeight)
    {
        m_incHeight = incHeight;
        Q_EMIT heightIncrementChanged(incHeight);
    }
}

void MirSurface::onNameChanged(const QString &name)
{
    if (m_name != name)
    {
        m_name = name;
        Q_EMIT nameChanged(name);
    }
}

MirSurface::SurfaceObserverImpl::SurfaceObserverImpl()
    : m_listener(nullptr)
    , m_framesPosted(false)
{
    // mir cursor names, used by the mir protocol

    m_cursorNameToShape[mir_default_cursor_name] = Qt::ArrowCursor;
    m_cursorNameToShape[mir_arrow_cursor_name] = Qt::ArrowCursor;
    m_cursorNameToShape[mir_crosshair_cursor_name] = Qt::CrossCursor;
    m_cursorNameToShape[mir_busy_cursor_name] =  Qt::WaitCursor;
    m_cursorNameToShape[mir_caret_cursor_name] = Qt::IBeamCursor;
    m_cursorNameToShape[mir_vertical_resize_cursor_name] = Qt::SizeVerCursor;
    m_cursorNameToShape[mir_horizontal_resize_cursor_name] = Qt::SizeHorCursor;
    m_cursorNameToShape[mir_diagonal_resize_bottom_to_top_cursor_name] = Qt::SizeBDiagCursor;
    m_cursorNameToShape[mir_diagonal_resize_top_to_bottom_cursor_name] = Qt::SizeFDiagCursor;
    m_cursorNameToShape[mir_omnidirectional_resize_cursor_name] = Qt::SizeAllCursor;
    m_cursorNameToShape["none"] = Qt::BlankCursor; // Mir2 forgot to export the symbol?
    m_cursorNameToShape[mir_vsplit_resize_cursor_name] = Qt::SplitVCursor;
    m_cursorNameToShape[mir_hsplit_resize_cursor_name] = Qt::SplitHCursor;
    m_cursorNameToShape[mir_pointing_hand_cursor_name] = Qt::PointingHandCursor;
    m_cursorNameToShape[mir_open_hand_cursor_name] = Qt::OpenHandCursor;
    m_cursorNameToShape[mir_closed_hand_cursor_name] = Qt::ClosedHandCursor;

    // xcursor names, used by our cursor themes

    m_cursorNameToShape["left_ptr"] = Qt::ArrowCursor;
    m_cursorNameToShape["up_arrow"] = Qt::UpArrowCursor;
    m_cursorNameToShape["cross"] = Qt::CrossCursor;
    m_cursorNameToShape["watch"] = Qt::WaitCursor;
    m_cursorNameToShape["xterm"] = Qt::IBeamCursor;
    m_cursorNameToShape["size_ver"] = Qt::SizeVerCursor;
    m_cursorNameToShape["size_hor"] = Qt::SizeHorCursor;
    m_cursorNameToShape["size_bdiag"] = Qt::SizeBDiagCursor;
    m_cursorNameToShape["size_fdiag"] = Qt::SizeFDiagCursor;
    m_cursorNameToShape["size_all"] = Qt::SizeAllCursor;
    m_cursorNameToShape["blank"] = Qt::BlankCursor;
    m_cursorNameToShape["split_v"] = Qt::SplitVCursor;
    m_cursorNameToShape["split_h"] = Qt::SplitHCursor;
    m_cursorNameToShape["hand"] = Qt::PointingHandCursor;
    m_cursorNameToShape["forbidden"] = Qt::ForbiddenCursor;
    m_cursorNameToShape["whats_this"] = Qt::WhatsThisCursor;
    m_cursorNameToShape["left_ptr_watch"] = Qt::BusyCursor;
    m_cursorNameToShape["openhand"] = Qt::OpenHandCursor;
    m_cursorNameToShape["closedhand"] = Qt::ClosedHandCursor;
    m_cursorNameToShape["dnd-copy"] = Qt::DragCopyCursor;
    m_cursorNameToShape["dnd-move"] = Qt::DragMoveCursor;
    m_cursorNameToShape["dnd-link"] = Qt::DragLinkCursor;

    qRegisterMetaType<MirShellChrome>("MirShellChrome");
}

MirSurface::SurfaceObserverImpl::~SurfaceObserverImpl()
{
}

void MirSurface::SurfaceObserverImpl::setListener(QObject *listener)
{
    m_listener = listener;
    if (m_framesPosted) {
        Q_EMIT framesPosted();
    }
}
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 30, 0)
void MirSurface::SurfaceObserverImpl::frame_posted(mir::scene::Surface const*, int /*frames_available*/, mir::geometry::Size const& /*size*/)
{
    m_framesPosted = true;
    if (m_listener) {
        Q_EMIT framesPosted();
    }
}

void MirSurface::SurfaceObserverImpl::renamed(mir::scene::Surface const*, char const * name)
{
    Q_EMIT nameChanged(QString::fromUtf8(name));
}

void MirSurface::SurfaceObserverImpl::cursor_image_removed(mir::scene::Surface const*)
{
    Q_EMIT cursorChanged(QCursor());
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 25, 0)
void MirSurface::SurfaceObserverImpl::placed_relative(mir::scene::Surface const*, mir::geometry::Rectangle const& /*placement*/)
{
}
#endif

void MirSurface::SurfaceObserverImpl::attrib_changed(mir::scene::Surface const*, MirWindowAttrib attribute, int value)
{
    if (m_listener) {
        Q_EMIT attributeChanged(attribute, value);
    }
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(1, 6, 0)
void MirSurface::SurfaceObserverImpl::content_resized_to(mir::scene::Surface const*, mir::geometry::Size const&size)
#else
void MirSurface::SurfaceObserverImpl::resized_to(mir::scene::Surface const*, mir::geometry::Size const&size)
#endif
{
    Q_EMIT resized(QSize(size.width.as_int(), size.height.as_int()));
}

void MirSurface::SurfaceObserverImpl::hidden_set_to(mir::scene::Surface const*, bool hide)
{
    Q_EMIT hiddenChanged(hide);
}

void MirSurface::SurfaceObserverImpl::cursor_image_set_to(mir::scene::Surface const*, const mir::graphics::CursorImage &cursorImage)
{
    QCursor qcursor = createQCursorFromMirCursorImage(cursorImage);
    Q_EMIT cursorChanged(qcursor);
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 27, 0)
void MirSurface::SurfaceObserverImpl::input_consumed(mir::scene::Surface const*, MirEvent const* /*event*/)
{
}

void MirSurface::SurfaceObserverImpl::start_drag_and_drop(mir::scene::Surface const*, std::vector<uint8_t> const& /*handle*/)
{
}
#endif
#else
void MirSurface::SurfaceObserverImpl::frame_posted(int /*frames_available*/, mir::geometry::Size const& /*size*/)
{
    m_framesPosted = true;
    if (m_listener) {
        Q_EMIT framesPosted();
    }
}

void MirSurface::SurfaceObserverImpl::renamed(char const * name)
{
    Q_EMIT nameChanged(QString::fromUtf8(name));
}

void MirSurface::SurfaceObserverImpl::cursor_image_removed()
{
    Q_EMIT cursorChanged(QCursor());
}

void MirSurface::SurfaceObserverImpl::placed_relative(mir::geometry::Rectangle const& /*placement*/)
{
}

void MirSurface::SurfaceObserverImpl::attrib_changed(MirWindowAttrib attribute, int value)
{
    if (m_listener) {
        Q_EMIT attributeChanged(attribute, value);
    }
}

void MirSurface::SurfaceObserverImpl::resized_to(mir::geometry::Size const&size)
{
    Q_EMIT resized(QSize(size.width.as_int(), size.height.as_int()));
}

void MirSurface::SurfaceObserverImpl::hidden_set_to(bool hide)
{
    Q_EMIT hiddenChanged(hide);
}

void MirSurface::SurfaceObserverImpl::cursor_image_set_to(const mir::graphics::CursorImage &cursorImage)
{
    QCursor qcursor = createQCursorFromMirCursorImage(cursorImage);
    Q_EMIT cursorChanged(qcursor);
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 27, 0)
void MirSurface::SurfaceObserverImpl::input_consumed(MirEvent const* /*event*/)
{
}

void MirSurface::SurfaceObserverImpl::start_drag_and_drop(std::vector<uint8_t> const& /*handle*/)
{
}
#endif
#endif

QCursor MirSurface::SurfaceObserverImpl::createQCursorFromMirCursorImage(const mir::graphics::CursorImage &cursorImage) {
    if (cursorImage.as_argb_8888() == nullptr) {
        // Must be a named cursor
        auto namedCursor = dynamic_cast<const qtmir::NamedCursor*>(&cursorImage);
        Q_ASSERT(namedCursor != nullptr);
        if (namedCursor) {
            // NB: If we need a named cursor not covered by Qt::CursorShape, we won't be able to
            //     used Qt's cursor API anymore for transmitting MirSurface's cursor image.

            Qt::CursorShape cursorShape = Qt::ArrowCursor;
            {
                auto iterator = m_cursorNameToShape.constFind(namedCursor->name());
                if (iterator == m_cursorNameToShape.constEnd()) {
                    qCWarning(QTMIR_SURFACES).nospace() << "SurfaceObserver: unrecognized cursor name "
                                                        << namedCursor->name();
                } else {
                    cursorShape = iterator.value();
                }
            }
            return QCursor(cursorShape);
        } else {
            // shouldn't happen
            return QCursor();
        }
    } else {
        QImage image((const uchar*)cursorImage.as_argb_8888(),
                     cursorImage.size().width.as_int(), cursorImage.size().height.as_int(), QImage::Format_ARGB32);

        return QCursor(QPixmap::fromImage(image), cursorImage.hotspot().dx.as_int(), cursorImage.hotspot().dy.as_int());
    }
}

void MirSurface::requestFocus()
{
    DEBUG_MSG << "()";
    Q_EMIT focusRequested();
}

QPoint MirSurface::convertDisplayToLocalCoords(const QPoint &displayPos) const
{
    QPoint localPos = displayPos;

    if (m_surface->parent()) {
        auto parentPos = miroil::Surface(m_surface->parent()).top_left();
        localPos.rx() -= parentPos.x.as_int();
        localPos.ry() -= parentPos.y.as_int();
    }

    return localPos;
}

QPoint MirSurface::convertLocalToDisplayCoords(const QPoint &localPos) const
{
    QPoint displayPos = localPos;

    if (m_surface->parent()) {
        auto parentPos = miroil::Surface(m_surface->parent()).top_left();
        displayPos.rx() += parentPos.x.as_int();
        displayPos.ry() += parentPos.y.as_int();
    }

    return displayPos;
}

shellapp::MirSurfaceInterface *MirSurface::parentSurface() const
{
    return m_parentSurface;
}

shellapp::MirSurfaceListInterface *MirSurface::childSurfaceList() const
{
    return m_childSurfaceList;
}

void MirSurface::updatePosition()
{
    QPoint point(m_surface->top_left().x.as_int(),m_surface->top_left().y.as_int());
    setPosition(point);
}

bool MirSurface::isKeyPressed(quint32 nativeScanCode) const
{
    for (const auto &pressedKey : m_pressedKeys) {
        if (pressedKey.nativeScanCode == nativeScanCode) {
            return true;
        }
    }
    return false;
}

void MirSurface::forgetPressedKey(quint32 nativeScanCode)
{
    for (int i = 0; i < m_pressedKeys.count(); ++i) {
        if (m_pressedKeys[i].nativeScanCode == nativeScanCode) {
            m_pressedKeys.removeAt(i);
            return;
        }
    }
}

void MirSurface::releaseAllPressedKeys()
{
    for (auto &pressedKey : m_pressedKeys) {
        auto deltaMs = (ulong)(msecsSinceReference() - pressedKey.msecsSinceReference);
        ulong timestamp = pressedKey.timestamp + deltaMs;
        // A key that the shell made (Qt timestamp 0) is released now
        auto const time = pressedKey.timestamp == 0
            ? EventBuilder::shellKeyTime()
            : uncompressTimestamp<qtmir::Timestamp>(qtmir::Timestamp(timestamp));

        auto ev = EventBuilder::instance()->make_key_event(pressedKey.deviceId,
                time,
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 17, 0)
                std::vector<uint8_t>{},
#endif
                mir_keyboard_action_up, pressedKey.nativeVirtualKey, pressedKey.nativeScanCode,
                mir_input_event_modifier_none);

        auto ev1 = reinterpret_cast<MirKeyboardEvent const*>(ev.get());
        m_controller->deliverKeyboardEvent(m_window, ev1);
    }
    m_pressedKeys.clear();
}

MirSurface::PressedKey::PressedKey(QKeyEvent *qtEvent, qint64 msecsSinceReference)
    : nativeVirtualKey(qtEvent->nativeVirtualKey())
    , nativeScanCode(qtEvent->nativeScanCode())
    , timestamp(qtEvent->timestamp())
    , msecsSinceReference(msecsSinceReference)
{
}
