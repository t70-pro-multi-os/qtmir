/*
 * Copyright (C) 2015,2017 Canonical Ltd.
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

#include "qmirserver_p.h"
#include <miroil/display_configuration_storage.h>

// local
#include "logging.h"
#include "wrappedwindowmanagementpolicy.h"
#include "inputdeviceobserver.h"
#include "inputmethodauthorizer.h"
#include "qteventfeeder.h"
#include "qtmir/sessionauthorizer.h"
#include "miropenglcontext.h"
#include "mirglconfig.h"
#include "screenscontroller.h"
#include "namedcursor.h"
#include "qtcompositor.h"
#include "qtwindowmanager.h"
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 0, 0)
#include "promptsessionmanager.h"
#include "promptsessionlistener.h"
#endif

// prototyping for later incorporation in miral
#include <miroil/persist_display_config.h>
#include <miroil/set_compositor.h>
#include <miroil/display_listener_wrapper.h>

// miral
#include <miral/add_init_callback.h>
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 0, 0)
#include <miral/decorations.h>
#endif
#include <miral/application.h>
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 29, 0)
#include <miral/set_terminator.h>
#endif
#include <miral/wayland_extensions.h>
#include <miral/x11_support.h>

// Qt
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QMap>
#include <QOpenGLContext>

namespace
{
static int qtmirArgc{1};
static const char *qtmirArgv[]{"qtmir"};

class DefaultWindowManagementPolicy : public qtmir::WindowManagementPolicy
{
public:
    DefaultWindowManagementPolicy(const miral::WindowManagerTools &tools, std::shared_ptr<qtmir::WindowManagementPolicyPrivate> dd)
        : qtmir::WindowManagementPolicy(tools, dd)
    {}
};

struct DefaultDisplayConfigurationStorage : miroil::DisplayConfigurationStorage
{
    void save(const miroil::DisplayId&, const miroil::DisplayConfigurationOptions&) override {}

    bool load(const miroil::DisplayId&, miroil::DisplayConfigurationOptions&) const override { return false; }
};

std::shared_ptr<miroil::DisplayConfigurationStorage> buildDisplayConfigurationStorage()
{
    return std::make_shared<DefaultDisplayConfigurationStorage>();
}

std::shared_ptr<qtmir::WindowManagementPolicy> buildWindowManagementPolicy(const miral::WindowManagerTools &tools,
                                                                           std::shared_ptr<qtmir::WindowManagementPolicyPrivate> dd)
{
    return std::make_shared<DefaultWindowManagementPolicy>(tools, dd);
}

std::shared_ptr<qtmir::SessionAuthorizer> buildSessionAuthorizer()
{
    return std::make_shared<qtmir::SessionAuthorizer>();
}

} // namespace

void MirServerThread::run()
{
    auto start_callback = [this]
    {
        std::lock_guard<std::mutex> lock(mutex);
        mir_running = true;
        started_cv.notify_one();
    };

    server->run(start_callback);

    Q_EMIT stopped();
}

bool MirServerThread::waitForMirStartup()
{
    std::unique_lock<decltype(mutex)> lock(mutex);
    started_cv.wait_for(lock, std::chrono::seconds{60}, [&]{ return mir_running; });
    return mir_running;
}

QPlatformOpenGLContext *QMirServerPrivate::createPlatformOpenGLContext(QOpenGLContext *context) const
{
    QSurfaceFormat            format     = context->format();
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    mir::graphics::Display  * mirDisplay = m_mirServerHooks.the_mir_display().get();
#endif
    mir::graphics::GLConfig * gl_config  = m_openGLContext.the_open_gl_config().get();

    if (!gl_config)
        throw std::logic_error("No gl config available. Server not running?");

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 20, 0)
    return new MirOpenGLContext(*mirDisplay, *gl_config, format);
#else
    return new MirOpenGLContext(format, *gl_config);
#endif
}

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 0, 0)
std::shared_ptr<qtmir::PromptSessionManager> QMirServerPrivate::promptSessionManager() const
{
    return std::make_shared<qtmir::PromptSessionManager>(m_mirServerHooks.the_prompt_session_manager());
}
#endif

std::shared_ptr<qtmir::SessionAuthorizer> QMirServerPrivate::theApplicationAuthorizer() const
{
    auto wrapped = m_wrappedSessionAuthorizer.the_custom_application_authorizer();
    return wrapped ? wrapped->wrapper() : nullptr;
}

QMirServerPrivate::QMirServerPrivate()
    : m_displayConfigurationPolicy{[](auto) { return std::make_shared<qtmir::DisplayConfigurationPolicy>(); }}
    , m_windowManagementPolicy(buildWindowManagementPolicy)
    , m_displayConfigurationStorage(buildDisplayConfigurationStorage)
    , m_wrappedSessionAuthorizer(buildSessionAuthorizer)
    , m_openGLContext(new MirGLConfig())
    , runner(qtmirArgc, qtmirArgv)
{
}

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 0, 0)
qtmir::PromptSessionListener *QMirServerPrivate::promptSessionListener() const
{
    return dynamic_cast<qtmir::PromptSessionListener*>(m_mirServerHooks.the_prompt_session_listener());
}
#endif

inline void exportEnvVarToDbus(const std::string& key, const std::string& value)
{
    QDBusInterface dbusDaemon("org.freedesktop.DBus", "/org/freedesktop/DBus",
                              "org.freedesktop.DBus", QDBusConnection::sessionBus());
    QVariantMap pair;
    pair.insert(QString::fromStdString(key), QString::fromStdString(value));
    dbusDaemon.call("UpdateActivationEnvironment", pair);
}

inline void exportEnvVarToSystemd(const std::string& key, const std::string& value)
{
    QDBusInterface sdManager("org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                             "org.freedesktop.systemd1.Manager", QDBusConnection::sessionBus());
    const QString pair = QString::fromStdString(key) + QStringLiteral("=") + QString::fromStdString(value);
    sdManager.call("SetEnvironment", QStringList() << pair);
}

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 16, 0)
inline bool onlyTrustedInputMethod(miral::WaylandExtensions::EnableInfo const& info)
{
    return qtmir::isTrustedInputMethod(miral::pid_of(info.app()));
}

inline bool onlyTrustedKeyboardInputMethod(miral::WaylandExtensions::EnableInfo const& info)
{
    return qtmir::isTrustedKeyboardInputMethod(miral::pid_of(info.app()));
}

inline bool onlyTrustedVirtualKeyboard(miral::WaylandExtensions::EnableInfo const& info)
{
    return qtmir::isTrustedVirtualKeyboard(miral::pid_of(info.app()));
}
#endif

void QMirServerPrivate::run(const std::function<void()> &startCallback)
{
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 0, 0)
    m_mirServerHooks.create_prompt_session_listener(std::make_shared<qtmir::PromptSessionListener>());
#endif
    m_mirServerHooks.create_named_cursor([](std::string const & name)
        {
            // We are not responsible for loading cursors. This is left for shell to do as it's drawing its own QML cursor.
            // So here we work around Mir API by storing just the cursor name in the CursorImage.
            return std::make_shared<qtmir::NamedCursor>(name.c_str());
        }
    );

    miral::AddInitCallback addInitCallback{[&, this]
    {
        qCDebug(QTMIR_MIR_MESSAGES) << "MirServer created";
        qCDebug(QTMIR_MIR_MESSAGES) << "Command line arguments passed to Qt:" << QCoreApplication::arguments();
    }};

#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 29, 0)
    miral::SetTerminator setTerminator{[](int)
    {
        qDebug() << "Signal caught by Mir, stopping Mir server..";
        QCoreApplication::quit();
    }};
#endif

    miral::WaylandExtensions waylandExtensions{};
    waylandExtensions.add_extension(qtmir::qtWindowmanagerExtension());
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 16, 0)
    waylandExtensions.conditionally_enable(miral::WaylandExtensions::zwp_input_method_v1, onlyTrustedInputMethod);
    waylandExtensions.conditionally_enable(miral::WaylandExtensions::zwp_input_panel_v1, onlyTrustedInputMethod);
    // Hardware keyboard input method (fcitx5): it composes text from the keys it grabs while a text field has
    // the focus, next to the on-screen keyboard, and forwards the keys it does not handle.
    waylandExtensions.conditionally_enable(miral::WaylandExtensions::zwp_input_method_manager_v2, onlyTrustedKeyboardInputMethod);
    // The virtual keyboard also for maliit: shown on request for a window without a text field (an X11 program,
    // a game), the on-screen keyboard types into it as key presses.
    waylandExtensions.conditionally_enable(miral::WaylandExtensions::zwp_virtual_keyboard_manager_v1, onlyTrustedVirtualKeyboard);
#endif
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 28, 0)
    waylandExtensions.enable(miral::WaylandExtensions::ext_data_control_manager_v1);
#endif
    waylandExtensions.enable(miral::WaylandExtensions::zxdg_output_manager_v1);

    runner.set_exception_handler([this]
    {
        try {
            throw;
        } catch (const std::exception &ex) {
            qCritical() << ex.what();
            exit(1);
        }
    });

    runner.add_start_callback([&]
    {
        screensController = QSharedPointer<ScreensController>(new ScreensController(screensModel, m_mirServerHooks.the_mir_display(), m_mirServerHooks.the_display_configuration_controller()));
        std::shared_ptr<miroil::InputDeviceObserver> ptr = std::make_shared<qtmir::MirInputDeviceObserver>();
        m_mirServerHooks.create_input_device_observer(ptr);
        if (auto const x11_display = runner.x11_display())
        {
            const auto displayVar = x11_display.value();
            setenv("DISPLAY", displayVar.c_str(), 1);
            exportEnvVarToDbus("DISPLAY", displayVar);
            exportEnvVarToSystemd("DISPLAY", displayVar);
        }
    });

    runner.add_start_callback(startCallback);

    runner.add_stop_callback([&]
    {
        screensModel->terminate();
        screensController.clear();

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 29, 0)
        QCoreApplication::quit();
#endif
    });

    auto displayStorageBuilder = m_displayConfigurationStorage.builder();

    runner.run_with(
        {
            miral::X11Support{},
            m_wrappedSessionAuthorizer,
            m_openGLContext,
            m_mirServerHooks,
            miral::set_window_management_policy<WrappedWindowManagementPolicy>(m_windowModelNotifier,
                                                                               m_windowController,
                                                                               m_workspaceController,
                                                                               m_appNotifier,
                                                                               screensModel,
                                                                               eventFeeder,
                                                                               m_windowManagementPolicy),
            addInitCallback,
            miroil::SetCompositor(
                // Create the the QtCompositor
                []() -> std::shared_ptr<miroil::Compositor>
                {
                    std::shared_ptr<miroil::Compositor> result = std::make_shared<QtCompositor>();
                    return result;
                },
                // Initialization called by mir when the new compositor is setup up
                [this](const std::shared_ptr<mir::graphics::Display>& display,
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
                        const std::vector<std::shared_ptr<mir::graphics::GLRenderingProvider>> render_providers,
#endif
                        const std::shared_ptr<miroil::Compositor> & compositor,
                        const std::shared_ptr<mir::compositor::DisplayListener>& displayListener)
                {
                    std::shared_ptr<QtCompositor> qtCompsitor = std::dynamic_pointer_cast<QtCompositor>(compositor);
                    qCDebug(QTMIR_MIR_MESSAGES) << "Initializing screens model";
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0)
                    this->renderingProvider = render_providers.front();
                    auto callback = [=, this](std::shared_ptr<mir::graphics::GLRenderingProvider> provider) {
                        this->renderingProvider = provider;
                        qCDebug(QTMIR_MIR_MESSAGES) << "renderingProvider set";
                    };
                    this->screensModel->init(display, render_providers, callback, qtCompsitor, std::make_shared<miroil::DisplayListenerWrapper>(displayListener));
#else
                    this->screensModel->init(display, qtCompsitor, std::make_shared<miroil::DisplayListenerWrapper>(displayListener));
#endif
                }
            ),
#if MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 29, 0)
            setTerminator,
#endif
            miroil::PersistDisplayConfig{displayStorageBuilder(),
                                         m_displayConfigurationPolicy},
            waylandExtensions,
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 0, 0)
            miral::Decorations::always_ssd(),
            m_systemCompositorServices,
#endif
        });
}

void QMirServerPrivate::stop()
{
    runner.stop();
}
