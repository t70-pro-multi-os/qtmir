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

// local
#include "application_manager.h"
#include "application.h"
#include "applicationinfo.h"
#include "dbusfocusinfo.h"
#include "mirsurfaceinterface.h"
#include "session.h"
#include "sharedwakelock.h"
#include "proc_info.h"
#include "lal/taskcontroller.h"
#include "tracepoints.h" // generated from tracepoints.tp
#include "settings.h"

// mirserver
#include "nativeinterface.h"
#include "logging.h"

//miral
#include <miral/application.h>

// mir
#include <mir/geometry/rectangles.h>

// Qt
#include <QGuiApplication>
#include <QDebug>
#include <QByteArray>
#include <QDir>
#include <QRegularExpression>
#include <QFileInfo>

// std
#include <csignal>

// Lomiri Shell API
#include <lomiri/shell/application/MirSurfaceInterface.h>

// Linux
#include <unistd.h>

namespace ms = mir::scene;

namespace shellapp = lomiri::shell::application;

#define DEBUG_MSG qCDebug(QTMIR_APPLICATIONS).nospace() << "ApplicationManager::" << __func__

namespace qtmir
{

namespace {

// FIXME: To be removed once shell has fully adopted short appIds!!
QString toShortAppIdIfPossible(const QString &appId) {
    QRegularExpression longAppIdMask(QStringLiteral("^[a-z0-9][a-z0-9+.-]+_[a-zA-Z0-9+.-]+_[0-9][a-zA-Z0-9.+:~-]*$"));
    if (longAppIdMask.match(appId).hasMatch()) {
        qWarning() << "WARNING: long App ID encountered:" << appId;
        // input string a long AppId, chop the version string off the end
        QStringList parts = appId.split(QStringLiteral("_"));
        return QStringLiteral("%1_%2").arg(parts.first(), parts.at(1));
    }
    return appId;
}

} // namespace

ApplicationManager* ApplicationManager::create()
{
    NativeInterface *nativeInterface = dynamic_cast<NativeInterface*>(QGuiApplication::platformNativeInterface());

    if (!nativeInterface) {
        qCritical() << "ERROR: QtMir.Application QML plugin requires use of the '" QPA_MIRSERVER_NAME "' QPA plugin";
        QGuiApplication::quit();
        return nullptr;
    }

    qRegisterMetaType<QSharedPointer<qtmir::ApplicationInfo>>("QSharedPointer<qtmir::ApplicationInfo>");
    qRegisterMetaType<pid_t>("pid_t");

    QSharedPointer<TaskController> taskController(new lal::TaskController());
    QSharedPointer<ProcInfo> procInfo(new ProcInfo());
    QSharedPointer<SharedWakelock> sharedWakelock(new SharedWakelock);
    QSharedPointer<Settings> settings(new Settings());

    // FIXME: We should use a QSharedPointer to wrap this ApplicationManager object, which requires us
    // to use the data() method to pass the raw pointer to the QML engine. However the QML engine appears
    // to take ownership of the object, and deletes it when it wants to. This conflicts with the purpose
    // of the QSharedPointer, and a double-delete results. Trying QQmlEngine::setObjectOwnership on the
    // object no effect, which it should. Need to investigate why.
    ApplicationManager* appManager = new ApplicationManager(
                                             taskController,
                                             sharedWakelock,
                                             procInfo,
                                             settings
                                         );

    return appManager;
}


ApplicationManager* ApplicationManager::singleton()
{
    static ApplicationManager* instance{nullptr};
    if (!instance) {
        instance = create();
    }
    return instance;
}

ApplicationManager::ApplicationManager(
        const QSharedPointer<TaskController>& taskController,
        const QSharedPointer<SharedWakelock>& sharedWakelock,
        const QSharedPointer<ProcInfo>& procInfo,
        const QSharedPointer<SettingsInterface>& settings,
        QObject *parent)
    : ApplicationManagerInterface(parent)
    , m_dbusFocusInfo(new DBusFocusInfo(m_applications))
    , m_taskController(taskController)
    , m_procInfo(procInfo)
    , m_sharedWakelock(sharedWakelock)
    , m_settings(settings)
{
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::ApplicationManager (this=%p)" << this;
    setObjectName(QStringLiteral("qtmir::ApplicationManager"));

    QObject::connect(m_taskController.data(), &TaskController::processStarting,
                     this, &ApplicationManager::onProcessStarting);
    QObject::connect(m_taskController.data(), &TaskController::processStopped,
                     this, &ApplicationManager::onProcessStopped);
    QObject::connect(m_taskController.data(), &TaskController::processSuspended,
                     this, &ApplicationManager::onProcessSuspended);
    QObject::connect(m_taskController.data(), &TaskController::processFailed,
                     this, &ApplicationManager::onProcessFailed);
    QObject::connect(m_taskController.data(), &TaskController::focusRequested,
                     this, &ApplicationManager::onFocusRequested);
    QObject::connect(m_taskController.data(), &TaskController::resumeRequested,
                     this, &ApplicationManager::onResumeRequested);
    QObject::connect(m_taskController.data(), &TaskController::authorizationRequestedForSession,
                     this, &ApplicationManager::authorizeSession, Qt::DirectConnection);
    QObject::connect(m_taskController.data(), &TaskController::sessionStarting,
                     this, &ApplicationManager::onSessionStarting);
    QObject::connect(m_taskController.data(), &TaskController::sessionStopping,
                     this, &ApplicationManager::onSessionStopping);

    connect(this, &ApplicationManager::queuedAddApp, this, &ApplicationManager::addApp);
}

ApplicationManager::~ApplicationManager()
{
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::~ApplicationManager";
    delete m_dbusFocusInfo;
}

int ApplicationManager::rowCount(const QModelIndex &parent) const
{
    QMutexLocker locker(&m_mutex);
    return !parent.isValid() ? m_applications.size() : 0;
}

QVariant ApplicationManager::data(const QModelIndex &index, int role) const
{
    QMutexLocker locker(&m_mutex);
    if (index.row() >= 0 && index.row() < m_applications.size()) {
        Application *application = m_applications.at(index.row());
        switch (role) {
            case RoleAppId:
                return QVariant::fromValue(application->appId());
            case RoleName:
                return QVariant::fromValue(application->name());
            case RoleComment:
                return QVariant::fromValue(application->comment());
            case RoleIcon:
                return QVariant::fromValue(application->icon());
            case RoleState:
                return QVariant::fromValue((int)application->state());
            case RoleFocused:
                return QVariant::fromValue(application->focused());
            case RoleIsTouchApp:
                return QVariant::fromValue(application->isTouchApp());
            case RoleExemptFromLifecycle:
                return QVariant::fromValue(application->exemptFromLifecycle());
            case RoleApplication:
                return QVariant::fromValue(application);
            default:
                return QVariant();
        }
    } else {
        return QVariant();
    }
}

Application* ApplicationManager::get(int index) const
{
    QMutexLocker locker(&m_mutex);
    if (index < 0 || index >= m_applications.count()) {
        return nullptr;
    }
    return m_applications.at(index);
}

Application* ApplicationManager::findApplication(const QString &inputAppId) const
{
    QMutexLocker locker(&m_mutex);
    return findApplicationMutexHeld(inputAppId);
}

Application* ApplicationManager::findApplicationMutexHeld(const QString &inputAppId) const
{
    // We don't really need this function since the mutex is recursive but is a bit
    // better if we just lock the mutex recursively when really need it
    const QString appId = toShortAppIdIfPossible(inputAppId);

    for (Application *app : m_applications) {
        if (app->appId() == appId) {
            return app;
        }
    }
    return nullptr;
}

bool ApplicationManager::requestFocusApplication(const QString &inputAppId)
{
    QMutexLocker locker(&m_mutex);

    const QString appId = toShortAppIdIfPossible(inputAppId);

    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::requestFocusApplication - appId=" << appId;
    Application *application = findApplicationMutexHeld(appId);

    if (!application) {
        qDebug() << "No such running application with appId=" << appId;
        return false;
    }

    application->requestFocus();

    return true;
}

QString ApplicationManager::focusedApplicationId() const
{
    QMutexLocker locker(&m_mutex);
    for (const auto application : m_applications) {
        if (application->focused()) {
            return application->appId();
        }
    }
    return QString();
}

/**
 * @brief ApplicationManager::startApplication launches an application identified by an "application id" or appId.
 *
 * Note: due to an implementation detail, appIds come in two forms:
 * * long appId: $(click_package)_$(application)_$(version)
 * * short appId: $(click_package)_$(application)
 * It is expected that the shell uses _only_ short appIds (but long appIds are accepted by this method for legacy
 * reasons - but be warned, this ability will be removed)
 *
 * Unless stated otherwise, we always use short appIds in this API.
 *
 * @param inputAppId AppId of application to launch (long appId supported)
 * @param arguments Command line arguments to pass to the application to be launched
 * @return Pointer to Application object representing the launched process. If process already running, return nullptr
 */
Application* ApplicationManager::startApplication(const QString &inputAppId,
                                                  const QStringList &arguments)
{
    QMutexLocker locker(&m_mutex);

    tracepoint(qtmir, startApplication);
    QString appId = toShortAppIdIfPossible(inputAppId);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::startApplication - this=" << this << "appId" << qPrintable(appId);

    Application *application = findApplicationMutexHeld(appId);
    if (application) {
        qWarning() << "ApplicationManager::startApplication - application appId=" << appId << " already exists";
        return nullptr;
    }

    if (m_queuedStartApplications.contains(inputAppId)) {
        qWarning() << "ApplicationManager::startApplication - application appId=" << appId << " is queued to start";
        return nullptr;
    } else {
        application = findClosingApplication(inputAppId);
        if (application) {
            m_queuedStartApplications.append(inputAppId);
            qWarning() << "ApplicationManager::startApplication - application appId=" << appId << " is closing. Queuing start";
            connect(application, &QObject::destroyed, this, [this, application, inputAppId, arguments]() {
                m_queuedStartApplications.removeAll(inputAppId);
                // start the app.
                startApplication(inputAppId, arguments);
            }, Qt::QueuedConnection); // Queued so that we finish the app removal before starting again.
            return nullptr;
        }
    }

    if (!m_taskController->start(appId, arguments)) {
        qWarning() << "lomiri-app-launch failed to start application with appId" << appId;
        return nullptr;
    }

    // The TaskController may synchroneously callback onProcessStarting, so check if application already added
    application = findApplicationMutexHeld(appId);
    if (application) {
        application->setArguments(arguments);
    } else {
        auto appInfo = m_taskController->getInfoForApp(appId);
        if (!appInfo) {
            qCWarning(QTMIR_APPLICATIONS) << "ApplicationManager::startApplication - Unable to instantiate application with appId" << appId;
            return nullptr;
        }

        application = new Application(
                    m_sharedWakelock,
                    appInfo,
                    arguments,
                    this);

        add(application);
    }
    return application;
}

void ApplicationManager::onProcessStarting(const QString &appId)
{
    QMutexLocker locker(&m_mutex);

    tracepoint(qtmir, onProcessStarting);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessStarting - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);
    if (!application) { // then shell did not start this application, so lomiri-app-launch must have - add to list
        auto appInfo = m_taskController->getInfoForApp(appId);
        if (!appInfo) {
            qCWarning(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessStarting - Unable to instantiate application with appId" << appId;
            return;
        }

        application = new Application(
                    m_sharedWakelock,
                    appInfo,
                    QStringList(),
                    this);
        add(application);
        application->requestFocus();
    }
    else {
        if (application->internalState() == Application::InternalState::StoppedResumable) {
            // url-dispatcher can relaunch apps which have been OOM-killed - AppMan must accept the newly spawned
            // application and focus it immediately (as user expects app to still be running).
            qCDebug(QTMIR_APPLICATIONS) << "Stopped application appId=" << appId << "is being resumed externally";
            application->requestFocus();
        } else {
            qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessStarting application already found with appId"
                                        << appId;
        }
    }
    application->setProcessState(Application::ProcessRunning);
}

/**
 * @brief ApplicationManager::stopApplication - stop a running application and remove from list
 * @param inputAppId
 * @return True if running application was stopped, false if application did not exist or could not be stopped
 */
bool ApplicationManager::stopApplication(const QString &inputAppId)
{
    QMutexLocker locker(&m_mutex);

    const QString appId = toShortAppIdIfPossible(inputAppId);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::stopApplication - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);
    if (!application) {
        qCritical() << "No such running application with appId" << appId;
        return false;
    }

    application->close();

    return true;
}

void ApplicationManager::onApplicationClosing(Application *application)
{
    QMutexLocker locker(&m_mutex);
    remove(application);

    m_closingApplications.append(application);
}

void ApplicationManager::onProcessFailed(const QString &appId, TaskController::Error error)
{
    QMutexLocker locker(&m_mutex);
    // Applications fail if they fail to launch, crash or are killed.

    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessFailed - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);
    if (!application) {
        qWarning() << "ApplicationManager::onProcessFailed - lomiri-app-launch reports failure of application" << appId
                   << "that AppManager is not managing";
        return;
    }

    Q_UNUSED(error); // FIXME(greyback) lomiri-app-launch reports app that fully started up & crashes as failing during startup??
    application->setProcessState(Application::ProcessFailed);
}

void ApplicationManager::onProcessStopped(const QString &appId)
{
    QMutexLocker locker(&m_mutex);

    tracepoint(qtmir, onProcessStopped);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessStopped - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);
    if (!application) {
        application = findClosingApplication(appId);
    }

    if (!application) {
        qDebug() << "ApplicationManager::onProcessStopped reports stop of appId=" << appId
                 << "which AppMan is not managing, ignoring the event";
        return;
    }

    // if an application gets killed, onProcessFailed is called first, followed by onProcessStopped.
    // we don't want to override what onProcessFailed already set.
    if (application->processState() != Application::ProcessFailed) {
        application->setProcessState(Application::ProcessStopped);
    }
}

void ApplicationManager::onProcessSuspended(const QString &appId)
{
    QMutexLocker locker(&m_mutex);

    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onProcessSuspended - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);

    if (!application) {
        qDebug() << "ApplicationManager::onProcessSuspended reports stop of appId=" << appId
                 << "which AppMan is not managing, ignoring the event";
        return;
    }

    application->setProcessState(Application::ProcessSuspended);
}

void ApplicationManager::onFocusRequested(const QString& appId)
{
    QMutexLocker locker(&m_mutex);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onFocusRequested - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);
    if (application) {
        application->requestFocus();
    }
}

void ApplicationManager::onResumeRequested(const QString& appId)
{
    QMutexLocker locker(&m_mutex);
    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onResumeRequested - appId=" << appId;

    Application *application = findApplicationMutexHeld(appId);

    if (!application) {
        qCritical() << "ApplicationManager::onResumeRequested: No such running application" << appId;
        return;
    }

    // We interpret this as a focus request for a suspended app.
    // Shell will have this app resumed if it complies with the focus request
    if (application->state() == Application::Suspended) {
        application->requestFocus();
    }
}

void ApplicationManager::onAppDataChanged(const int role)
{
    QMutexLocker locker(&m_mutex);
    if (sender()) {
        Application *application = static_cast<Application*>(sender());
        QModelIndex appIndex = findIndex(application);
        Q_EMIT dataChanged(appIndex, appIndex, QVector<int>() << role);
    }
}

static inline bool isSystemHelper(const pid_t pid)
{
    const auto exeTemplate = QStringLiteral("/proc/%1/exe");
    const auto exePath = exeTemplate.arg(QString::number(pid));
    const QFileInfo exeFileInfo(exePath);
    return exeFileInfo.isSymLink() && exeFileInfo.symLinkTarget().startsWith("/usr/");
}

static inline pid_t getParentPid(pid_t pid)
{
    const auto statusTemplate = QStringLiteral("/proc/%1/status");
    const auto statusPath = statusTemplate.arg(QString::number(pid));

    QFile statusFile(statusPath);
    if (!statusFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return 0;
    }

    QTextStream stream(&statusFile);
    QString line;
    while (stream.readLineInto(&line)) {
        if (line.startsWith("PPid:")) {
            auto split = line.split('\t', Qt::SkipEmptyParts);
            if (split.length() == 0)
                return 0;

            const auto ppidStr = split.takeLast();
            bool parseOk = false;
            const auto ppid = ppidStr.toInt(&parseOk);
            if (!parseOk)
                return 0;
            return ppid;
        }
    }

    return 0;
}

void ApplicationManager::authorizeSession(const pid_t pid, bool &authorized)
{
    // This is the only function that is called from a different thread than the one
    // in which the object lives, that's why we use queuedAddApp

    QMutexLocker locker(&m_mutex);

    tracepoint(qtmir, authorizeSession);
    authorized = false; //to be proven wrong

    qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::authorizeSession - pid=" << pid;

    for (Application *app : m_applications) {
        if (app->state() == Application::Starting) {
            tracepoint(qtmir, appIdHasProcessId_start);
            if (m_taskController->appIdHasProcessId(app->appId(), pid)) {
                authorized = true;
                m_authorizedPids.insert(pid, app->appId());
                tracepoint(qtmir, appIdHasProcessId_end, 1); //found
                return;
            }
            tracepoint(qtmir, appIdHasProcessId_end, 0); // not found
        }
    }

    /*
     * Hack: Allow applications to be launched without being managed by lomiri-app-launch, where AppManager
     * itself manages processes executed with a "--desktop_file_hint=/path/to/desktopFile.desktop"
     * parameter attached, or an environment variable "DESKTOP_FILE_HINT=/path/to/desktopFile.desktop".
     * This exists until all GUI applications are launched via lomiri-app-launch.
     */
    std::unique_ptr<ProcInfo::CommandLine> info = m_procInfo->commandLine(pid);
    if (!info) {
        qWarning() << "ApplicationManager REJECTED connection from app with pid" << pid
                   << "as unable to read the process command line";
        return;
    }

    QString argv0 = info->asStringList().first();

    // Allow connections with the same pid as this process as this is Xwayland
    if (pid == getpid()) {
        auto appInfo = m_taskController->getInfoForApp("xwayland.qtmir");
        if (!appInfo) {
            qCWarning(QTMIR_APPLICATIONS) << "ApplicationManager::authorizeSession - Unable to instantiate application for Xwayland";
            return;
        }

        const QStringList arguments(info->asStringList());
        queuedAddApp(appInfo, arguments, pid);
        m_authorizedPids.replace(pid, "xwayland.qtmir");
        authorized = true;
        return;
    }

    // We want to match both "maliit-server" and "/usr/bin/maliit-server"; fcitx5,
    // the hardware keyboard input method, is no application either
    QRegularExpression isMaliitOrQtWebProess(
        QStringLiteral("((^|/)maliit6?-server|(^|/)fcitx5|qt5/libexec/QtWebProcess)$"));

    if (isMaliitOrQtWebProess.match(argv0).hasMatch()) {
        authorized = true;
        return;
    }

    // Wayland permission prompts:
    // Check cmdline for PID this request pertains to
    QRegularExpression isPermissionPrompt(
        QStringLiteral("((^|/)trust-prompt-wayland)$"));
    if (isPermissionPrompt.match(argv0).hasMatch() && isSystemHelper(pid)) {
        QString requestingPidStr;

        const auto parameter = info->getParameter("--for-pid=");
        if (!parameter.isNull()) {
            requestingPidStr = parameter;
        } else {
            qWarning() << "No idea which client PID this prompt pertains to. Bailing...";
            return;
        }

        bool parseOk = false;
        auto requestingPid = requestingPidStr.toInt(&parseOk);
        if (!parseOk) {
            qWarning() << "Failed to get client PID this prompt pertains to (" << requestingPidStr << "), Bailing...";
            return;
        }

        const auto origRequestingPid = requestingPid;
        SessionInterface* existingSession = nullptr;
        while (true) {
            existingSession = findSessionForPid(requestingPid);
            if (!existingSession) {
                requestingPid = getParentPid(requestingPid);
                // We don't expect PID 1 to make a permission request
                if (requestingPid <= 1) {
                    qWarning() << "Failed to resolve parent pid of client" << origRequestingPid;
                    break;
                }
            } else {
                break;
            }
        }

        if (existingSession) {
            qInfo() << "Permission prompt for PID:" << requestingPid;
            m_promptPids.insert(pid, requestingPid);
        } else {
            // Under some constellations it is not possible to retrieve an existing session for the prompt
            // (ie. when the requesting client is an Xwayland app), so do the only sensible thing
            // and show the permission prompt as it's own top-level window.
            qInfo() << "Couldn't retrieve PID to attach child session to, spawn permission prompt as separate window.";

            QString desktopFileHint = info->getParameter("--desktop_file_hint=");
            auto appInfo = m_taskController->getInfoForApp(desktopFileHint);
            if (!appInfo) {
                qCWarning(QTMIR_APPLICATIONS) << "ApplicationManager::authorizeSession - Failed to retrieve appInfo for permission prompt.";
                return;
            }
            const QStringList arguments(info->asStringList());
            queuedAddApp(appInfo, arguments, pid);
            m_authorizedPids.replace(pid, desktopFileHint);
        }

        authorized = true;
        return;
    }

    QString desktopFileName = info->getParameter("--desktop_file_hint=");

    if (desktopFileName.isNull()) {
        auto environment = m_procInfo->environment(pid);
        if (!environment || !environment->contains("DESKTOP_FILE_HINT")) {
            // We cannot identify this app, so group it under a catch-all file hint.
            auto appInfo = m_taskController->getInfoForApp("unknown.qtmir");
            if (!appInfo) {
                qWarning() << "Failed to add unknown application";
                return;
            }

            const QStringList arguments(info->asStringList());
            queuedAddApp(appInfo, arguments, pid);
            m_authorizedPids.replace(pid, "unknown.qtmir");
            authorized = true;
            return;
        }
        desktopFileName = environment->getParameter("DESKTOP_FILE_HINT");
    }

    // Guess appId from the desktop file hint
    const QString appId = toShortAppIdIfPossible(desktopFileName.split('/').last().remove(QRegularExpression(QStringLiteral("\\.desktop$"))));

    qCDebug(QTMIR_APPLICATIONS) << "Process supplied desktop_file_hint, loading:" << appId;

    /* The Waydroid composer hints Waydroid.desktop on every connection it
     * opens, and it opens one per Android task it streams. Authorize them, but
     * do not invent an application here: each connection names its own at its
     * first surface, including the full UI, whose surface is Waydroid too. */
    if (appId == QLatin1String("Waydroid")) {
        authorized = true;
        return;
    }

    auto appInfo = m_taskController->getInfoForApp(appId);
    if (!appInfo) {
        qCritical() << "ApplicationManager REJECTED connection from app with pid" << pid
                    << "as the app specified by the desktop_file_hint argument could not be found";
        return;
    }

    // some naughty applications use a script to launch the actual application. Check for the
    // case where shell actually launched the script.
    Application *application = findApplicationMutexHeld(appInfo->appId());
    if (application) {
        qCDebug(QTMIR_APPLICATIONS) << "Process with pid" << pid << "appeared, attaching to existing entry"
                                    << "in application list with appId:" << application->appId();
        authorized = true;
        m_authorizedPids.insert(pid, appInfo->appId());
        return;
    }

    const QStringList arguments(info->asStringList());
    queuedAddApp(appInfo, arguments, pid);
    authorized = true;
    m_authorizedPids.insert(pid, appInfo->appId());
}


shellapp::ApplicationInfoInterface *ApplicationManager::findApplicationWithSurface(shellapp::MirSurfaceInterface* surface) const
{
    if (!surface)
        return nullptr;

    auto qtmirSurface = static_cast<qtmir::MirSurfaceInterface*>(surface);

    QMutexLocker locker(&m_mutex);

    /* A connection bound to an application at its first surface answers for
     * itself. This is the only answer that tells a live application apart from
     * a stale row carrying the same app id. */
    if (auto *session = qtmirSurface->session()) {
        auto *app = static_cast<Application*>(session->application());
        if (app && app->appId() == toShortAppIdIfPossible(qtmirSurface->appId()))
            return app;
    }

    if (auto app = findApplicationWithAppId(qtmirSurface))
        return app;

    if (!qtmirSurface->session())
        return nullptr;

    return findApplicationWithSession(qtmirSurface->session()->session());
}

Application* ApplicationManager::findApplicationWithAppId(const qtmir::MirSurfaceInterface* surface) const
{
    if (!surface)
        return nullptr;

    // Surfaces can carry the long form of an app id, while applications are
    // always kept under the short one.
    const QString appId = toShortAppIdIfPossible(surface->appId());

    for (auto *application : m_applications) {
        if (application->appId() == appId)
            return application;
    }

    return nullptr;
}

Application* ApplicationManager::findApplicationWithSession(const std::shared_ptr<ms::Session> &session) const
{
    if (!session)
        return nullptr;

    for (auto *application : m_applications) {
        for (auto *qmlSession : application->sessions()) {
            if (qmlSession->session() == session) {
                return application;
            }
        }
    }

    return nullptr;
}

void ApplicationManager::addApp(const QSharedPointer<qtmir::ApplicationInfo> &appInfo, const QStringList &arguments, const pid_t pid)
{
    QMutexLocker locker(&m_mutex);

    qCDebug(QTMIR_APPLICATIONS) << "New process with pid" << pid << "appeared, adding new application to the"
                                << "application list with appId:" << appInfo->appId();

    Application *application = new Application(
        m_sharedWakelock,
        appInfo,
        arguments,
        this);
    add(application);
}

void ApplicationManager::add(Application* application)
{
    Q_ASSERT(application != nullptr);

    if (m_applications.indexOf(application) != -1) {
        DEBUG_MSG << "(appId=" << application->appId() << ") - already exists";
        return;
    }
    DEBUG_MSG << "(appId=" << application->appId() << ")";

    connect(application, &QObject::destroyed, this, [this, application] {
        QMutexLocker locker(&m_mutex);
        m_closingApplications.removeAll(application);
    });

    Q_ASSERT(!m_modelUnderChange);
    m_modelUnderChange = true;

    /*
        All begin[...]Rows() and end[...]Rows() functions cause signal emissions which can
        be processed by slots immediately and then trigger yet more model changes.

        The connection below is queued to avoid stacked model change attempts cause by the above,
        such as attempting to raise the newly focused application while another one is still
        getting removed from the model.
     */
    // TODO: That might not be the case anymore with miral. Investigate if we can do a direct connection now
    connect(application, &Application::focusedChanged, this, [this](bool) {
        onAppDataChanged(RoleFocused);
        Q_EMIT focusedApplicationIdChanged();
    }, Qt::QueuedConnection);

    connect(application, &Application::stateChanged, this, [this](Application::State) { onAppDataChanged(RoleState); });
    connect(application, &Application::closing, this, [this, application]() { onApplicationClosing(application); });
    connect(application, &shellapp::ApplicationInfoInterface::focusRequested, this, [this, application]() {
        Q_EMIT focusRequested(application->appId());
    });

    QString appId = application->appId();
    QStringList arguments = application->arguments();

    // The connection is queued as a workaround an issue in the PhoneStage animation that
    // happens when you tap on a killed app in the spread to bring it to foreground, causing
    // a Application::respawn() to take place.
    // In any case, it seems like in general QML works better when don't do too many things
    // in the same event loop iteration.
    // Additionally, only do this in case it's not a legacy app, ie Xwayland
    if (appId != QStringLiteral("xwayland.qtmir")) {
        connect(application, &Application::startProcessRequested,
                this, [=, this]() { m_taskController->start(appId, arguments); },
                Qt::QueuedConnection);

        connect(application, &Application::stopProcessRequested, this, [=, this]() {
            /* The process behind an externally managed app is not ours to stop:
             * its session's pid is the compositing client's, and the launcher
             * lomiri-app-launch knows exited long ago. Just drop the entry. */
            if (application->isExternallyManaged()) {
                remove(application);
                application->deleteLater();
                return;
            }

            if (!m_taskController->stop(appId)) {
                qWarning() << "FAILED to ask lomiri-app-launch to stop application with appId" << appId
                           << "Sending SIGTERM to process:" << appId;
                application->terminate();
                application->setProcessState(Application::ProcessStopped);
            }
        });
    }

    connect(application, &Application::suspendProcessRequested, this, [=, this]() { m_taskController->suspend(appId); } );
    connect(application, &Application::resumeProcessRequested, this, [=, this]() { m_taskController->resume(appId); } );

    connect(application, &Application::stopped, this, [=, this]() {
        remove(application);
        application->deleteLater();
    });

    beginInsertRows(QModelIndex(), m_applications.count(), m_applications.count());
    m_applications.append(application);
    endInsertRows();
    Q_EMIT countChanged();

    m_modelUnderChange = false;

    DEBUG_MSG << "(appId=" << application->appId() << ") - after " << toString();
}

void ApplicationManager::remove(Application *application)
{
    Q_ASSERT(application != nullptr);

    // Reached unlocked from Application::stopped, while a Mir thread can be
    // walking the list in authorizeSession(). The mutex is recursive, so the
    // callers that already hold it are fine.
    QMutexLocker locker(&m_mutex);

    int index = m_applications.indexOf(application);
    if (index == -1) {
        DEBUG_MSG << "(appId=" << application->appId() << ") - not found";
        return;
    }

    DEBUG_MSG << "(appId=" << application->appId() << ") - before " << toString();

    Q_ASSERT(!m_modelUnderChange);
    m_modelUnderChange = true;

    beginRemoveRows(QModelIndex(), index, index);
    m_applications.removeAt(index);
    endRemoveRows();
    Q_EMIT countChanged();

    disconnect(application, &Application::fullscreenChanged, this, 0);
    disconnect(application, &Application::focusedChanged, this, 0);
    disconnect(application, &Application::stateChanged, this, 0);
    disconnect(application, &Application::closing, this, 0);
    disconnect(application, &shellapp::ApplicationInfoInterface::focusRequested, this, 0);

    // don't remove (as it's already being removed) but still delete the guy.
    disconnect(application, &Application::stopped, this, 0);
    connect(application, &Application::stopped, this, [application]() { application->deleteLater(); });

    m_modelUnderChange = false;

    DEBUG_MSG << "(appId=" << application->appId() << ") - after " << toString();
}

QModelIndex ApplicationManager::findIndex(Application* application)
{
    for (int i = 0; i < m_applications.size(); ++i) {
        if (m_applications.at(i) == application) {
            return index(i);
        }
    }

    return QModelIndex();
}

QString ApplicationManager::toString() const
{
    QString result;
    for (int i = 0; i < m_applications.count(); ++i) {
        if (i > 0) {
            result.append(",");
        }
        result.append(m_applications.at(i)->appId());
    }
    return result;
}

Application *ApplicationManager::findClosingApplication(const QString &inputAppId) const
{
    const QString appId = toShortAppIdIfPossible(inputAppId);

    for (Application *app : m_closingApplications) {
        if (app->appId() == appId) {
            return app;
        }
    }
    return nullptr;
}

SessionInterface* ApplicationManager::findSessionForPid(const pid_t pid)
{
    for (auto *application : m_applications) {
        for (auto *qmlSession : application->sessions()) {
            if (qmlSession->pid() == pid) {
                return qmlSession;
            }
        }
    }

    return nullptr;
}

void ApplicationManager::onSessionStarting(SessionInterface *qmlSession)
{
    QMutexLocker locker(&m_mutex);

    qDebug() << Q_FUNC_INFO;

    if (m_promptPids.contains(qmlSession->pid())) {
        const auto requestingPid = m_promptPids.value(qmlSession->pid());

        auto requestingSession = findSessionForPid(requestingPid);
        if (requestingSession) {
            requestingSession->addChildSession(qmlSession);
        }

        return;
    }

    Application* application = nullptr;
    {
        auto iter = m_authorizedPids.find(miral::pid_of(qmlSession->session()));
        if (iter != m_authorizedPids.end()) {
            QString appId = iter.value();
            application = findApplication(appId);
            m_authorizedPids.erase(iter);
        }
    }

    if (application) {
        application->addSession(qmlSession);
    }
}

void ApplicationManager::onSessionStopping(SessionInterface* qmlSession)
{
    QMutexLocker locker(&m_mutex);

    qDebug() << Q_FUNC_INFO;

    // This is a prompt session on Wayland
    if (m_promptPids.contains(qmlSession->pid())) {
        const auto pid = qmlSession->pid();
        const auto requestingPid = m_promptPids.value(pid);
        m_promptPids.remove(pid);

        // Give the prompt session time to animate out.
        QTimer::singleShot(750, this, [this, requestingPid, qmlSession]() {
            auto requestingSession = findSessionForPid(requestingPid);

            if (requestingSession && qmlSession) {
                requestingSession->removeChildSession(qmlSession);
                qmlSession->setLive(false);

                qDebug() << "Prompt session removed";
            }
        });
    } // This is any other type of windowing session
    else {
        qmlSession->setLive(false);
    }
}

SessionInterface *ApplicationManager::findSession(const mir::scene::Session* session) const
{
    QMutexLocker locker(&m_mutex);
    return m_taskController->findSession(session);
}

/* A client authorized without an application of its own - the Waydroid composer,
 * which opens one connection per Android task - names its application with the
 * app id of its first surface. */
void ApplicationManager::onSurfaceCreated(SessionInterface *session, qtmir::MirSurfaceInterface *surface)
{
    QMutexLocker locker(&m_mutex);

    if (!session || !surface || session->application())
        return;

    // A prompt session is shown under the session that asked for it.
    if (m_promptPids.contains(session->pid()))
        return;

    const QString appId = toShortAppIdIfPossible(surface->appId());
    if (appId.isEmpty())
        return;

    /* Reached from a queued slot, so a model change can only be in progress if
     * one of the shell's own handlers is mid-insert. Adding a row there corrupts
     * the model; the surface resolves by app id until the connection's next one
     * binds it. */
    if (m_modelUnderChange) {
        qCDebug(QTMIR_APPLICATIONS) << "ApplicationManager::onSurfaceCreated - model is changing,"
                                    << "not binding" << appId << "yet";
        return;
    }

    auto appInfo = m_taskController->getInfoForApp(appId);
    if (!appInfo)
        return;

    Application *application = findApplicationMutexHeld(appInfo->appId());
    if (!application) {
        application = new Application(
                    m_sharedWakelock,
                    appInfo,
                    QStringList(),
                    this);
        application->setExternallyManaged(true);
        add(application);
    }

    DEBUG_MSG << "(appId=" << application->appId() << ") - binding its connection";
    application->addSession(session);
}

} // namespace qtmir
