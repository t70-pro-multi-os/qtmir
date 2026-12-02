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

#include "screenplatformwindow.h"
#include "clientbufferpassthrough.h"
#include "platformscreen.h"

// Mir
#include <mir/geometry/size.h>

// Qt
#include <qpa/qwindowsysteminterface.h>
#include <qpa/qplatformscreen.h>
#include <QQuickWindow>
#include <QtQuick/private/qsgrenderloop_p.h>
#include <QDebug>

#include "logging.h"

#define DEBUG_MSG qCDebug(QTMIR_SCREENS).nospace() << "ScreenPlatformWindow[" << (void*)this <<"]::" << __func__

static WId newWId()
{
    static WId id = 0;

    if (id == std::numeric_limits<WId>::max())
        qWarning("MirServer QPA: Out of window IDs");

    return ++id;
}

ScreenPlatformWindow::ScreenPlatformWindow(QWindow *window, bool exposed)
    : QObject(nullptr)
    , QPlatformWindow(window)
    , m_exposed(exposed)
    , m_primary(false)
    , m_active(false)
    , m_winId(newWId())
{
    const auto platformScreen = static_cast<PlatformScreen *>(screen());
    QRect screenGeometry(platformScreen->availableGeometry());

    // Note: screen() is set to the primaryScreen(), if not specified explicitly.
    DEBUG_MSG << "(window=" << window
              << ") - windowId=" << uint(m_winId)
              << ", on screen=" << platformScreen
              << ", outputId=" << platformScreen->displayId().output_id.as_value()
              << ", geometry=" << screenGeometry;

    platformScreen->addWindow(this);

    m_primary = platformScreen->primaryWindow() == this;
    m_active = platformScreen->isActive();
    connect(platformScreen, &PlatformScreen::primaryWindowChanged, this, [this](ScreenPlatformWindow* primaryWindow) {
        setPrimary(primaryWindow == this);
    });

    window->setSurfaceType(QSurface::OpenGLSurface);
    window->setWindowState(Qt::WindowFullScreen);

    // Nick - changing screen will create a new platform surface for the window, and require re-exposure.
    connect(window, &QWindow::screenChanged, this, &ScreenPlatformWindow::updateExpose);
    connect(platformScreen, &PlatformScreen::activeChanged, this, &ScreenPlatformWindow::setActive);
}

ScreenPlatformWindow::~ScreenPlatformWindow()
{
    DEBUG_MSG << "()";
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
    qtmir::ClientBufferPassthrough::instance().forget(window());
#endif
    disconnect(static_cast<PlatformScreen *>(screen()), &PlatformScreen::primaryWindowChanged, this, 0);
    if (screen())
        static_cast<PlatformScreen *>(screen())->removeWindow(this);

    disconnect(window(), &QWindow::screenChanged, this, &ScreenPlatformWindow::updateExpose);
}

void ScreenPlatformWindow::setVisible(bool visible)
{
    DEBUG_MSG << "(visible=" << visible << ")";
    QPlatformWindow::setVisible(visible);
}

void ScreenPlatformWindow::setGeometry(const QRect &rect)
{
    DEBUG_MSG << "(rect=" << rect << ")";
    QWindowSystemInterface::handleGeometryChange(window(), rect);
    QPlatformWindow::setGeometry(rect);
}

void ScreenPlatformWindow::requestActivateWindow()
{
    if (isActive()) {
        QPlatformWindow::requestActivateWindow();
    }
}

bool ScreenPlatformWindow::isExposed() const
{
    return m_exposed && m_primary;
}

bool ScreenPlatformWindow::isActive() const
{
    return m_primary && m_active;
}

void ScreenPlatformWindow::setExposed(const bool exposed)
{
    if (m_exposed == exposed)
        return;

    m_exposed = exposed;
    updateExpose();
}

void ScreenPlatformWindow::setPrimary(const bool primary)
{
    if (m_primary == primary)
        return;

    m_primary = primary;
    updateExpose();
}

void ScreenPlatformWindow::updateExpose()
{
    if (!window())
        return;
    DEBUG_MSG << "(exposed=" << (m_exposed ? "true" : "false")
              << ", primary=" << (m_primary ? "true" : "false") << ")";

    // If backing a QQuickWindow, need to stop/start its renderer immediately
    auto quickWindow = static_cast<QQuickWindow *>(window());
    if (!quickWindow)
        return;

    auto const platformScreen = static_cast<PlatformScreen *>(screen());
    const bool keepGraphics = platformScreen && platformScreen->keepsGraphicsWhenHidden();

    auto renderer = QSGRenderLoop::instance();
    if (isExposed()) {
        renderer->show(quickWindow);
        if (keepGraphics && m_shownBefore) {
            // Delivered now. An expose event left in the queue carries
            // "exposed" from the moment it was made: when the display goes
            // off again before the GUI thread reaches it (requests to turn
            // the display on and off can come in a burst), Qt would start
            // rendering to an output Mir has just switched off.
            //
            // Not the first time: the queued event then waits until the
            // shell has loaded, and so does the first frame. Rendering at
            // once would start before logind has made the session active,
            // and every frame until then fails to set the mode ("Failed to
            // set CRTC: Permission denied", for about a second under QEMU).
            QWindowSystemInterface::handleExposeEvent<QWindowSystemInterface::SynchronousDelivery>(
                window(), QRegion(geometry()));
        } else {
            QWindowSystemInterface::handleExposeEvent(window(), geometry()); // else it won't redraw
        }
        m_shownBefore = true;
        requestActivateWindow();
    } else if (keepGraphics) {
        // Mir drives the display hardware: the context stays valid while the
        // output is off (PlatformScreen::setMirDisplaySink), so the scene
        // graph and the context stay too and the first frame after the
        // display is on again is an ordinary one.
        renderer->hide(quickWindow); // stops rendering now
        // Qt's own "exposed" follows, so that nothing shows the window again
        // behind our back.
        QWindowSystemInterface::handleExposeEvent<QWindowSystemInterface::SynchronousDelivery>(
            window(), QRegion());
    } else {
        // set to non-persistent so we re-create when exposed. // NICK - why?
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        quickWindow->setPersistentGraphics(false);
#else
        quickWindow->setPersistentOpenGLContext(false);
#endif
        quickWindow->setPersistentSceneGraph(false);
        renderer->hide(quickWindow); // ExposeEvent will arrive too late, need to stop compositor immediately
    }
}

void ScreenPlatformWindow::releaseGraphics()
{
    auto quickWindow = qobject_cast<QQuickWindow *>(window());
    if (!quickWindow)
        return;
    DEBUG_MSG << "()";

    // Rendering is stopped when this is called (the window is hidden); with
    // the two "persistent" settings off, releaseResources() has the render
    // thread drop the nodes, the textures and the context, and waits for it.
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    quickWindow->setPersistentGraphics(false);
#else
    quickWindow->setPersistentOpenGLContext(false);
#endif
    quickWindow->setPersistentSceneGraph(false);
    quickWindow->releaseResources();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    quickWindow->setPersistentGraphics(true);
#else
    quickWindow->setPersistentOpenGLContext(true);
#endif
    quickWindow->setPersistentSceneGraph(true);
}

void ScreenPlatformWindow::setActive(bool active)
{
    if (m_active == active)
        return;

    m_active = active;
    updateExpose();
}

void ScreenPlatformWindow::setScreen(QPlatformScreen *newScreen)
{
    auto platformScreen = static_cast<PlatformScreen *>(newScreen);

    // Dis-associate the old screen
    if (screen()) {
        // The other screen has an output surface, and a GL context, of its
        // own: what the window kept in this one's is released first.
        if (static_cast<PlatformScreen *>(screen())->keepsGraphicsWhenHidden() && !isExposed())
            releaseGraphics();
        disconnect(static_cast<PlatformScreen *>(screen()), &PlatformScreen::primaryWindowChanged, this, 0);
        disconnect(static_cast<PlatformScreen *>(screen()), &PlatformScreen::activeChanged, this, 0);
        static_cast<PlatformScreen *>(screen())->removeWindow(this);
    }

    if (!platformScreen) {
        return;
    }

    DEBUG_MSG << "(screen=" << platformScreen
              << ", outputId=" << platformScreen->displayId().output_id.as_value() << ")";

    // Associate new screen and announce to Qt
    platformScreen->addWindow(this);
    setPrimary(platformScreen->primaryWindow() == this);

    connect(platformScreen, &PlatformScreen::primaryWindowChanged, this, [this](ScreenPlatformWindow* primaryWindow) {
        setPrimary(primaryWindow == this);
    });
    connect(platformScreen, &PlatformScreen::activeChanged, this, &ScreenPlatformWindow::setActive);

    QWindowSystemInterface::handleWindowScreenChanged(window(), platformScreen->screen());
}

void ScreenPlatformWindow::swapBuffers()
{
    auto scrn = static_cast<PlatformScreen *>(screen());
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
    if (scrn) {
        auto &passthrough = qtmir::ClientBufferPassthrough::instance();
        // What the holes of later frames may ask of the sink
        int const canPlace = scrn->passBelowCanPlace();
        if (canPlace != m_passBelowCanPlace) {
            m_passBelowCanPlace = canPlace;
            passthrough.setCanPlace(window(), canPlace);
        }
        // The buffers this frame's holes are for, shown by the sink below it.
        // Nested with Mir's switch on, the host hears every frame, as before;
        // otherwise only frames with holes, and the first one without.
        std::vector<mir::graphics::ClientBufferPassthroughSink::Element> elements;
        std::vector<qtmir::ClientBufferPassthrough::Placement> placements;
        if (passthrough.take(window(), &elements, &placements) || qtmir::ClientBufferPassthrough::enabled())
            scrn->passBelow(elements, placements);
    }
#endif
    if (scrn) scrn->swapBuffers();
}

void ScreenPlatformWindow::makeCurrent()
{
    auto scrn = static_cast<PlatformScreen *>(screen());
    if (scrn) scrn->makeCurrent();
}

void ScreenPlatformWindow::doneCurrent()
{
    auto scrn = static_cast<PlatformScreen *>(screen());
    if (scrn) scrn->doneCurrent();
}
