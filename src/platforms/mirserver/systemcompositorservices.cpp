/*
 * Copyright (C) 2026 lexia lim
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

#include "systemcompositorservices.h"
#include "systemcompositordbus.h"
#include "systemcompositorinput.h"
#include "logging.h"

// Mir (mirserver-internal: the server's input, display configuration and
// observer interfaces, which lomiri-system-compositor uses the same way)
#include <mir/graphics/display.h>
#include <mir/graphics/display_configuration.h>
#include <mir/graphics/display_configuration_observer.h>
#include <mir/graphics/platform.h>
#include <mir/input/composite_event_filter.h>
#include <mir/input/event_filter.h>
#include <mir/input/input_device_hub.h>
#include <mir/observer_registrar.h>
#include <mir/server.h>
#include <mir/server_status_listener.h>
#include <mir/shell/display_configuration_controller.h>
#include <mir_toolkit/events/event.h>
#include <mir_toolkit/events/input/input_event.h>
#include <mir_toolkit/events/input/keyboard_event.h>

// Qt
#include <QByteArray>
#include <QMetaObject>
#include <QThread>

#include <linux/input.h>

#include <chrono>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>

namespace mg = mir::graphics;
namespace mi = mir::input;

namespace
{
enum class Mode { automatic, on, off };

Mode requestedMode()
{
    const QByteArray value = qgetenv("QTMIR_SYSTEM_COMPOSITOR_SERVICES").trimmed().toLower();
    if (value.isEmpty() || value == "auto")
        return Mode::automatic;
    if (value == "1" || value == "on" || value == "true" || value == "yes")
        return Mode::on;
    if (value == "0" || value == "off" || value == "false" || value == "no")
        return Mode::off;
    qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "QTMIR_SYSTEM_COMPOSITOR_SERVICES=" << value << "unknown, using auto";
    return Mode::automatic;
}

// A display platform that drives a DRM device (gbm-kms, atomic-kms) or an
// EGLStream one, as opposed to a nested one (wayland, x11) or virtual.
bool drivesDisplayHardware(std::vector<std::shared_ptr<mg::DisplayPlatform>> const &platforms)
{
    for (auto const &platform : platforms) {
        try {
            if (platform->acquire_provider<mg::GBMDisplayProvider>() ||
                platform->acquire_provider<mg::EGLStreamDisplayProvider>()) {
                return true;
            }
        } catch (std::exception const &e) {
            qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "Display platform query failed:" << e.what();
        }
    }
    return false;
}

bool isExternal(mg::DisplayConfigurationOutputType type)
{
    using T = mg::DisplayConfigurationOutputType;
    return type == T::vga || type == T::dvii || type == T::dvid || type == T::dvia ||
           type == T::composite || type == T::svideo || type == T::component ||
           type == T::ninepindin || type == T::displayport || type == T::hdmia ||
           type == T::hdmib || type == T::tv;
}

bool matches(qtmir::SystemCompositorOutputFilter filter, mg::DisplayConfigurationOutputType type)
{
    switch (filter) {
    case qtmir::SystemCompositorOutputFilter::internal: return !isExternal(type);
    case qtmir::SystemCompositorOutputFilter::external: return isExternal(type);
    case qtmir::SystemCompositorOutputFilter::all: break;
    }
    return true;
}

qtmir::SystemCompositorActiveOutputs countActiveOutputs(mg::DisplayConfiguration const &configuration)
{
    qtmir::SystemCompositorActiveOutputs outputs;
    configuration.for_each_output([&outputs](mg::DisplayConfigurationOutput const &output) {
        if (output.connected && output.used && output.power_mode == mir_power_mode_on) {
            if (isExternal(output.type))
                ++outputs.external;
            else
                ++outputs.internal;
        }
    });
    return outputs;
}

// Display configurations as Mir applies them, for ActiveOutputs and the
// TurnOn/TurnOff replies.
class OutputsObserver : public mg::DisplayConfigurationObserver
{
public:
    OutputsObserver(std::function<void(mg::DisplayConfiguration const &)> applied,
                    std::function<void()> failed)
        : m_applied(std::move(applied)), m_failed(std::move(failed))
    {
    }

    void initial_configuration(std::shared_ptr<mg::DisplayConfiguration const> const &config) override
    {
        m_applied(*config);
    }

    void configuration_applied(std::shared_ptr<mg::DisplayConfiguration const> const &config) override
    {
        m_applied(*config);
    }

    void base_configuration_updated(std::shared_ptr<mg::DisplayConfiguration const> const &) override {}
    void session_configuration_applied(std::shared_ptr<mir::scene::Session> const &,
                                       std::shared_ptr<mg::DisplayConfiguration> const &) override {}
    void session_configuration_removed(std::shared_ptr<mir::scene::Session> const &) override {}
    void configuration_updated_for_session(std::shared_ptr<mir::scene::Session> const &,
                                           std::shared_ptr<mg::DisplayConfiguration const> const &) override {}

    void configuration_failed(std::shared_ptr<mg::DisplayConfiguration const> const &,
                              std::exception const &error) override
    {
        qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "Display configuration failed:" << error.what();
        m_failed();
    }

    void catastrophic_configuration_error(std::shared_ptr<mg::DisplayConfiguration const> const &,
                                          std::exception const &error) override
    {
        qCCritical(QTMIR_SYSTEM_COMPOSITOR) << "Display configuration failed, also the fallback:" << error.what();
        m_failed();
    }

private:
    const std::function<void(mg::DisplayConfiguration const &)> m_applied;
    const std::function<void()> m_failed;
};

/*
 * Whether this Mir server has the display. Mir pauses (stops compositing and
 * reading input, gives up the display) when its console says the session is
 * no longer in the foreground, and resumes when it is again: with logind,
 * the Active property of the session Mir took control of, which follows the
 * display manager's switch to another session's VT and back. Mir's own
 * listener does nothing, and nothing else in qtmir, miral or miroil sets one.
 */
class DisplayOwnershipListener : public mir::ServerStatusListener
{
public:
    explicit DisplayOwnershipListener(std::function<void(bool)> drivesDisplay)
        : m_drivesDisplay(std::move(drivesDisplay))
    {
    }

    void paused() override { m_drivesDisplay(false); }
    void resumed() override { m_drivesDisplay(true); }
    void started() override {}
    void ready_for_user_input() override {}
    void stop_receiving_input() override {}

private:
    const std::function<void(bool)> m_drivesDisplay;
};

/*
 * lomiri-system-compositor's ScreenEventHandler: KEY_POWER down and up as
 * Press and Release; any other key down, and pointer events, as activity
 * that changes the power state (turns the screen on); other key events and
 * touches as activity that only extends it; volume keys as no activity (so
 * media keys do not keep the screen on). Each kind of activity at most once
 * per 500 ms. Lets every event through.
 */
class ScreenEventFilter : public mi::EventFilter
{
public:
    enum ActivityType { changingPowerState = 0, extendingPowerState = 1 };

    ScreenEventFilter(std::function<void(bool)> powerButton, std::function<void(int)> activity)
        : m_powerButton(std::move(powerButton)), m_activity(std::move(activity))
    {
    }

    bool handle(MirEvent const &event) override
    {
        if (mir_event_get_type(&event) != mir_event_type_input)
            return false;

        auto const inputEvent = mir_event_get_input_event(&event);
        switch (mir_input_event_get_type(inputEvent)) {
        case mir_input_event_type_key: {
            auto const keyEvent = mir_input_event_get_keyboard_event(inputEvent);
            auto const scanCode = mir_keyboard_event_scan_code(keyEvent);
            auto const action = mir_keyboard_event_action(keyEvent);
            if (scanCode == KEY_POWER) {
                if (action == mir_keyboard_action_down)
                    m_powerButton(true);
                else if (action == mir_keyboard_action_up)
                    m_powerButton(false);
            } else if (scanCode == KEY_VOLUMEDOWN || scanCode == KEY_VOLUMEUP) {
                // do not keep the display on when interacting with a media player
            } else if (action == mir_keyboard_action_down) {
                notify(changingPowerState);
            } else {
                notify(extendingPowerState);
            }
            break;
        }
        case mir_input_event_type_touch:
            notify(extendingPowerState);
            break;
        case mir_input_event_type_pointer:
            notify(changingPowerState);
            break;
        default:
            break;
        }

        return false;
    }

private:
    void notify(ActivityType type)
    {
        auto const now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock{m_mutex};
            auto &last = m_last[type];
            if (last && now < *last + eventPeriod)
                return;
            last = now;
        }
        m_activity(type);
    }

    static constexpr std::chrono::milliseconds eventPeriod{500};

    const std::function<void(bool)> m_powerButton;
    const std::function<void(int)> m_activity;
    std::mutex m_mutex;
    std::optional<std::chrono::steady_clock::time_point> m_last[2];
};
} // namespace

struct qtmir::SystemCompositorServices::Self : SystemCompositorDisplayControl
{
    void init(mir::Server &server);
    void stop();

    // SystemCompositorDisplayControl, on the D-Bus thread
    void turnOn(SystemCompositorOutputFilter filter) override { setPowerMode(mir_power_mode_on, filter); }
    void turnOff(SystemCompositorOutputFilter filter) override { setPowerMode(mir_power_mode_off, filter); }

    void setPowerMode(MirPowerMode mode, SystemCompositorOutputFilter filter);

    // Queues call(service) on the D-Bus thread, unless the services are
    // stopping. The service object stays until its thread has finished.
    template<typename F>
    void post(F call)
    {
        std::lock_guard<std::mutex> lock{dbusMutex};
        if (auto const service = dbus)
            QMetaObject::invokeMethod(service, [service, call] { call(service); }, Qt::QueuedConnection);
    }

    std::shared_ptr<mir::shell::DisplayConfigurationController> controller;
    std::shared_ptr<SystemCompositorInput> input;
    std::shared_ptr<OutputsObserver> outputsObserver;
    std::shared_ptr<ScreenEventFilter> eventFilter;

    std::mutex dbusMutex;
    SystemCompositorDBus *dbus{nullptr};
    QThread *thread{nullptr};
};

void qtmir::SystemCompositorServices::Self::init(mir::Server &server)
{
    const Mode mode = requestedMode();
    if (mode == Mode::off) {
        qCInfo(QTMIR_SYSTEM_COMPOSITOR) << "System compositor services off (QTMIR_SYSTEM_COMPOSITOR_SERVICES)";
        return;
    }
    if (mode == Mode::automatic && !drivesDisplayHardware(server.the_display_platforms())) {
        qCInfo(QTMIR_SYSTEM_COMPOSITOR) << "Mir does not drive the display hardware (nested):"
                                           " the system compositor provides its services";
        return;
    }

    auto const display = server.the_display();
    controller = server.the_display_configuration_controller();

    input = std::make_shared<SystemCompositorInput>();
    server.the_input_device_hub()->add_observer(input);

    outputsObserver = std::make_shared<OutputsObserver>(
        [this](mg::DisplayConfiguration const &configuration) {
            auto const outputs = countActiveOutputs(configuration);
            post([outputs](SystemCompositorDBus *service) { service->outputsApplied(outputs); });
        },
        [this] {
            post([](SystemCompositorDBus *service) { service->configurationFailed(); });
        });
    server.the_display_configuration_observer_registrar()->register_interest(outputsObserver);

    eventFilter = std::make_shared<ScreenEventFilter>(
        [this](bool pressed) {
            post([pressed](SystemCompositorDBus *service) { service->powerButton(pressed); });
        },
        [this](int type) {
            post([type](SystemCompositorDBus *service) { service->userActivity(type); });
        });
    // In front of the shell, which Mir prepended when it made it: qtmir's
    // window management policy takes every touch and pointer event
    // (WindowManagementPolicy::handle_touch_event returns true), so a filter
    // behind it sees key events only, and touching the screen was no user
    // activity (repowerd turned the screen off while it was in use). The
    // filter lets every event through.
    server.the_composite_event_filter()->prepend(eventFilter);

    thread = new QThread;
    thread->setObjectName(QStringLiteral("QtMirSysComp"));
    auto const service = new SystemCompositorDBus(*this, *input, countActiveOutputs(*display->configuration()));
    service->moveToThread(thread);
    QObject::connect(thread, &QThread::started, service, &SystemCompositorDBus::start);
    QObject::connect(thread, &QThread::finished, service, &QObject::deleteLater);
    {
        std::lock_guard<std::mutex> lock{dbusMutex};
        dbus = service;
    }
    thread->start();

    qCInfo(QTMIR_SYSTEM_COMPOSITOR) << "Mir drives the display hardware: providing the system compositor services";
}

void qtmir::SystemCompositorServices::Self::stop()
{
    SystemCompositorDBus *service;
    {
        std::lock_guard<std::mutex> lock{dbusMutex};
        service = dbus;
        dbus = nullptr;
    }
    if (!thread)
        return;

    if (service && thread->isRunning())
        QMetaObject::invokeMethod(service, [service] { service->stop(); }, Qt::BlockingQueuedConnection);
    thread->quit();
    thread->wait();
    delete thread;
    thread = nullptr;
}

void qtmir::SystemCompositorServices::Self::setPowerMode(MirPowerMode mode, SystemCompositorOutputFilter filter)
{
    try {
        // As Mir's own DisplayConfigurationController::set_power_mode, on the
        // base configuration: the mode, scale and the rest stay as they are,
        // so turning on restores the mode the output had.
        auto const configuration = controller->base_configuration();
        configuration->for_each_output([mode, filter](mg::UserDisplayConfigurationOutput &output) {
            if (output.connected && output.used && matches(filter, output.type))
                output.power_mode = mode;
        });
        controller->set_base_configuration(configuration);
    } catch (std::exception const &e) {
        qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "Could not set the outputs' power mode:" << e.what();
        post([](SystemCompositorDBus *service) { service->configurationFailed(); });
    }
}

qtmir::SystemCompositorServices::SystemCompositorServices()
    : self{std::make_shared<Self>()}
{
}

qtmir::SystemCompositorServices::~SystemCompositorServices() = default;

void qtmir::SystemCompositorServices::operator()(mir::Server &server)
{
    server.add_init_callback([self = self, &server] { self->init(server); });
    server.add_stop_callback([self = self] { self->stop(); });

    // The names follow the display: released while Mir is paused, taken
    // again when it resumes (SystemCompositorDBus::setActive). Nothing is
    // posted when the services are not provided.
    server.override_the_server_status_listener([weak = std::weak_ptr<Self>(self)] {
        return std::make_shared<DisplayOwnershipListener>([weak](bool drivesDisplay) {
            if (auto const services = weak.lock()) {
                services->post([drivesDisplay](SystemCompositorDBus *service) {
                    service->setActive(drivesDisplay);
                });
            }
        });
    });
}
