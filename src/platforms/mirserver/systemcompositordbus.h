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

#ifndef QTMIR_SYSTEMCOMPOSITORDBUS_H
#define QTMIR_SYSTEMCOMPOSITORDBUS_H

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QStringList>

class QTimer;
class QDBusVirtualObject;

namespace qtmir
{
class SystemCompositorInput;

enum class SystemCompositorOutputFilter { all, internal, external };

// lomiri-system-compositor's ActiveOutputs property, (ii): powered-on
// outputs that are built in and that are external (repowerd keeps the
// screen on while an external one is active).
struct SystemCompositorActiveOutputs
{
    int internal{0};
    int external{0};
};

// The display side, implemented on Mir's objects; called on the D-Bus thread.
class SystemCompositorDisplayControl
{
public:
    virtual ~SystemCompositorDisplayControl() = default;
    virtual void turnOn(SystemCompositorOutputFilter filter) = 0;
    virtual void turnOff(SystemCompositorOutputFilter filter) = 0;
};

/*
 * The system bus services lomiri-system-compositor provides, for when
 * Lomiri's Mir server owns the display itself:
 *   com.lomiri.SystemCompositor.Display       TurnOn(s), TurnOff(s), ActiveOutputs
 *   com.lomiri.SystemCompositor.PowerButton   Press, Release signals
 *   com.lomiri.SystemCompositor.UserActivity  Activity(i) signal
 *   com.lomiri.SystemCompositor.Input         the pointer and touchpad settings
 * with the object paths, replies and errors of lomiri-system-compositor's
 * (src/lsc_*.cpp), which repowerd's Lsc* adapters and Lomiri's
 * AccountsService plugin talk to.
 *
 * Lives on a thread of its own with its own system bus connection, so
 * neither Qt's GUI thread nor Mir's input thread waits for D-Bus; Mir's side
 * calls the slots through queued invocations.
 */
class SystemCompositorDBus : public QObject
{
    Q_OBJECT
public:
    SystemCompositorDBus(SystemCompositorDisplayControl &display,
                         SystemCompositorInput &input,
                         SystemCompositorActiveOutputs initialOutputs);
    ~SystemCompositorDBus() override;

    // Called by the virtual objects, on this object's thread.
    bool handleDisplayMessage(const QDBusMessage &message);
    bool handleInputMessage(const QDBusMessage &message);

public Q_SLOTS:
    void start();
    void stop();

    void powerButton(bool pressed);
    void userActivity(int type);
    // A display configuration was applied (also the first one, from start).
    void outputsApplied(qtmir::SystemCompositorActiveOutputs outputs);
    void configurationFailed();

private:
    void reply(const QDBusMessage &message, const QDBusMessage &reply);
    void sendError(const QDBusMessage &message, const QString &text);
    void emitActiveOutputs();
    void flushPendingReplies();
    bool owns(const QString &name) const;

    SystemCompositorDisplayControl &m_display;
    SystemCompositorInput &m_input;
    SystemCompositorActiveOutputs m_activeOutputs;

    QDBusConnection m_connection;
    bool m_connected{false};
    QStringList m_ownedNames;
    QStringList m_objectPaths;
    QDBusVirtualObject *m_displayObject{nullptr};
    QDBusVirtualObject *m_inputObject{nullptr};

    // TurnOn and TurnOff are answered once Mir has applied the new power
    // mode (repowerd waits up to a second for TurnOn), or after this long.
    QList<QDBusMessage> m_pendingReplies;
    QTimer *m_replyTimer{nullptr};
};

QDBusArgument &operator<<(QDBusArgument &argument, const SystemCompositorActiveOutputs &outputs);
const QDBusArgument &operator>>(const QDBusArgument &argument, SystemCompositorActiveOutputs &outputs);

} // namespace qtmir

Q_DECLARE_METATYPE(qtmir::SystemCompositorActiveOutputs)

#endif // QTMIR_SYSTEMCOMPOSITORDBUS_H
