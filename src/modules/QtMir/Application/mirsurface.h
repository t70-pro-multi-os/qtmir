/*
 * Copyright (C) 2015-2017 Canonical Ltd.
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

#ifndef QTMIR_MIRSURFACE_H
#define QTMIR_MIRSURFACE_H

#include "mirsurfaceinterface.h"
#include "mirsurfacelistmodel.h"

// Qt
#include <QCursor>
#include <QMutex>
#include <QPointer>
#include <QRect>
#include <QSharedPointer>
#include <QWeakPointer>
#include <QSet>
#include <QTimer>
#include <QList>
#include <QKeyEvent>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEventPoint>
#else
#include <QTouchEvent>
#endif

#include <functional>

#include "mirbuffersgtexture.h"
#include "windowcontrollerinterface.h"
#include "windowmodelnotifier.h"

// mir
#include <mir/version.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 19, 0)
#include <mir/graphics/platform.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 31, 0)
#include <mir/graphics/rendering_providers.h>
#endif
#endif
#include <mir_toolkit/common.h>
#include <miroil/surface.h>


class SurfaceObserver;

namespace qtmir {

class AbstractTimer;
class MirSurfaceListModel;
class SessionInterface;

class MirSurface : public MirSurfaceInterface
{
    Q_OBJECT

public:
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 19, 0)
    MirSurface(qtmir::NewWindow windowInfo,
               WindowControllerInterface *controller,
               SessionInterface *session = nullptr,
               MirSurface *parentSurface = nullptr);
#else
    MirSurface(qtmir::NewWindow windowInfo,
               WindowControllerInterface *controller,
               mir::graphics::GLRenderingProvider& glProvider,
               SessionInterface *session = nullptr,
               MirSurface *parentSurface = nullptr);
#endif
    virtual ~MirSurface();

    ////
    // lomiri::shell::application::MirSurfaceInterface

    Mir::Type type() const override;

    QString name() const override;

    QString persistentId() const override;

    QSize size() const override;
    void resize(int width, int height) override;
    Q_INVOKABLE void resize(const QSize &size) override { resize(size.width(), size.height()); }

    QPoint position() const override;

    QPoint requestedPosition() const override;
    void setRequestedPosition(const QPoint &) override;

    Mir::State state() const override;

    bool live() const override;

    bool visible() const override;

    Mir::OrientationAngle orientationAngle() const override;
    void setOrientationAngle(Mir::OrientationAngle angle) override;

    int minimumWidth() const override;
    int minimumHeight() const override;
    int maximumWidth() const override;
    int maximumHeight() const override;
    int widthIncrement() const override;
    int heightIncrement() const override;

    bool focused() const override;
    QRect inputBounds() const override;

    bool confinesMousePointer() const override;

    bool allowClientResize() const override;
    void setAllowClientResize(bool) override;

    Q_INVOKABLE void activate() override;

    lomiri::shell::application::MirSurfaceInterface *parentSurface() const override;
    lomiri::shell::application::MirSurfaceListInterface *childSurfaceList() const override;

    Q_INVOKABLE void close() override;
    Q_INVOKABLE void forceClose() override;

    ////
    // qtmir::MirSurfaceInterface

    void setLive(bool value) override;

    bool isReady() const override { return m_ready; }

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    void stopFrameDropper() override;
    void startFrameDropper() override;
#endif

    bool isBeingDisplayed() const override;

    void registerView(qintptr viewId) override;
    void unregisterView(qintptr viewId) override;
    void setViewExposure(qintptr viewId, bool exposed) override;

    // methods called from the rendering (scene graph) thread:
    bool updateTexture(qintptr userId) override;
    SubSurfaceTextures textures(qintptr userId) const override;
    unsigned int currentFrameNumber(qintptr userId) const override;
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    bool numBuffersReadyForCompositor(qintptr userId) override;
#endif
    // end of methods called from the rendering (scene graph) thread

    void setFocused(bool focus) override;

    void setViewActiveFocus(qintptr viewId, bool value) override;
    bool activeFocus() const override;

    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void touchEvent(Qt::KeyboardModifiers qmods,
            const QList<QEventPoint> &qtTouchPoints,
            Qt::TouchPointStates qtTouchPointStates,
            ulong qtTimestamp) override;
#else
    void touchEvent(Qt::KeyboardModifiers qmods,
            const QList<QTouchEvent::TouchPoint> &qtTouchPoints,
            Qt::TouchPointStates qtTouchPointStates,
            ulong qtTimestamp) override;
#endif

    QString appId() const override;

    QCursor cursor() const override;

    void setKeymap(const QString &) override;
    QString keymap() const override;

    Mir::ShellChrome shellChrome() const override;

    SessionInterface* session() override { return m_session.data(); }

    bool inputAreaContains(const QPoint &) const override;

    void requestFocus() override;

    QRectF windowExtents() override;

    ////
    // Own API
    void setPosition(const QPoint newPosition);
    void updateState(Mir::State state);
    void setReady();
    miral::Window window() const { return m_window; }

    // useful for tests
    void setCloseTimer(AbstractTimer *timer);
    std::shared_ptr<SurfaceObserver> surfaceObserver() const;
    void setTextureFactory(std::function<QSGTexture*()> factory);

public Q_SLOTS:
    ////
    // lomiri::shell::application::MirSurfaceInterface
    void requestState(Mir::State qmlState) override;

    ////
    // qtmir::MirSurfaceInterface
    void setShellChrome(Mir::ShellChrome shellChrome) override;

private Q_SLOTS:
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    void dropPendingBuffer();
#endif
    void onAttributeChanged(const MirWindowAttrib, const int);
    void onFramesPostedObserved();
    void emitSizeChanged();
    void setCursor(const QCursor &cursor);
    void onCloseTimedOut();
    void setInputBounds(const QRect &rect);

private:
    void syncSurfaceSizeWithItemSize();
    bool clientIsRunning() const;
    void updateExposure();
    void applyKeymap();
    void updateActiveFocus();
    void updateVisible();
    void onNameChanged(const QString &name);
    void onMinimumWidthChanged(int minWidth);
    void onMinimumHeightChanged(int minHeight);
    void onMaximumWidthChanged(int maxWidth);
    void onMaximumHeightChanged(int maxHeight);
    void onWidthIncrementChanged(int incWidth);
    void onHeightIncrementChanged(int incHeight);
    QPoint convertDisplayToLocalCoords(const QPoint &displayPos) const;
    QPoint convertLocalToDisplayCoords(const QPoint &localPos) const;
    void updatePosition();

    // Handling of missing key release events from Qt
    bool isKeyPressed(quint32 nativeScanCode) const;
    void forgetPressedKey(quint32 nativeScanCode);
    void releaseAllPressedKeys();

    // One texture set per rendering output (the userId is the QQuickWindow).
    // Slot i holds renderables[i]'s texture and extent, the surface's own
    // stream being slot 0.
    struct OutputTextures {
        SubSurfaceTextures slots;
        unsigned int frameNumber{0};
    };

    bool updateTextureLocked(qintptr userId, OutputTextures &output);

    const miral::Window m_window;
    const std::shared_ptr<ExtraWindowInfo> m_extraInfo;
    QString m_name;
    MirWindowType m_type;
    int m_minWidth;
    int m_minHeight;
    int m_maxWidth;
    int m_maxHeight;
    int m_incWidth;
    int m_incHeight;

    const std::shared_ptr<miroil::Surface> m_surface; // keep copy of the Surface for lifecycle
    QPointer<SessionInterface> m_session;
    WindowControllerInterface *const m_controller;
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 19, 0)
    mir::graphics::GLRenderingProvider& m_glProvider;
#endif

    //FIXME -  have to save the state as Mir has no getter for it (bug:1357429)
    Mir::OrientationAngle m_orientationAngle;

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    QTimer m_frameDropperTimer;
#endif

    mutable QMutex m_mutex;

    QHash<qintptr, OutputTextures> m_outputTextures;
    // Test seam; makes the texture for a slot. The result may be null.
    std::function<QSGTexture*()> m_textureFactory{[]{ return new MirBufferSGTexture; }};

    bool m_ready{false};
    bool m_visible;
    bool m_live;
    struct View {
        bool exposed;
    };
    QHash<qintptr, View> m_views;

    QSet<qintptr> m_activelyFocusedViews;
    bool m_neverSetSurfaceFocus{true};

    class SurfaceObserverImpl;
    std::shared_ptr<SurfaceObserverImpl> m_surfaceObserver;
    class WindowNotifierObserverImpl;
    std::shared_ptr<WindowNotifierObserverImpl> m_windowModelObserver;

    QPoint m_position;
    QPoint m_requestedPosition;
    QSize m_size;
    bool m_sizePendingChange;
    QSize m_pendingResize;
    QString m_keymap;
    QRectF m_extents;

    QCursor m_cursor;
    Mir::State m_state; // FIXME: remove when Mir gains additional window states to match Mir::State
    Mir::ShellChrome m_shellChrome;

    QRect m_inputBounds;

    bool m_focused{false};

    enum ClosingState {
        NotClosing = 0,
        Closing = 1,
        CloseOverdue = 2
    };
    ClosingState m_closingState{NotClosing};
    AbstractTimer *m_closeTimer{nullptr};

    // assumes parent won't be destroyed before its children
    MirSurface *m_parentSurface;

    MirSurfaceListModel *m_childSurfaceList;

    // Track all keys that we told our mir window are currently pressed
    struct PressedKey {
        PressedKey() {}
        PressedKey(QKeyEvent *qtEvent, qint64 msecsSinceReference);
        quint32 nativeVirtualKey{0};
        quint32 nativeScanCode{0};
        ulong timestamp{0};
        MirInputDeviceId deviceId{0};
        qint64 msecsSinceReference{0};
    };
    QVector<PressedKey> m_pressedKeys;

    std::string m_appId;
};

} // namespace qtmir

#endif // QTMIR_MIRSURFACE_H
