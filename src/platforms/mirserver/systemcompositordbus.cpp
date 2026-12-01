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

#include "systemcompositordbus.h"
#include "systemcompositorinput.h"
#include "logging.h"

#include <QDBusConnectionInterface>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QHash>
#include <QPair>
#include <QTimer>
#include <QVariantMap>

#include <utility>

namespace
{
const QString displayName = QStringLiteral("com.lomiri.SystemCompositor.Display");
const QString displayPath = QStringLiteral("/com/lomiri/SystemCompositor/Display");
const QString displayInterface = QStringLiteral("com.lomiri.SystemCompositor.Display");

const QString powerButtonName = QStringLiteral("com.lomiri.SystemCompositor.PowerButton");
const QString powerButtonPath = QStringLiteral("/com/lomiri/SystemCompositor/PowerButton");
const QString powerButtonInterface = QStringLiteral("com.lomiri.SystemCompositor.PowerButton");

const QString userActivityName = QStringLiteral("com.lomiri.SystemCompositor.UserActivity");
const QString userActivityPath = QStringLiteral("/com/lomiri/SystemCompositor/UserActivity");
const QString userActivityInterface = QStringLiteral("com.lomiri.SystemCompositor.UserActivity");

const QString inputName = QStringLiteral("com.lomiri.SystemCompositor.Input");
const QString inputPath = QStringLiteral("/com/lomiri/SystemCompositor/Input");
const QString inputInterface = QStringLiteral("com.lomiri.SystemCompositor.Input");

const QString busName = QStringLiteral("org.freedesktop.DBus");
const QString busPath = QStringLiteral("/org/freedesktop/DBus");
const QString busInterface = QStringLiteral("org.freedesktop.DBus");

const QString propertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");
const QString introspectableInterface = QStringLiteral("org.freedesktop.DBus.Introspectable");
const QString peerInterface = QStringLiteral("org.freedesktop.DBus.Peer");
const QString activeOutputsProperty = QStringLiteral("ActiveOutputs");

// lomiri-system-compositor answers anything it does not handle, and
// arguments of the wrong type, with org.freedesktop.DBus.Error.Failed.
const QString failedError = QStringLiteral("org.freedesktop.DBus.Error.Failed");

const QStringList serviceNames{displayName, inputName, powerButtonName, userActivityName};

// A call that reaches an instance that does not hold the name: sent to the
// connection itself, or under way while the name went to another instance.
const QString notActiveError = QStringLiteral("Not the system compositor of the active session");

// Every instance has a connection of its own.
const QString connectionNamePrefix = QStringLiteral("qtmir-system-compositor-");
constexpr int replyTimeoutMs = 750;

// The interfaces' own parts of lomiri-system-compositor's introspection
// data (com.lomiri.SystemCompositor.Display.xml and .Input.xml); Qt adds the
// standard interfaces.
const char displayIntrospection[] =
    "  <interface name=\"com.lomiri.SystemCompositor.Display\">\n"
    "    <method name=\"TurnOn\">\n"
    "      <arg type=\"s\" name=\"what\" direction=\"in\"/>\n"
    "    </method>\n"
    "    <method name=\"TurnOff\">\n"
    "      <arg type=\"s\" name=\"what\" direction=\"in\"/>\n"
    "    </method>\n"
    "    <property name=\"ActiveOutputs\" type=\"(ii)\" access=\"read\"/>\n"
    "  </interface>\n";

const char inputIntrospection[] =
    "  <interface name=\"com.lomiri.SystemCompositor.Input\">\n"
    "    <method name=\"setMousePrimaryButton\"><arg name=\"button\" type=\"i\" direction=\"in\"/></method>\n"
    "    <method name=\"setMouseCursorSpeed\"><arg name=\"speed\" type=\"d\" direction=\"in\"/></method>\n"
    "    <method name=\"setMouseScrollSpeed\"><arg name=\"speed\" type=\"d\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadPrimaryButton\"><arg name=\"button\" type=\"i\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadCursorSpeed\"><arg name=\"speed\" type=\"d\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadScrollSpeed\"><arg name=\"speed\" type=\"d\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadDisableWhileTyping\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadTapToClick\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadTwoFingerScroll\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadDisableWithMouse\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setMouseNaturalScroll\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setMouseAcceleration\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadNaturalScroll\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadEdgeScroll\"><arg name=\"enable\" type=\"b\" direction=\"in\"/></method>\n"
    "    <method name=\"setTouchpadSecondaryClick\"><arg name=\"method\" type=\"i\" direction=\"in\"/></method>\n"
    "  </interface>\n";

qtmir::SystemCompositorOutputFilter outputFilterFromString(const QString &filter)
{
    if (filter == QLatin1String("internal"))
        return qtmir::SystemCompositorOutputFilter::internal;
    if (filter == QLatin1String("external"))
        return qtmir::SystemCompositorOutputFilter::external;
    return qtmir::SystemCompositorOutputFilter::all;
}

class VirtualObject : public QDBusVirtualObject
{
public:
    using Handler = bool (qtmir::SystemCompositorDBus::*)(const QDBusMessage &);

    VirtualObject(qtmir::SystemCompositorDBus *service, Handler handler, const char *introspection)
        : QDBusVirtualObject(service)
        , m_service(service)
        , m_handler(handler)
        , m_introspection(QString::fromLatin1(introspection))
    {
    }

    QString introspect(const QString &) const override
    {
        return m_introspection;
    }

    bool handleMessage(const QDBusMessage &message, const QDBusConnection &) override
    {
        return (m_service->*m_handler)(message);
    }

private:
    qtmir::SystemCompositorDBus *const m_service;
    const Handler m_handler;
    const QString m_introspection;
};
} // namespace

QDBusArgument &qtmir::operator<<(QDBusArgument &argument, const SystemCompositorActiveOutputs &outputs)
{
    argument.beginStructure();
    argument << outputs.internal << outputs.external;
    argument.endStructure();
    return argument;
}

const QDBusArgument &qtmir::operator>>(const QDBusArgument &argument, SystemCompositorActiveOutputs &outputs)
{
    argument.beginStructure();
    argument >> outputs.internal >> outputs.external;
    argument.endStructure();
    return argument;
}

qtmir::SystemCompositorDBus::SystemCompositorDBus(SystemCompositorDisplayControl &display,
                                                   SystemCompositorInput &input,
                                                   SystemCompositorActiveOutputs initialOutputs)
    : m_display(display)
    , m_input(input)
    , m_activeOutputs(initialOutputs)
    , m_connection(QString())
{
}

qtmir::SystemCompositorDBus::~SystemCompositorDBus() = default;

void qtmir::SystemCompositorDBus::start()
{
    qDBusRegisterMetaType<SystemCompositorActiveOutputs>();

    m_replyTimer = new QTimer(this);
    m_replyTimer->setSingleShot(true);
    m_replyTimer->setInterval(replyTimeoutMs);
    connect(m_replyTimer, &QTimer::timeout, this, &SystemCompositorDBus::flushPendingReplies);

    // A private bus for trying it out without the system bus policy.
    const QString address = qEnvironmentVariable("QTMIR_SYSTEM_COMPOSITOR_BUS");
    m_connectionName = connectionNamePrefix + QString::number(quintptr(this), 16);
    m_connection = address.isEmpty()
        ? QDBusConnection::connectToBus(QDBusConnection::SystemBus, m_connectionName)
        : QDBusConnection::connectToBus(address, m_connectionName);
    if (!m_connection.isConnected()) {
        qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "No system bus connection:" << m_connection.lastError().message();
        QDBusConnection::disconnectFromBus(m_connectionName);
        return;
    }
    m_connected = true;

    m_displayObject = new VirtualObject(this, &SystemCompositorDBus::handleDisplayMessage, displayIntrospection);
    m_inputObject = new VirtualObject(this, &SystemCompositorDBus::handleInputMessage, inputIntrospection);

    const QList<QPair<QString, QDBusVirtualObject*>> objects{
        {displayPath, m_displayObject},
        {inputPath, m_inputObject},
    };
    for (const auto &object : objects) {
        if (m_connection.registerVirtualObject(object.first, object.second, QDBusConnection::SingleNode)) {
            m_objectPaths.append(object.first);
        } else {
            qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "Could not register" << object.first;
        }
    }

    // The names held are what the bus says: NameAcquired after a request of
    // this instance was granted, NameLost after it released a name or another
    // instance took it over. Delivered to this object in the order the bus
    // sent them, as the calls for the objects are: a call that the bus routed
    // here by a name comes after that name's NameAcquired.
    if (!m_connection.connect(busName, busPath, busInterface, QStringLiteral("NameAcquired"),
                              this, SLOT(nameAcquired(QString)))
            || !m_connection.connect(busName, busPath, busInterface, QStringLiteral("NameLost"),
                                     this, SLOT(nameLost(QString)))) {
        qCWarning(QTMIR_SYSTEM_COMPOSITOR) << "Could not follow the bus names:" << m_connection.lastError().message();
    }

    // As lomiri-system-compositor: the names are taken only once the
    // objects behind them answer.
    if (m_active)
        requestNames();
}

void qtmir::SystemCompositorDBus::stop()
{
    flushPendingReplies();
    if (!m_connected)
        return;

    // NameLost is not waited for.
    m_active = false;
    m_connection.disconnect(busName, busPath, busInterface, QStringLiteral("NameAcquired"),
                            this, SLOT(nameAcquired(QString)));
    m_connection.disconnect(busName, busPath, busInterface, QStringLiteral("NameLost"),
                            this, SLOT(nameLost(QString)));
    if (!m_ownedNames.isEmpty())
        qCInfo(QTMIR_SYSTEM_COMPOSITOR).noquote() << "Stopping, releasing" << m_ownedNames.join(QLatin1Char(' '));
    releaseNames();
    m_ownedNames.clear();
    m_releasedNames.clear();
    for (const QString &path : std::as_const(m_objectPaths))
        m_connection.unregisterObject(path);
    m_objectPaths.clear();

    QDBusConnection::disconnectFromBus(m_connectionName);
    m_connected = false;
}

void qtmir::SystemCompositorDBus::setActive(bool active)
{
    m_active = active;

    if (active) {
        // Also when no pause was reported before (Mir's pause failed half-way,
        // or its session was not in the foreground when it started), and
        // another instance has taken the names meanwhile.
        qCInfo(QTMIR_SYSTEM_COMPOSITOR) << "Mir drives the display again: taking the system compositor services' names";
        requestNames();
    } else {
        qCInfo(QTMIR_SYSTEM_COMPOSITOR) << "Mir is paused (the seat switched to another session):"
                                           " releasing the system compositor services' names";
        flushPendingReplies();
        releaseNames();
    }
}

void qtmir::SystemCompositorDBus::requestNames()
{
    if (!m_connected)
        return;

    // Taken over from an instance that still has them, which no longer has
    // the display (a greeter that is slow to stop, a session that is still
    // shutting down), and handed over the same way. Not queued behind an
    // owner that keeps its names (lomiri-system-compositor, in a nested
    // session): the names go to the instance that takes the display, never
    // to one that only waited for them.
    for (const QString &name : serviceNames) {
        const QDBusReply<QDBusConnectionInterface::RegisterServiceReply> registration =
            m_connection.interface()->registerService(name,
                                                      QDBusConnectionInterface::ReplaceExistingService,
                                                      QDBusConnectionInterface::AllowReplacement);
        if (!registration.isValid()) {
            qCWarning(QTMIR_SYSTEM_COMPOSITOR).noquote() << "Could not own" << name << ":"
                                                         << registration.error().message();
        } else if (registration.value() != QDBusConnectionInterface::ServiceRegistered) {
            qCWarning(QTMIR_SYSTEM_COMPOSITOR).noquote() << "Could not own" << name << ":"
                " its owner does not hand it over (lomiri-system-compositor?)";
        }
    }
}

void qtmir::SystemCompositorDBus::releaseNames()
{
    if (!m_connected)
        return;

    // Every name, also one whose NameAcquired is still on its way. Each
    // release the bus confirms is followed by a NameLost.
    for (const QString &name : serviceNames) {
        const QDBusReply<bool> released = m_connection.interface()->unregisterService(name);
        if (released.isValid() && released.value())
            m_releasedNames.append(name);
    }
}

void qtmir::SystemCompositorDBus::nameAcquired(const QString &name)
{
    if (!m_connected || !serviceNames.contains(name) || m_ownedNames.contains(name))
        return;
    m_ownedNames.append(name);
    qCInfo(QTMIR_SYSTEM_COMPOSITOR).noquote() << name << "acquired";

    // lomiri-system-compositor announces the outputs once it starts; here,
    // whenever this instance becomes the one that answers for the display.
    if (name == displayName)
        emitActiveOutputs();
}

void qtmir::SystemCompositorDBus::nameLost(const QString &name)
{
    // Its own release, or another instance took the name over.
    const bool released = m_releasedNames.removeOne(name);
    if (!m_ownedNames.removeOne(name))
        return;
    qCInfo(QTMIR_SYSTEM_COMPOSITOR).noquote() << name
        << (released ? "released" : "taken over by another connection");
}

bool qtmir::SystemCompositorDBus::owns(const QString &name) const
{
    return m_active && m_ownedNames.contains(name);
}

void qtmir::SystemCompositorDBus::reply(const QDBusMessage &message, const QDBusMessage &reply)
{
    if (!message.isReplyRequired())
        return;
    m_connection.send(reply);
}

void qtmir::SystemCompositorDBus::sendError(const QDBusMessage &message, const QString &text)
{
    reply(message, message.createErrorReply(failedError, text));
}

bool qtmir::SystemCompositorDBus::handleDisplayMessage(const QDBusMessage &message)
{
    if (message.type() != QDBusMessage::MethodCallMessage)
        return false;

    const QString interface = message.interface();
    const QString member = message.member();

    // Qt answers these itself, with introspect()'s data for ours.
    if (interface == introspectableInterface || interface == peerInterface)
        return false;

    if ((interface == displayInterface || interface.isEmpty())
            && (member == QLatin1String("TurnOn") || member == QLatin1String("TurnOff"))) {
        // Only the instance with the display switches it; a paused Mir
        // would apply the power mode when it resumes.
        if (!owns(displayName)) {
            sendError(message, notActiveError);
            return true;
        }

        // As lomiri-system-compositor: no filter argument means all outputs.
        QString filter = QStringLiteral("all");
        if (message.signature() == QLatin1String("s"))
            filter = message.arguments().constFirst().toString();

        if (member == QLatin1String("TurnOn"))
            m_display.turnOn(outputFilterFromString(filter));
        else
            m_display.turnOff(outputFilterFromString(filter));

        if (message.isReplyRequired()) {
            m_pendingReplies.append(message);
            if (!m_replyTimer->isActive())
                m_replyTimer->start();
        }
        return true;
    }

    if (interface == propertiesInterface && member == QLatin1String("Get")) {
        if (message.signature() != QLatin1String("ss")) {
            sendError(message, QStringLiteral("Invalid arguments"));
            return true;
        }
        const QString propertyInterface = message.arguments().at(0).toString();
        const QString property = message.arguments().at(1).toString();
        if (propertyInterface != displayInterface || property != activeOutputsProperty) {
            reply(message, message.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.InvalidArgs"),
                                                    QStringLiteral("No such property")));
            return true;
        }
        reply(message, message.createReply(
            QVariant::fromValue(QDBusVariant(QVariant::fromValue(m_activeOutputs)))));
        return true;
    }

    if (interface == propertiesInterface && member == QLatin1String("GetAll")) {
        if (message.signature() != QLatin1String("s")) {
            sendError(message, QStringLiteral("Invalid arguments"));
            return true;
        }
        QVariantMap properties;
        if (message.arguments().constFirst().toString() == displayInterface)
            properties.insert(activeOutputsProperty, QVariant::fromValue(m_activeOutputs));
        reply(message, message.createReply(QVariant::fromValue(properties)));
        return true;
    }

    sendError(message, QStringLiteral("Not supported"));
    return true;
}

bool qtmir::SystemCompositorDBus::handleInputMessage(const QDBusMessage &message)
{
    if (message.type() != QDBusMessage::MethodCallMessage)
        return false;

    const QString interface = message.interface();
    if (interface == introspectableInterface || interface == peerInterface)
        return false;

    const QString member = message.member();
    const QString signature = message.signature();
    const QVariant argument = message.arguments().isEmpty() ? QVariant() : message.arguments().constFirst();

    using BoolSetter = void (SystemCompositorInput::*)(bool);
    using DoubleSetter = void (SystemCompositorInput::*)(double);
    using IntSetter = void (SystemCompositorInput::*)(int32_t);

    static const QHash<QString, BoolSetter> boolSetters{
        {QStringLiteral("setTouchpadDisableWhileTyping"), &SystemCompositorInput::setTouchpadDisableWhileTyping},
        {QStringLiteral("setTouchpadTapToClick"), &SystemCompositorInput::setTouchpadTapToClick},
        {QStringLiteral("setTouchpadTwoFingerScroll"), &SystemCompositorInput::setTouchpadTwoFingerScroll},
        {QStringLiteral("setTouchpadDisableWithMouse"), &SystemCompositorInput::setTouchpadDisableWithMouse},
        {QStringLiteral("setMouseNaturalScroll"), &SystemCompositorInput::setMouseNaturalScroll},
        {QStringLiteral("setMouseAcceleration"), &SystemCompositorInput::setMouseAcceleration},
        {QStringLiteral("setTouchpadNaturalScroll"), &SystemCompositorInput::setTouchpadNaturalScroll},
        {QStringLiteral("setTouchpadEdgeScroll"), &SystemCompositorInput::setTouchpadEdgeScroll},
    };
    static const QHash<QString, DoubleSetter> doubleSetters{
        {QStringLiteral("setMouseCursorSpeed"), &SystemCompositorInput::setMouseCursorSpeed},
        {QStringLiteral("setMouseScrollSpeed"), &SystemCompositorInput::setMouseScrollSpeed},
        {QStringLiteral("setTouchpadCursorSpeed"), &SystemCompositorInput::setTouchpadCursorSpeed},
        {QStringLiteral("setTouchpadScrollSpeed"), &SystemCompositorInput::setTouchpadScrollSpeed},
    };
    static const QHash<QString, IntSetter> intSetters{
        {QStringLiteral("setMousePrimaryButton"), &SystemCompositorInput::setMousePrimaryButton},
        {QStringLiteral("setTouchpadPrimaryButton"), &SystemCompositorInput::setTouchpadPrimaryButton},
        {QStringLiteral("setTouchpadSecondaryClick"), &SystemCompositorInput::setTouchpadSecondaryClick},
    };

    if (!owns(inputName)) {
        sendError(message, notActiveError);
        return true;
    }

    if (interface == inputInterface || interface.isEmpty()) {
        if (const auto setter = boolSetters.value(member)) {
            if (signature != QLatin1String("b")) {
                sendError(message, QStringLiteral("Invalid arguments"));
                return true;
            }
            (m_input.*setter)(argument.toBool());
            reply(message, message.createReply());
            return true;
        }
        if (const auto setter = doubleSetters.value(member)) {
            if (signature != QLatin1String("d")) {
                sendError(message, QStringLiteral("Invalid arguments"));
                return true;
            }
            (m_input.*setter)(argument.toDouble());
            reply(message, message.createReply());
            return true;
        }
        if (const auto setter = intSetters.value(member)) {
            if (signature != QLatin1String("i")) {
                sendError(message, QStringLiteral("Invalid arguments"));
                return true;
            }
            (m_input.*setter)(argument.toInt());
            reply(message, message.createReply());
            return true;
        }
    }

    // Lomiri also sends setMouseDoubleClickSpeed and
    // setTouchpadDoubleClickSpeed, which lomiri-system-compositor does not
    // implement either (nor allows in its bus policy).
    sendError(message, QStringLiteral("Not supported"));
    return true;
}

void qtmir::SystemCompositorDBus::powerButton(bool pressed)
{
    if (!owns(powerButtonName))
        return;
    m_connection.send(QDBusMessage::createSignal(powerButtonPath, powerButtonInterface,
                                                 pressed ? QStringLiteral("Press") : QStringLiteral("Release")));
}

void qtmir::SystemCompositorDBus::userActivity(int type)
{
    if (!owns(userActivityName))
        return;
    QDBusMessage signal = QDBusMessage::createSignal(userActivityPath, userActivityInterface,
                                                     QStringLiteral("Activity"));
    signal << type;
    m_connection.send(signal);
}

void qtmir::SystemCompositorDBus::outputsApplied(SystemCompositorActiveOutputs outputs)
{
    m_activeOutputs = outputs;
    emitActiveOutputs();
    flushPendingReplies();
}

void qtmir::SystemCompositorDBus::configurationFailed()
{
    flushPendingReplies();
}

void qtmir::SystemCompositorDBus::emitActiveOutputs()
{
    if (!owns(displayName))
        return;

    QVariantMap changed;
    changed.insert(activeOutputsProperty, QVariant::fromValue(m_activeOutputs));

    QDBusMessage signal = QDBusMessage::createSignal(displayPath, propertiesInterface,
                                                     QStringLiteral("PropertiesChanged"));
    signal << displayInterface << changed << QStringList();
    m_connection.send(signal);
}

void qtmir::SystemCompositorDBus::flushPendingReplies()
{
    if (m_replyTimer)
        m_replyTimer->stop();
    const auto pending = m_pendingReplies;
    m_pendingReplies.clear();
    if (!m_connected)
        return;
    for (const QDBusMessage &message : pending)
        m_connection.send(message.createReply());
}
