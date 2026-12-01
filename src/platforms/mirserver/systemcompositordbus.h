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
 *
 * Who has the names: with a display manager's local seat every Lomiri (the
 * greeter as lightdm, each user's session) runs a Mir server of its own on a
 * VT of its own, and only the one in the seat's active session drives the
 * display and reads the input devices. That one answers repowerd:
 *  - an instance asks for the names when its Mir server starts and when it
 *    resumes, and takes them over from an instance that still has them (a
 *    greeter that is slow to stop, a session that is still shutting down);
 *    it lets the next one take them the same way;
 *  - it gives them up when its Mir server pauses (the seat switched to
 *    another session) and when it stops;
 *  - it is not queued behind an owner that keeps its names
 *    (lomiri-system-compositor, in a nested session): the names go to the
 *    instance that takes the display, never to one that only waited.
 * The bus tells the connection each name it gains and loses (NameAcquired,
 * NameLost); the names held are tracked from that alone, in the order of the
 * bus' messages, so a take-over by another instance is seen as well, and the
 * objects act (signals, TurnOn, TurnOff, the input settings) only while the
 * instance is active and holds the name.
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

    // The names this connection holds, as the bus' NameAcquired and
    // NameLost last said.
    QStringList ownedNames() const { return m_ownedNames; }

public Q_SLOTS:
    void start();
    void stop();

    // Mir paused (false) or resumed (true): whether this instance's Mir
    // server drives the display. It does from the start.
    void setActive(bool active);

    void powerButton(bool pressed);
    void userActivity(int type);
    // A display configuration was applied (also the first one, from start).
    void outputsApplied(qtmir::SystemCompositorActiveOutputs outputs);
    void configurationFailed();

private Q_SLOTS:
    // org.freedesktop.DBus's NameAcquired and NameLost for this connection
    void nameAcquired(const QString &name);
    void nameLost(const QString &name);

private:
    void reply(const QDBusMessage &message, const QDBusMessage &reply);
    void sendError(const QDBusMessage &message, const QString &text);
    void emitActiveOutputs();
    void flushPendingReplies();
    void requestNames();
    void releaseNames();
    bool owns(const QString &name) const;

    SystemCompositorDisplayControl &m_display;
    SystemCompositorInput &m_input;
    SystemCompositorActiveOutputs m_activeOutputs;

    QString m_connectionName;
    QDBusConnection m_connection;
    bool m_connected{false};
    bool m_active{true};
    // Held, as NameAcquired and NameLost say
    QStringList m_ownedNames;
    // Released by this instance, one entry for each NameLost still to come
    QStringList m_releasedNames;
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
