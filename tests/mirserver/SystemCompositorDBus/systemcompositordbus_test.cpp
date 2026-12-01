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

/*
 * Which instance has the system compositor services' bus names, on a private
 * bus: instances of SystemCompositorDBus as the Lomiri greeter and a user's
 * session would run them (each with a bus connection of its own), a stand-in
 * for the display, and setActive() in the place of Mir's pause and resume.
 */

#include <systemcompositordbus.h>
#include <systemcompositorinput.h>

#include <libqtdbustest/DBusTestRunner.h>

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusReply>
#include <QElapsedTimer>
#include <QStringList>
#include <QThread>

#include <gtest/gtest.h>

#include <functional>
#include <memory>

namespace
{
const QString displayName = QStringLiteral("com.lomiri.SystemCompositor.Display");
const QString displayPath = QStringLiteral("/com/lomiri/SystemCompositor/Display");
const QString inputName = QStringLiteral("com.lomiri.SystemCompositor.Input");
const QString inputPath = QStringLiteral("/com/lomiri/SystemCompositor/Input");
const QString powerButtonName = QStringLiteral("com.lomiri.SystemCompositor.PowerButton");
const QString powerButtonPath = QStringLiteral("/com/lomiri/SystemCompositor/PowerButton");
const QString userActivityName = QStringLiteral("com.lomiri.SystemCompositor.UserActivity");
const QString userActivityPath = QStringLiteral("/com/lomiri/SystemCompositor/UserActivity");
const QString propertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");
const QStringList allNames{displayName, inputName, powerButtonName, userActivityName};

const QString clientConnectionName = QStringLiteral("systemcompositordbus-test-client");

// Lets the instances, which live on this thread, and the bus work.
bool eventually(const std::function<bool()> &condition, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    return true;
}

void settle(int ms = 300)
{
    eventually([] { return false; }, ms);
}

struct FakeDisplay : qtmir::SystemCompositorDisplayControl
{
    void turnOn(qtmir::SystemCompositorOutputFilter) override { ++turnedOn; }
    void turnOff(qtmir::SystemCompositorOutputFilter) override { ++turnedOff; }

    int turnedOn{0};
    int turnedOff{0};
};

// One Lomiri's services: started as its Mir server starts them, stopped with it.
struct Instance
{
    Instance()
        : service(display, input, qtmir::SystemCompositorActiveOutputs{1, 0})
    {
        service.start();
    }

    ~Instance()
    {
        service.stop();
    }

    bool hasAllNames() const
    {
        const QStringList owned = service.ownedNames();
        for (const QString &name : allNames) {
            if (!owned.contains(name))
                return false;
        }
        return owned.size() == allNames.size();
    }

    bool hasNoNames() const
    {
        return service.ownedNames().isEmpty();
    }

    FakeDisplay display;
    qtmir::SystemCompositorInput input;
    qtmir::SystemCompositorDBus service;
};
} // namespace

// What a client on the bus (repowerd) receives, from any sender.
class SignalRecorder : public QObject
{
    Q_OBJECT
public:
    QStringList powerButtonSenders;
    QStringList activitySenders;
    QStringList outputsSenders;

public Q_SLOTS:
    void powerButton(const QDBusMessage &message) { powerButtonSenders.append(message.service()); }
    void activity(const QDBusMessage &message) { activitySenders.append(message.service()); }
    void outputs(const QDBusMessage &message) { outputsSenders.append(message.service()); }
};

class SystemCompositorDBusTest : public ::testing::Test
{
protected:
    SystemCompositorDBusTest()
        : client(QDBusConnection::connectToBus(dbus.systemBus(), clientConnectionName))
    {
        // The instances' bus, instead of the system bus
        qputenv("QTMIR_SYSTEM_COMPOSITOR_BUS", dbus.systemBus().toUtf8());

        client.connect(QString(), powerButtonPath, powerButtonName, QStringLiteral("Press"),
                       &recorder, SLOT(powerButton(QDBusMessage)));
        client.connect(QString(), userActivityPath, userActivityName, QStringLiteral("Activity"),
                       &recorder, SLOT(activity(QDBusMessage)));
        client.connect(QString(), displayPath, propertiesInterface, QStringLiteral("PropertiesChanged"),
                       &recorder, SLOT(outputs(QDBusMessage)));
    }

    ~SystemCompositorDBusTest() override
    {
        QDBusConnection::disconnectFromBus(clientConnectionName);
        qunsetenv("QTMIR_SYSTEM_COMPOSITOR_BUS");
    }

    // The unique name of the connection that has the name, empty for none
    QString owner(const QString &name)
    {
        const QDBusReply<QString> reply = client.interface()->serviceOwner(name);
        return reply.isValid() ? reply.value() : QString();
    }

    bool noOwners()
    {
        for (const QString &name : allNames) {
            if (!owner(name).isEmpty())
                return false;
        }
        return true;
    }

    bool ownerOfAll(const QString &connection)
    {
        for (const QString &name : allNames) {
            if (owner(name) != connection)
                return false;
        }
        return true;
    }

    // A TurnOff as repowerd sends it; true when it was answered without an error.
    bool turnOff(const QString &destination)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(destination, displayPath, displayName,
                                                           QStringLiteral("TurnOff"));
        call << QStringLiteral("all");
        const QDBusPendingCall pending = client.asyncCall(call);
        EXPECT_TRUE(eventually([&pending] { return pending.isFinished(); }));
        return !pending.isError();
    }

    // Natural scrolling as Lomiri sets it; true when it was answered without an error.
    bool setMouseNaturalScroll(const QString &destination)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(destination, inputPath, inputName,
                                                           QStringLiteral("setMouseNaturalScroll"));
        call << true;
        const QDBusPendingCall pending = client.asyncCall(call);
        EXPECT_TRUE(eventually([&pending] { return pending.isFinished(); }));
        return !pending.isError();
    }

    QtDBusTest::DBusTestRunner dbus;
    QDBusConnection client;
    SignalRecorder recorder;
};

TEST_F(SystemCompositorDBusTest, TakesTheNamesWhenItStarts)
{
    Instance session;

    ASSERT_TRUE(eventually([&] { return session.hasAllNames(); }));
    const QString sessionConnection = owner(displayName);
    EXPECT_FALSE(sessionConnection.isEmpty());
    EXPECT_TRUE(ownerOfAll(sessionConnection));

    // The outputs are announced by the instance that has the display name.
    EXPECT_TRUE(eventually([&] { return recorder.outputsSenders == QStringList{sessionConnection}; }));

    session.service.powerButton(true);
    session.service.userActivity(0);
    EXPECT_TRUE(eventually([&] {
        return recorder.powerButtonSenders == QStringList{sessionConnection}
            && recorder.activitySenders == QStringList{sessionConnection};
    }));

    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, session.display.turnedOff);
    EXPECT_TRUE(setMouseNaturalScroll(inputName));
}

// A call that the bus routes to the instance by a name arrives after that
// name's NameAcquired, however soon it is sent.
TEST_F(SystemCompositorDBusTest, AnswersCallsAsSoonAsItHasTheNames)
{
    Instance session;

    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, session.display.turnedOff);
    EXPECT_TRUE(setMouseNaturalScroll(inputName));

    // The same after a pause and a resume in quick succession.
    session.service.setActive(false);
    session.service.setActive(true);
    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(2, session.display.turnedOff);
    EXPECT_TRUE(setMouseNaturalScroll(inputName));
    EXPECT_TRUE(session.hasAllNames());
}

TEST_F(SystemCompositorDBusTest, ReleasesTheNamesWhenItStops)
{
    {
        Instance session;
        ASSERT_TRUE(eventually([&] { return session.hasAllNames(); }));
    }
    EXPECT_TRUE(eventually([&] { return noOwners(); }));
}

// A greeter that is slow to stop still has the names when the user's session
// starts on its own VT.
TEST_F(SystemCompositorDBusTest, ALaterInstanceTakesTheNamesOver)
{
    Instance greeter;
    ASSERT_TRUE(eventually([&] { return greeter.hasAllNames(); }));
    const QString greeterConnection = owner(displayName);

    auto session = std::make_unique<Instance>();
    ASSERT_TRUE(eventually([&] { return session->hasAllNames() && greeter.hasNoNames(); }));
    const QString sessionConnection = owner(displayName);
    EXPECT_TRUE(greeterConnection != sessionConnection);
    EXPECT_TRUE(ownerOfAll(sessionConnection));
    EXPECT_TRUE(eventually([&] { return recorder.outputsSenders.contains(sessionConnection); }));

    // Only the new owner switches the display and sends the signals.
    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, session->display.turnedOff);
    EXPECT_EQ(0, greeter.display.turnedOff);

    recorder.powerButtonSenders.clear();
    recorder.activitySenders.clear();
    greeter.service.powerButton(true);
    greeter.service.userActivity(1);
    session->service.powerButton(true);
    session->service.userActivity(1);
    EXPECT_TRUE(eventually([&] {
        return !recorder.powerButtonSenders.isEmpty() && !recorder.activitySenders.isEmpty();
    }));
    settle();
    EXPECT_TRUE(recorder.powerButtonSenders == QStringList{sessionConnection});
    EXPECT_TRUE(recorder.activitySenders == QStringList{sessionConnection});

    // A call that still reaches the old owner is refused, not acted on.
    EXPECT_FALSE(turnOff(greeterConnection));
    EXPECT_EQ(0, greeter.display.turnedOff);
    EXPECT_FALSE(setMouseNaturalScroll(greeterConnection));

    // The old owner does not get the names back when it hears that it is
    // paused, nor when the new owner goes away.
    greeter.service.setActive(false);
    settle();
    EXPECT_TRUE(ownerOfAll(sessionConnection));
    EXPECT_TRUE(session->hasAllNames());

    session.reset();
    EXPECT_TRUE(eventually([&] { return noOwners(); }));
    settle();
    EXPECT_TRUE(noOwners());
    EXPECT_TRUE(greeter.hasNoNames());
}

TEST_F(SystemCompositorDBusTest, ReleasesTheNamesWhilePausedAndTakesThemAgain)
{
    Instance session;
    ASSERT_TRUE(eventually([&] { return session.hasAllNames(); }));
    const QString sessionConnection = owner(displayName);
    ASSERT_TRUE(eventually([&] { return recorder.outputsSenders.size() == 1; }));

    // Mir paused: the seat switched to another session.
    session.service.setActive(false);
    EXPECT_TRUE(eventually([&] { return session.hasNoNames(); }));
    EXPECT_TRUE(noOwners());

    session.service.powerButton(true);
    session.service.userActivity(0);
    session.service.outputsApplied(qtmir::SystemCompositorActiveOutputs{0, 0});
    EXPECT_FALSE(turnOff(sessionConnection));
    EXPECT_EQ(0, session.display.turnedOff);
    settle();
    EXPECT_TRUE(recorder.powerButtonSenders.isEmpty());
    EXPECT_TRUE(recorder.activitySenders.isEmpty());
    EXPECT_EQ(1, recorder.outputsSenders.size());

    // Mir resumed
    session.service.setActive(true);
    EXPECT_TRUE(eventually([&] { return session.hasAllNames(); }));
    EXPECT_TRUE(ownerOfAll(sessionConnection));
    // and the outputs are announced again
    EXPECT_TRUE(eventually([&] { return recorder.outputsSenders.size() == 2; }));

    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, session.display.turnedOff);
}

// A greeter that stays (on its VT, paused) while the user's session runs,
// and the seat switching between the two.
TEST_F(SystemCompositorDBusTest, TheNamesFollowTheActiveSession)
{
    Instance greeter;
    ASSERT_TRUE(eventually([&] { return greeter.hasAllNames(); }));
    const QString greeterConnection = owner(displayName);

    // Login: the seat switches to the session's VT, the greeter's Mir pauses,
    // then the session's Lomiri starts.
    greeter.service.setActive(false);
    ASSERT_TRUE(eventually([&] { return greeter.hasNoNames() && noOwners(); }));
    Instance session;
    ASSERT_TRUE(eventually([&] { return session.hasAllNames(); }));
    const QString sessionConnection = owner(displayName);
    EXPECT_TRUE(ownerOfAll(sessionConnection));

    // Back to the greeter: the session pauses, then the greeter resumes.
    session.service.setActive(false);
    greeter.service.setActive(true);
    EXPECT_TRUE(eventually([&] { return greeter.hasAllNames() && session.hasNoNames(); }));
    EXPECT_TRUE(ownerOfAll(greeterConnection));
    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, greeter.display.turnedOff);
    EXPECT_EQ(0, session.display.turnedOff);

    // And to the session again, which hears of its resume before the greeter
    // hears of its pause.
    session.service.setActive(true);
    EXPECT_TRUE(eventually([&] { return session.hasAllNames() && greeter.hasNoNames(); }));
    greeter.service.setActive(false);
    settle();
    EXPECT_TRUE(ownerOfAll(sessionConnection));
    EXPECT_TRUE(session.hasAllNames());
    EXPECT_TRUE(greeter.hasNoNames());

    // A pause and a resume in quick succession end with the names held.
    session.service.setActive(false);
    session.service.setActive(true);
    settle();
    EXPECT_TRUE(session.hasAllNames());
    EXPECT_TRUE(ownerOfAll(sessionConnection));
}

// Mir resumes without having reported a pause when the pause failed half-way,
// or when its session was not in the foreground as it started.
TEST_F(SystemCompositorDBusTest, AResumeTakesTheNamesAlsoWithoutAPause)
{
    Instance greeter;
    ASSERT_TRUE(eventually([&] { return greeter.hasAllNames(); }));
    const QString greeterConnection = owner(displayName);

    Instance session;
    ASSERT_TRUE(eventually([&] { return session.hasAllNames() && greeter.hasNoNames(); }));

    session.service.setActive(false);
    greeter.service.setActive(true);
    EXPECT_TRUE(eventually([&] { return greeter.hasAllNames() && session.hasNoNames(); }));
    EXPECT_TRUE(ownerOfAll(greeterConnection));
    EXPECT_TRUE(turnOff(displayName));
    EXPECT_EQ(1, greeter.display.turnedOff);
    EXPECT_EQ(0, session.display.turnedOff);
}

// lomiri-system-compositor takes its names without allowing a replacement.
TEST_F(SystemCompositorDBusTest, LeavesANameToAnOwnerThatKeepsIt)
{
    const QDBusReply<QDBusConnectionInterface::RegisterServiceReply> registration =
        client.interface()->registerService(displayName,
                                            QDBusConnectionInterface::DontQueueService,
                                            QDBusConnectionInterface::DontAllowReplacement);
    ASSERT_TRUE(registration.isValid());
    ASSERT_EQ(QDBusConnectionInterface::ServiceRegistered, registration.value());

    Instance session;
    ASSERT_TRUE(eventually([&] { return session.service.ownedNames().size() == allNames.size() - 1; }));
    settle();
    EXPECT_FALSE(session.service.ownedNames().contains(displayName));
    EXPECT_TRUE(owner(displayName) == client.baseService());

    // Nor is it queued for the name.
    client.interface()->unregisterService(displayName);
    settle();
    EXPECT_TRUE(owner(displayName).isEmpty());
    EXPECT_FALSE(session.service.ownedNames().contains(displayName));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

#include "systemcompositordbus_test.moc"
