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

#include "screensmodel.h"

#include "screenplatformwindow.h"
#include "qtcompositor.h"
#include "logging.h"
#include "platformscreen.h"
#include "mirqtconversion.h"
#include "orientationsensor.h"

// Mir
#include <mir/version.h>
#include <mir/graphics/display.h>
#include <mir/graphics/display_configuration.h>
#include <miroil/display_listener_wrapper.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
#include <mir/graphics/display_sink.h>
#include <mir/graphics/platform.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 31, 0)
#include <mir/graphics/rendering_providers.h>
#endif
#else
#include <mir/graphics/display_buffer.h>
#endif

// Qt
#include <QScreen>
#include <QThread>
#include <QGuiApplication> // for qApp
#include <qpa/qwindowsysteminterface.h>

// std
#include <memory>

namespace mg = mir::graphics;

#define DEBUG_MSG qCDebug(QTMIR_SCREENS).nospace() << "ScreensModel[" << this <<"]::" << __func__

ScreensModel::ScreensModel(QObject *parent)
    : QObject(parent)
    , m_compositing(false)
    , m_orientationSensor(std::make_shared<OrientationSensor>(this))
{
    DEBUG_MSG << "()";
}

// init only after MirServer has initialized - runs on MirServerThread!!!
void ScreensModel::init(
    const std::shared_ptr<mir::graphics::Display>& display,
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    const std::vector<std::shared_ptr<mir::graphics::GLRenderingProvider>> renderProviders,
    std::function<void(std::shared_ptr<mir::graphics::GLRenderingProvider>)> callback,
#endif
    const std::shared_ptr<QtCompositor>& compositor,
    std::shared_ptr<miroil::DisplayListenerWrapper> displayListener)
{
    m_display = display;
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    m_glProviders = renderProviders;
    m_renderProviderSetupCallback = callback;
#endif
    m_compositor = compositor;
    m_displayListener = displayListener;

    // Use a Blocking Queued Connection to enforce synchronization of Qt GUI thread with Mir thread(s)
    // on compositor shutdown. Compositor startup can be lazy.
    // Queued connections work because the thread affinity of this class is with the Qt GUI thread.
    auto qtCompositor = compositor.get();
    connect(qtCompositor, &QtCompositor::starting,
            this, &ScreensModel::onCompositorStarting, Qt::AutoConnection);
    connect(qtCompositor, &QtCompositor::stopping,
            this, &ScreensModel::onCompositorStopping, Qt::BlockingQueuedConnection);
}

// terminate before shutting down the Mir server, or else liable to deadlock with the blocking connection above
// Runs on MirServerThread!!!
void ScreensModel::terminate()
{
    m_compositor->disconnect();
}

void ScreensModel::onCompositorStarting()
{
    DEBUG_MSG << "()";
    updateInternal(); // must handle all hardware changes before starting the renderer

    m_compositing = true;
    // Mir also stops and starts the compositor when it turns every output
    // off (the system compositor services' TurnOff, with Mir on the display
    // hardware); the sensor then stays off, as repowerd's
    // DisplayPowerStateChange left it, until an output is on again.
    if (anyScreenOn()) {
        m_orientationSensor->start();
    }
    startRenderer();
}

void ScreensModel::onCompositorStopping()
{
    DEBUG_MSG << "()";
    m_compositing = false;
    m_orientationSensor->stop();
    haltRenderer(); // must stop all rendering before handling any hardware changes

    updateInternal();
}

void ScreensModel::update()
{
    // TODO: Allow model refreshes without creating new screens,
    // as this significantly improves the overall performance
    // during screen hotplug with the QML instantiator.
    // Previously the shell's "window" was just moved around.
    updateInternal();
}

void ScreensModel::updateInternal()
{
    DEBUG_MSG << "()";

    const bool wasCompositing = m_compositing;

    auto display = m_display.lock();
    if (!display)
        return;
    auto displayConfig = display->configuration();

    // Mir only tells us something changed, it is up to us to figure out what.
    QList<PlatformScreen*> newScreenList;
    QList<PlatformScreen*> oldScreenList = m_screenList;
    QHash<ScreenPlatformWindow*, PlatformScreen*> windowMoveList;
    m_screenList.clear();

    displayConfig->for_each_output(
        [this, &oldScreenList, &newScreenList, &windowMoveList](const mg::DisplayConfigurationOutput &output) {
            if (output.connected) {
                PlatformScreen *screen = findScreenWithId(oldScreenList, output.id);
                if (screen) { // we've already set up this display before

                    // Can we re-use the existing Screen?
                    if (canUpdateExistingScreen(screen, output)) {
                        qCDebug(QTMIR_SCREENS) << "Can reuse Screen with id" << output.id.as_value();
                        screen->setMirDisplayConfiguration(output);
                        oldScreenList.removeAll(screen);
                        m_screenList.append(screen);
                    } else {
                        // no, need to delete it and re-create with new config
                        DEBUG_MSG << "() - recreating screen for output=" << output.id.as_value();

                        auto newScreen = createScreen(output);
                        newScreenList.append(newScreen);

                        // if Window on this Screen, arrange to move it to the new Screen
                        for (ScreenPlatformWindow* window : screen->windows()) {
                            windowMoveList.insert(window, newScreen);
                        }
                        m_screenList.append(newScreen);
                        // Announce to mir
                        m_displayListener->add_display(qtmir::toMirRectangle(newScreen->geometry()));
                    }
                } else {
                    DEBUG_MSG << "() - new screen for output=" << output.id.as_value();
                    // new display, so create Screen for it
                    screen = createScreen(output);
                    newScreenList.append(screen);
                    m_screenList.append(screen);
                }

                if (!output.used) {
                    for (ScreenPlatformWindow* window : screen->windows()) {
                        if (window->window() && window->isExposed()) {
                            window->window()->hide();
                        }
                    }
                }
            } else {
                qCDebug(QTMIR_SCREENS) << "Output with ID" << output.id.as_value() << "is not used and connected.";
            }
        }
    );

    // Always stop the renderer if screen changes happened
    if (wasCompositing && (newScreenList.count() > 0 || oldScreenList.count() > 0)) {
        m_compositing = false;
        haltRenderer();
    }

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
    // The sinks from before may be gone: Mir makes them again for every
    // configuration that is not "compatible" with the last, and makes none
    // for an output that is off. A screen that is matched below gets its
    // sink back; one that is not must not keep a pointer to freed memory.
    // Only while rendering is stopped, as Mir changes its sinks only then
    // (a refresh in between, for a hotplug, finds them as they were, and the
    // render thread may be using them).
    if (!wasCompositing) {
        for (auto screen : m_screenList)
            screen->forgetMirDisplaySink();
    }

    // Match up the new Mir DisplaySinks with each Screen
    // Do this first so that the sinks are valid before we announce to Qt.
    display->for_each_display_sync_group([&](mg::DisplaySyncGroup &group) {
        group.for_each_display_sink([&](mg::DisplaySink &sink) {
            // only way to match Screen to a DisplaySink is by matching the geometry
            QRect dbGeom(sink.view_area().top_left.x.as_int(),
                         sink.view_area().top_left.y.as_int(),
                         sink.view_area().size.width.as_int(),
                         sink.view_area().size.height.as_int());

            for (auto screen : m_screenList) {
                if (dbGeom == screen->geometry()) {
                    // Find suitable glProvider
                    std::pair<mg::probe::Result, std::shared_ptr<mg::GLRenderingProvider>> best_provider = std::make_pair(mg::probe::unsupported, nullptr);

                    qCDebug(QTMIR_SCREENS) << "() - render providers=" << m_glProviders.size();
                    for (auto const& provider : m_glProviders)
                    {
                        auto suitability = provider->suitability_for_display(sink);
                        if (suitability > best_provider.first)
                        {
                            best_provider = std::make_pair(suitability, provider);
                        }
                    }

                    if (best_provider.first == mg::probe::unsupported)
                    {
                        BOOST_THROW_EXCEPTION((std::logic_error{"No rendering platform claims to support this output"}));
                    }

                    auto const chosen_provider = best_provider.second;
                    m_renderProviderSetupCallback(chosen_provider);
                    screen->setMirDisplaySink(*chosen_provider, &sink, &group);
                    break;
                }
            }
        });
    });
#else
    // Match up the new Mir DisplayBuffers with each Screen
    // Do this first so that the buffers are valid before we announce to Qt.
    display->for_each_display_sync_group([&](mg::DisplaySyncGroup &group) {
        group.for_each_display_buffer([&](mg::DisplayBuffer &buffer) {
            // only way to match Screen to a DisplayBuffer is by matching the geometry
            QRect dbGeom(buffer.view_area().top_left.x.as_int(),
                         buffer.view_area().top_left.y.as_int(),
                         buffer.view_area().size.width.as_int(),
                         buffer.view_area().size.height.as_int());

            for (auto screen : m_screenList) {
                if (dbGeom == screen->geometry()) {
                    screen->setMirDisplayBuffer(&buffer, &group);
                    break;
                }
            }
        });
    });
#endif

    // Announce new Screens to Qt
    for (auto screen : newScreenList) {
        Q_EMIT screenAdded(screen);
    }

    // Move Windows from about-to-be-deleted Screens to new Screen
    auto i = windowMoveList.constBegin();
    while (i != windowMoveList.constEnd()) {
        DEBUG_MSG << "() - moving platform window " << (void*) i.key() <<  " from " << static_cast<PlatformScreen*>(i.key()->screen()) << " to " << i.value();
        i.key()->setScreen(i.value());
        i++;
    }

    // Delete any old & unused Screens
    for (auto screen : oldScreenList) {
        DEBUG_MSG << "() - removed Screen with id " << screen->displayId().output_id.as_value()
                               << " and geometry " << screen->geometry();

        for (ScreenPlatformWindow* window : screen->windows()) {
            if (window->window() && window->isExposed()) {
                window->window()->hide();
            }
        }

        bool ok = QMetaObject::invokeMethod(qApp, "screenAboutToBeRemoved", Qt::DirectConnection, Q_ARG(QScreen*, screen->screen()));
        if (!ok) {
            DEBUG_MSG << "() - Failed to invoke QGuiApplication::onScreenAboutToBeRemoved(QScreen*) slot.";
        }

        screen->destroyWindows();
        m_displayListener->remove_display(qtmir::toMirRectangle(screen->geometry()));
        Q_EMIT screenRemoved(screen); // should delete the backing Screen
    }

    qCDebug(QTMIR_SCREENS) << "=======================================";
    for (auto screen : m_screenList) {
        qCDebug(QTMIR_SCREENS) << screen << "- id:" << screen->displayId().output_id.as_value()
                               << "geometry:" << screen->geometry()
                               << "window:" << (void*) screen->primaryWindow()
                               << "type:" << screen->name()
                               << "scale:" << screen->scale();
    }
    qCDebug(QTMIR_SCREENS) << "=======================================";

    // Restart rendering
    if (wasCompositing && !m_compositing && m_screenList.count() > 0) {
        m_compositing = true;
        startRenderer();
    }
}

bool ScreensModel::canUpdateExistingScreen(const PlatformScreen *screen, const mg::DisplayConfigurationOutput &output)
{
    // Compare the properties of the existing Screen with its new configuration. Properties
    // like geometry, refresh rate and dpi can be updated on existing screens. Other property
    // changes cannot be applied to existing screen, so will need to delete existing Screen and
    // create new Screen with new properties.
    bool canUpdateExisting = true;

    if (!qFuzzyCompare(screen->scale(), output.scale)) {
        canUpdateExisting = false;
    }

    return canUpdateExisting;
}

bool ScreensModel::anyScreenOn() const
{
    for (const auto screen : m_screenList) {
        if (screen->used() && screen->powerMode() == mir_power_mode_on) {
            return true;
        }
    }
    return false;
}

/*
 * ScreensModel::startRenderer()
 * (Re)Start Qt's render thread by setting all windows with a corresponding screen to exposed.
 * It is asynchronous, it returns before the render thread(s) have started.
 */
void ScreensModel::startRenderer()
{
    for (const auto screen : m_screenList) {
        // Only set windows exposed on displays which are used and turned on, as the GL context Mir provided
        // is invalid in that situation
        if (screen->used() && screen->powerMode() == mir_power_mode_on) {
            for (ScreenPlatformWindow* window : screen->windows()) {
                window->setExposed(true);
            }
        }
    }
}

/*
 * ScreensModel::haltRenderer()
 * Stop Qt's render thread(s) by setting all windows with a corresponding screen to not exposed.
 * It is blocking, it returns after the render thread(s) have all stopped.
 */
void ScreensModel::haltRenderer()
{
    for (const auto screen : m_screenList) {

        for (ScreenPlatformWindow* window : screen->windows()) {
            window->setExposed(false);
        }
    }
}

PlatformScreen* ScreensModel::createScreen(const mg::DisplayConfigurationOutput &output) const
{
    return new PlatformScreen(output, m_orientationSensor);
}

PlatformScreen* ScreensModel::findScreenWithId(const QList<PlatformScreen *> &list, const mg::DisplayConfigurationOutputId id)
{
    for (auto screen : list) {
        if (screen->displayId().output_id == id) {
            return screen;
        }
    }
    return nullptr;
}
