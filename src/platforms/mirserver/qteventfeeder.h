/*
 * Copyright (C) 2013-2017 Canonical Ltd.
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

#ifndef MIR_QT_EVENT_FEEDER_H
#define MIR_QT_EVENT_FEEDER_H

#include "mirtoolkitevent.h"

#include <QObject>
#include <QPointer>
#include <QWindow>
#include <qpa/qwindowsysteminterface.h>

#include <memory>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
class QPointingDevice;
#else
class QTouchDevice;
#endif

/*
  Fills Qt's event loop with input events from Mir
 */
class QtEventFeeder : public QObject
{
public:
    // Interface between QtEventFeeder and the actual QWindowSystemInterface functions
    // and other related Qt methods and objects to enable replacing them with mocks in
    // pure unit tests.
    class QtWindowSystemInterface {
        public:
        virtual ~QtWindowSystemInterface() {}
        virtual QWindow* getWindowForPoint(const QPoint &point) = 0;
        virtual QWindow* focusedWindow() = 0;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        virtual void registerTouchDevice(const QPointingDevice *device) = 0;
#else
        virtual void registerTouchDevice(QTouchDevice *device) = 0;
#endif
        virtual void handleExtendedKeyEvent(QWindow *window, ulong timestamp, QEvent::Type type, int key,
                Qt::KeyboardModifiers modifiers,
                quint32 nativeScanCode, quint32 nativeVirtualKey,
                quint32 nativeModifiers,
                const QString& text = QString(), bool autorep = false,
                ushort count = 1) = 0;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        virtual void handleTouchEvent(QWindow *window, ulong timestamp, const QPointingDevice *device,
                const QList<struct QWindowSystemInterface::TouchPoint> &points,
                Qt::KeyboardModifiers mods = Qt::NoModifier) = 0;
#else
        virtual void handleTouchEvent(QWindow *window, ulong timestamp, QTouchDevice *device,
                const QList<struct QWindowSystemInterface::TouchPoint> &points,
                Qt::KeyboardModifiers mods = Qt::NoModifier) = 0;
#endif
    };

    QtEventFeeder();
    QtEventFeeder(QtWindowSystemInterface *windowSystem);
    virtual ~QtEventFeeder();

    void dispatchKey(MirKeyboardEvent const* event);
    void dispatchTouch(MirTouchEvent const* event);
    void dispatchPointer(MirPointerEvent const* event);

    bool dispatch(MirEvent const& event); // FIXME used only in tests

    bool event(QEvent *event) Q_DECL_OVERRIDE;

private:
    void validateTouches(QWindow *window, ulong timestamp, QList<QWindowSystemInterface::TouchPoint> &touchPoints);
    bool validateTouch(QWindowSystemInterface::TouchPoint &touchPoint);
    void sendActiveTouchRelease(QWindow *window, ulong timestamp, int id);

    QString touchesToString(const QList<struct QWindowSystemInterface::TouchPoint> &points);

    /// A pen (a tablet tool): its tip as a touch of the pen's touch device,
    /// hovering as mouse moves, and leaving as a move off the window
    void dispatchTabletTool(MirPointerEvent const* event, ulong timestamp,
                            QPointF const& absolute, Qt::KeyboardModifiers modifiers);
    bool mPenTouching{false};
    bool mPenInProximity{false};
    QPointer<QWindow> mPenWindow;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointingDevice *mPenDevice{nullptr};
#else
    QTouchDevice *mPenDevice{nullptr};
#endif

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPointingDevice *mTouchDevice;
#else
    QTouchDevice *mTouchDevice;
#endif
    QtWindowSystemInterface *mQtWindowSystem;

    // Maps the id of an active touch to its last known state
    QHash<int, QWindowSystemInterface::TouchPoint> mActiveTouches;
    Qt::MouseButtons m_buttons;
};

#endif // MIR_QT_EVENT_FEEDER_H
