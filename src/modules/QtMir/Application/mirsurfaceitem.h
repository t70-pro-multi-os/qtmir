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

#ifndef MIRSURFACEITEM_H
#define MIRSURFACEITEM_H

#include "buffertransform.h"
#include "clientbufferpassthrough.h"
#include <QRect>
class QSGTexture;

#include <memory>
#include <optional>

// Qt
#include <QMutex>
#include <QQmlEngine>
#include <QRectF>
#include <QTimer>
#include <QTransform>
#include <QTouchEvent>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEventPoint>
#endif

// Lomiri Shell API
#include <lomiri/shell/application/MirSurfaceItemInterface.h>

#include "mirsurfaceinterface.h"
#include "session_interface.h"

namespace qtmir {

class MirSurfaceItem : public lomiri::shell::application::MirSurfaceItemInterface
{
    Q_OBJECT
    QML_ELEMENT

public:
    explicit MirSurfaceItem(QQuickItem *parent = 0);
    virtual ~MirSurfaceItem();

    ////////
    // MirSurfaceItemInterface

    Mir::Type type() const override;
    QString name() const override;
    bool live() const override;
    Mir::ShellChrome shellChrome() const override;

    Mir::State surfaceState() const override;

    Mir::OrientationAngle orientationAngle() const override;
    void setOrientationAngle(Mir::OrientationAngle angle) override;

    lomiri::shell::application::MirSurfaceInterface* surface() const override;
    void setSurface(lomiri::shell::application::MirSurfaceInterface*) override;

    bool consumesInput() const override;
    void setConsumesInput(bool value) override;

    int surfaceWidth() const override;
    void setSurfaceWidth(int value) override;

    int surfaceHeight() const override;
    void setSurfaceHeight(int value) override;

    FillMode fillMode() const override;
    void setFillMode(FillMode value) override;

    ////////
    // own API

    // to allow easy touch event injection from tests
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool processTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers modifiers,
            const QList<QEventPoint> &touchPoints,
            QEventPoint::States touchPointStates);
#else
    bool processTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers modifiers,
            const QList<QTouchEvent::TouchPoint> &touchPoints,
            Qt::TouchPointStates touchPointStates);
#endif

    // Where a buffer is drawn: targetRect in item coordinates, showing the
    // part subSourceRect of its texture (normalised, of the buffer as it is
    // stored) with the buffer's transform undone, so that the content is
    // upright in targetRect.
    struct TexturePlacement { QRectF targetRect; QRectF subSourceRect; BufferTransform transform{}; };
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
    using PassThroughPlacement = qtmir::ClientBufferPassthrough::Placement;
    // Whether the window's sink can show a client buffer itself
    // (clientbufferpassthrough.h) where the item draws it, and where that
    // is: as the item is in its window (itemToWindow: item coordinates to
    // window pixels; windowSize in pixels), and as the sink can show it
    // (sinkPlaces: its can_place()). shown: placement.subSourceRect without
    // the client's own source rectangle (wp_viewport), that is, the part of
    // the client's picture the item shows; a sink that shows whole buffers
    // only is not asked for anything else. No item is asked: the scene
    // graph calls this in each frame, on the render thread, with the place
    // the item has in that frame.
    static bool passThroughPlacement(const TexturePlacement &placement,
                                     const QRectF &shown,
                                     const QSize &bufferSize,
                                     const QTransform &itemToWindow,
                                     const QSize &windowSize,
                                     bool sinkPlaces,
                                     PassThroughPlacement *out);
    // Where a buffer drawn at placement (targetRect in item coordinates, showing
    // subSourceRect of its texture) is in the window, for a sink that shows the
    // buffer itself. itemToWindow maps item coordinates to window pixels. The
    // placement's buffer transform and the item's own turn in the window give
    // the sink's mirroring and rotation together. False
    // when the item is not upright or turned by quarter turns there (sheared,
    // or part way through a rotation), or shows nothing. With a windowSize
    // (pixels) the box is cut to the window, and the source with it; none
    // (empty): left as it is.
    static bool computePassThroughPlacement(const TexturePlacement &placement,
                                            const QSize &bufferSize,
                                            const QTransform &itemToWindow,
                                            const QSize &windowSize,
                                            PassThroughPlacement *out);
#endif
    // Maps one renderable extent (surface units, relative to the surface top-left)
    // into item coordinates and crops it to itemRect. False when nothing is visible,
    // in which case no node is created for it.
    static bool computeTexturePlacement(const QRectF &extent,
                                        const QRectF &primaryExtent,
                                        const QSize  &primaryTextureSize,
                                        const QRectF &itemRect,
                                        FillMode fillMode,
                                        TexturePlacement *out);


public Q_SLOTS:
    // Called by QQuickWindow from the rendering thread
    void invalidateSceneGraph();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;

    void touchEvent(QTouchEvent *event) override;

    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;

    void releaseResources() override;

private Q_SLOTS:
    void scheduleMirSurfaceSizeUpdate();
    void updateMirSurfaceSize();

    void updateMirSurfaceActiveFocus();
    void updateMirSurfaceExposure();

    void onActualSurfaceSizeChanged(QSize size);

    void onWindowChanged(QQuickWindow *window);

private:

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool hasTouchInsideInputRegion(const QList<QEventPoint> &touchPoints);
#else
    bool hasTouchInsideInputRegion(const QList<QTouchEvent::TouchPoint> &touchPoints);
#endif

    QString appId() const;
    void endCurrentTouchSequence(ulong timestamp);

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void validateAndDeliverTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers modifiers,
            const QList<QEventPoint> &touchPoints,
            QEventPoint::States touchPointStates);
#else
    void validateAndDeliverTouchEvent(int eventType,
            ulong timestamp,
            Qt::KeyboardModifiers modifiers,
            const QList<QTouchEvent::TouchPoint> &touchPoints,
            Qt::TouchPointStates touchPointStates);
#endif

    void setSurfaceLocked(lomiri::shell::application::MirSurfaceInterface *lomiriShellSurface);

    MirSurfaceInterface* m_surface;
    QQuickWindow* m_window;

    QMutex m_mutex;

    // Guards m_subSurfaceTextures. Deliberately NOT m_mutex: releaseResources() and
    // ~MirSurfaceItem run on the GUI thread and cannot take m_mutex (setSurfaceLocked
    // re-enters QML under it).
    QMutex m_textureMutex;

    QTimer m_updateMirSurfaceSizeTimer;

    class TouchEvent {
    public:
        TouchEvent &operator= (const QTouchEvent &qtEvent) {
            type = qtEvent.type();
            timestamp = qtEvent.timestamp();
            modifiers = qtEvent.modifiers();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            touchPoints = qtEvent.points();
            touchPointStates = qtEvent.touchPointStates();
#else
            touchPoints = qtEvent.touchPoints();
            touchPointStates = qtEvent.touchPointStates();
#endif
            return *this;
        }

        void updateTouchPointStatesAndType();

        int type;
        ulong timestamp;
        Qt::KeyboardModifiers modifiers;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QList<QEventPoint> touchPoints;
#else
        QList<QTouchEvent::TouchPoint> touchPoints;
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QEventPoint::States touchPointStates;
#else
        Qt::TouchPointStates touchPointStates;
#endif
    } *m_lastTouchEvent;

    std::optional<unsigned int> m_lastFrameNumberRendered;

    int m_surfaceWidth;
    int m_surfaceHeight;
    Mir::OrientationAngle *m_orientationAngle;

    bool m_consumesInput;

    FillMode m_fillMode;

    // The textures drawn by the last updatePaintNode(), entry 0 being the surface's
    // own. Held so they outlive the nodes pointing at them. Lifetime only: fully
    // clipped entries get no node, so this does not index-match the node tree.
    qtmir::MirSurfaceInterface::SubSurfaceTextures m_subSurfaceTextures;
};

} // namespace qtmir

#endif // MIRSURFACEITEM_H
