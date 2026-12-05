/*
 * Copyright (C) 2015-2016 Canonical Ltd.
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

#ifndef QTMIR_MIRSURFACEINTERFACE_H
#define QTMIR_MIRSURFACEINTERFACE_H

// Lomiri Shell API
#include "buffertransform.h"
#include <lomiri/shell/application/MirSurfaceInterface.h>

#include "session_interface.h"

// mir
#include <mir/version.h>

// Qt
#include <QCursor>
#include <QPoint>
#include <QRectF>
#include <QSharedPointer>
#include <QTouchEvent>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEventPoint>
#endif

#include <vector>

class QHoverEvent;
class QMouseEvent;
class QKeyEvent;
class QSGTexture;

namespace qtmir {

class MirSurfaceInterface : public lomiri::shell::application::MirSurfaceInterface
{
    Q_OBJECT

public:
    MirSurfaceInterface(QObject *parent = nullptr) : lomiri::shell::application::MirSurfaceInterface(parent) {}
    virtual ~MirSurfaceInterface() {}

    virtual void setLive(bool value) = 0;

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    virtual void stopFrameDropper() = 0;
    virtual void startFrameDropper() = 0;
#endif

    virtual bool isBeingDisplayed() const = 0;

    virtual void registerView(qintptr viewId) = 0;
    virtual void unregisterView(qintptr viewId) = 0;
    virtual void setViewExposure(qintptr viewId, bool exposed) = 0;

    // methods called from the rendering (scene graph) thread:
    struct SubSurfaceTexture
    {
        QRectF extent;
        QSharedPointer<QSGTexture> texture;
        // The part of the texture shown in extent, in the texture's normalised
        // coordinates: all of it, unless the client set a wp_viewport source
        // rectangle (a video decoder's buffer with padding rows, a cropped layer).
        QRectF source{0, 0, 1, 1};
        // What the client did to the content of the buffer (its buffer
        // transform); extent shows the content upright. source is a part of
        // the buffer as it is stored.
        BufferTransform transform;
    };
    using SubSurfaceTextures = std::vector<SubSurfaceTexture>;

    // Acquires the next buffer set for this output. True when there is something to draw.
    virtual bool updateTexture(qintptr userId) = 0;
    // Snapshot for this output; element 0 is the surface's own texture, the rest are
    // its subsurfaces. By value, so the caller's nodes can reference them for the frame.
    virtual SubSurfaceTextures textures(qintptr userId) const = 0;

    virtual unsigned int currentFrameNumber(qintptr userId) const = 0;
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    virtual bool numBuffersReadyForCompositor(qintptr userId) = 0;
#endif
    // end of methods called from the rendering (scene graph) thread

    /*
        Defines the shellapp::MirSurfaceInterface::focused() value, which is what shell sees.
        Set centrally by MirFocusController and used for window-management purposes by shell.
     */
    virtual void setFocused(bool focus) = 0;

    /*
        Defines the "focus" attribute of the underlying mir::scene::Surface, which is what
        the client application sees.
        Set by MirSurfaceItems (aka views) and used to inform the client application about the
        actual focus, pretty much a one-to-one mapping with QML's active focus concept, hence
        the name.
     */
    virtual void setViewActiveFocus(qintptr viewId, bool value) = 0;
    /*
        Whether any view of this surface currently has QML active focus
     */
    virtual bool activeFocus() const = 0;

    virtual void mousePressEvent(QMouseEvent *event) = 0;
    virtual void mouseMoveEvent(QMouseEvent *event) = 0;
    virtual void mouseReleaseEvent(QMouseEvent *event) = 0;
    virtual void hoverEnterEvent(QHoverEvent *event) = 0;
    virtual void hoverLeaveEvent(QHoverEvent *event) = 0;
    virtual void hoverMoveEvent(QHoverEvent *event) = 0;
    virtual void wheelEvent(QWheelEvent *event) = 0;

    virtual void keyPressEvent(QKeyEvent *event) = 0;
    virtual void keyReleaseEvent(QKeyEvent *event) = 0;

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    virtual void touchEvent(Qt::KeyboardModifiers qmods,
            const QList<QEventPoint> &qtTouchPoints,
            Qt::TouchPointStates qtTouchPointStates,
            ulong qtTimestamp) = 0;
#else
    virtual void touchEvent(Qt::KeyboardModifiers qmods,
            const QList<QTouchEvent::TouchPoint> &qtTouchPoints,
            Qt::TouchPointStates qtTouchPointStates,
            ulong qtTimestamp) = 0;
#endif

    virtual QString appId() const = 0;

    virtual QCursor cursor() const = 0;

    virtual SessionInterface* session() = 0;

    virtual bool inputAreaContains(const QPoint &) const = 0;

    virtual void requestFocus() = 0;

    virtual QRectF windowExtents() = 0;

public Q_SLOTS:
    virtual void setShellChrome(Mir::ShellChrome shellChrome) = 0;

Q_SIGNALS:
    void cursorChanged(const QCursor &cursor);
    void raiseRequested();
    void framesPosted();
    void isBeingDisplayedChanged();
    void frameDropped();
};

} // namespace qtmir

#endif // QTMIR_MIRSURFACEINTERFACE_H
