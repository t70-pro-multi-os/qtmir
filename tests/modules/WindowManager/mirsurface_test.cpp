/*
 * Copyright (C) 2014-2017 Canonical Ltd.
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

#define MIR_INCLUDE_DEPRECATED_EVENT_HEADER

struct MirEvent {}; // otherwise won't compile otherwise due to incomplete type

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <QLoggingCategory>
#include <QTest>
#include <QSignalSpy>

// src/common
#include "windowmodelnotifier.h"
#include "devicekeys.h"

// the test subject
#include <QtMir/Application/mirsurface.h>

#include <QtMir/Application/timer.h>
#include <QtMir/Application/mirbuffersgtexture.h>

// mirtest
#include <mir/test/doubles/stub_session.h>
#include <mir/test/doubles/stub_surface.h>

// tests/framework
#include "stub_buffer.h"
#include "stub_windowcontroller.h"
#include "mock_renderable.h"

// tests/modules/common
#include <surfaceobserver.h>

// mir
#include <mir/scene/surface_creation_parameters.h>
#include <mir_toolkit/events/input/keyboard_event.h>
#include <mir/version.h>

// miral
#include <miral/window.h>
#include <miral/window_info.h>

using namespace qtmir;

namespace ms = mir::scene;
using StubSurface = mir::test::doubles::StubSurface;
using StubSession = mir::test::doubles::StubSession;

using namespace testing;

struct MockSurface : public StubSurface
{
    MOCK_CONST_METHOD1(buffers_ready_for_compositor, int(void const*));
    MOCK_CONST_METHOD0(visible, bool());
    MOCK_CONST_METHOD0(state, MirWindowState());
    MOCK_CONST_METHOD1(generate_renderables,mir::graphics::RenderableList(mir::compositor::CompositorID id));
};

// A MirBufferSGTexture that keeps the buffer instead of wrapping it in GL state,
// so the texture path can be exercised without a GL context.
struct FakeBufferTexture : MirBufferSGTexture
{
    void setBuffer(const std::shared_ptr<mir::graphics::Buffer>& buffer) override { m_buffer = buffer; }
    void freeBuffer() override { m_buffer.reset(); }
    bool hasBuffer() const override { return m_buffer != nullptr; }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    qint64 comparisonKey() const override { return 1; }
#else
    int textureId() const override { return 1; }
    void bind() override {}
#endif
    QSize textureSize() const override { return QSize(1, 1); }
    bool hasAlphaChannel() const override { return false; }

    std::shared_ptr<mir::graphics::Buffer> buffer() const { return m_buffer; }

private:
    std::shared_ptr<mir::graphics::Buffer> m_buffer;
};

QSGTexture *fakeTextureFactory()
{
    return new FakeBufferTexture;
}

namespace {

std::shared_ptr<NiceMock<mir::graphics::MockRenderable>> makeRenderable(
        mir::geometry::Rectangle const& position,
        std::shared_ptr<mir::graphics::Buffer> const& buffer = std::make_shared<mir::graphics::StubBuffer>())
{
    auto renderable = std::make_shared<NiceMock<mir::graphics::MockRenderable>>();
    ON_CALL(*renderable, screen_position()).WillByDefault(Return(position));
    ON_CALL(*renderable, buffer()).WillByDefault(Return(buffer));
    return renderable;
}

} // namespace

class MirSurfaceTest : public ::testing::Test
{
public:
    MirSurfaceTest()
    {
        // We don't want the logging spam cluttering the test results
        QLoggingCategory::setFilterRules(QStringLiteral("qtmir.surfaces=false"));
    }

    const std::shared_ptr<StubSession> stubSession{std::make_shared<StubSession>()};
    const std::shared_ptr<StubSurface> stubSurface{std::make_shared<StubSurface>()};
};

TEST_F(MirSurfaceTest, UpdateTextureBeforeDraw)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv); // app for deleteLater event

    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);
    auto mockRenderable = std::make_shared<NiceMock<mir::graphics::MockRenderable>>();

    EXPECT_CALL(*mockSurface.get(),buffers_ready_for_compositor(_))
        .WillRepeatedly(Return(1));

    EXPECT_CALL(*mockSurface.get(),generate_renderables(_))
        .WillRepeatedly(Return(mir::graphics::RenderableList{mockRenderable}));

    EXPECT_CALL(*mockRenderable.get(),buffer())
        .WillRepeatedly(Return(std::make_shared<mir::graphics::StubBuffer>()));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);
    surface.setTextureFactory(fakeTextureFactory);
    // Draw once per output, as the frame dropper only cycles outputs it has seen.
    surface.updateTexture((qintptr)123);
    surface.updateTexture((qintptr)124);
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(0, 30, 0)
    surface.surfaceObserver()->frame_posted(NULL, 1, mir::geometry::Size{1,1});
#else
    surface.surfaceObserver()->frame_posted(1, mir::geometry::Size{1,1});
#endif

    QSignalSpy spyFrameDropped(&surface, SIGNAL(frameDropped()));
    QTest::qWait(300);
    ASSERT_TRUE(spyFrameDropped.count() > 0);
}

/*
 * Two compositors (screens) must not see each other's subsurface state. The third
 * update finds its own gate closed and must still return its own subsurfaces.
 */
TEST_F(MirSurfaceTest, SubSurfaceTexturesArePerCompositorId)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv);

    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);

    mir::graphics::RenderableList const renderables123{
        makeRenderable({{0, 0}, {100, 100}}),
        makeRenderable({{10, 20}, {30, 40}})
    };
    mir::graphics::RenderableList const renderables124{
        makeRenderable({{0, 0}, {100, 100}}),
        makeRenderable({{50, 60}, {70, 80}})
    };

    EXPECT_CALL(*mockSurface.get(), generate_renderables(_))
        .WillRepeatedly(Invoke([&](mir::compositor::CompositorID id) {
            return id == (mir::compositor::CompositorID)123 ? renderables123 : renderables124;
        }));

    // One pending frame per compositor, then none: without per-id state the third
    // update would hand back whatever the second one stored.
    std::map<void const*, int> updateCount;
    EXPECT_CALL(*mockSurface.get(), buffers_ready_for_compositor(_))
        .WillRepeatedly(Invoke([&updateCount](void const* id) {
            return updateCount[id]++ == 0 ? 1 : 0;
        }));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);
    surface.setTextureFactory(fakeTextureFactory);

    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    auto const v1 = surface.textures((qintptr)123);
    ASSERT_TRUE(surface.updateTexture((qintptr)124));
    auto const v2 = surface.textures((qintptr)124);
    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    auto const v3 = surface.textures((qintptr)123);

    ASSERT_EQ(2u, v1.size());
    ASSERT_EQ(2u, v2.size());
    ASSERT_EQ(2u, v3.size());

    EXPECT_EQ(QRectF(10, 20, 30, 40), v1[1].extent);
    EXPECT_EQ(QRectF(50, 60, 70, 80), v2[1].extent);
    EXPECT_EQ(QRectF(10, 20, 30, 40), v3[1].extent);
    EXPECT_NE(v1[1].texture.data(), v2[1].texture.data());
    EXPECT_EQ(v1[1].texture.data(), v3[1].texture.data());
}

/*
 * updateTexture() creates this output's textures and must leave them alive for the
 * separate textures() call that follows. Nothing outside holds a reference before
 * the first frame.
 */
TEST_F(MirSurfaceTest, FirstUpdateSurvivesUntilTexturesIsCalled)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv);

    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);

    EXPECT_CALL(*mockSurface.get(), generate_renderables(_))
        .WillRepeatedly(Return(mir::graphics::RenderableList{
            makeRenderable({{0, 0}, {100, 100}}),
            makeRenderable({{10, 20}, {30, 40}})
        }));
    EXPECT_CALL(*mockSurface.get(), buffers_ready_for_compositor(_))
        .WillRepeatedly(Return(1));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);
    surface.setTextureFactory(fakeTextureFactory);

    ASSERT_TRUE(surface.updateTexture((qintptr)123));

    auto const v = surface.textures((qintptr)123);
    ASSERT_EQ(2u, v.size());
    EXPECT_EQ(QRectF(10, 20, 30, 40), v[1].extent);
}

/*
 * A subsurface slot keeps its texture between frames and just swaps the buffer.
 */
TEST_F(MirSurfaceTest, SubSurfaceTexturesAreReusedAcrossFrames)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv);

    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);

    auto const bufferA = std::make_shared<mir::graphics::StubBuffer>();
    auto const bufferB = std::make_shared<mir::graphics::StubBuffer>();

    auto primaryRenderable = makeRenderable({{0, 0}, {100, 100}});
    auto subRenderable = makeRenderable({{10, 20}, {30, 40}});
    EXPECT_CALL(*subRenderable, buffer())
        .WillOnce(Return(bufferA))
        .WillRepeatedly(Return(bufferB));

    EXPECT_CALL(*mockSurface.get(), generate_renderables(_))
        .WillRepeatedly(Return(mir::graphics::RenderableList{primaryRenderable, subRenderable}));

    EXPECT_CALL(*mockSurface.get(), buffers_ready_for_compositor(_))
        .WillRepeatedly(Return(1));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);
    surface.setTextureFactory(fakeTextureFactory);

    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    auto const v1 = surface.textures((qintptr)123);
    ASSERT_EQ(2u, v1.size());
    auto *sub = dynamic_cast<FakeBufferTexture*>(v1[1].texture.data());
    ASSERT_NE(nullptr, sub);
    EXPECT_EQ(bufferA, sub->buffer());

    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    auto const v2 = surface.textures((qintptr)123);
    ASSERT_EQ(2u, v2.size());
    ASSERT_EQ(v1[1].texture.data(), v2[1].texture.data());
    EXPECT_EQ(bufferB, sub->buffer());
}

/*
 * A vanished subsurface drops its slot, even though no new primary buffer arrived.
 */
TEST_F(MirSurfaceTest, SubSurfaceSlotsShrinkWithRenderables)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv);

    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);

    mir::graphics::RenderableList renderables{
        makeRenderable({{0, 0}, {100, 100}}),
        makeRenderable({{10, 20}, {30, 40}}),
        makeRenderable({{50, 60}, {70, 80}})
    };

    EXPECT_CALL(*mockSurface.get(), generate_renderables(_))
        .WillRepeatedly(Invoke([&renderables](mir::compositor::CompositorID) { return renderables; }));

    std::map<void const*, int> updateCount;
    EXPECT_CALL(*mockSurface.get(), buffers_ready_for_compositor(_))
        .WillRepeatedly(Invoke([&updateCount](void const* id) {
            return updateCount[id]++ == 0 ? 1 : 0;
        }));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);
    surface.setTextureFactory(fakeTextureFactory);

    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    ASSERT_EQ(3u, surface.textures((qintptr)123).size());

    renderables.resize(1);
    ASSERT_TRUE(surface.updateTexture((qintptr)123));
    auto const v2 = surface.textures((qintptr)123);

    EXPECT_EQ(1u, v2.size());
}

/*
 * Test that MirSurface.visible is recalculated after the client swaps the first frame.
 * A surface is not considered visible unless it has a non-hidden & non-minimized state, and
 * it has drawn at least one frame.
 */
TEST_F(MirSurfaceTest, EnsureVisiblePropertyRecalculatedAfterFrameSwap)
{
    auto mockSurface = std::make_shared<NiceMock<MockSurface>>();
    miral::Window mockWindow(stubSession, mockSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);

    EXPECT_CALL(*mockSurface.get(),state())
        .WillRepeatedly(Return(mir_window_state_maximized));
    EXPECT_CALL(*mockSurface.get(),visible())
        .WillOnce(Return(false));

    qtmir::MirSurface surface(mockWindowInfo, nullptr);

    EXPECT_FALSE(surface.visible());

    EXPECT_CALL(*mockSurface.get(),visible())
        .WillOnce(Return(true));

    surface.setReady();
    EXPECT_TRUE(surface.visible());
}

/*
 * Test that a surface whose client fails to comply with a close request will eventually comply.
 */
struct MockWindowModelController : public StubWindowModelController
{
    MOCK_METHOD1(requestClose, void(const miral::Window &));
};

TEST_F(MirSurfaceTest, failedSurfaceCloseEventuallyDestroysSurface)
{
    int argc = 0;
    char* argv[0];
    QCoreApplication qtApp(argc, argv); // app for deleteLater event

    miral::Window mockWindow(stubSession, stubSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);
    MockWindowModelController controller;

    qtmir::MirSurface surface(mockWindowInfo, &controller);

    bool surfaceDeleted = false;
    QObject::connect(&surface, &QObject::destroyed, &surface, [&surfaceDeleted](){ surfaceDeleted = true; });

    QSharedPointer<FakeTimeSource> fakeTimeSource(new FakeTimeSource);
    QPointer<FakeTimer> fakeTimer(new FakeTimer(fakeTimeSource));
    surface.setCloseTimer(fakeTimer.data()); // surface takes ownership of the timer

    qintptr view = (qintptr)1;
    surface.registerView(view);

    EXPECT_CALL(controller, requestClose(_))
        .Times(1);

    surface.close();

    if (fakeTimer->isRunning()) {
        // Simulate that closeTimer has timed out.
        fakeTimeSource->m_msecsSinceReference = fakeTimer->nextTimeoutTime() + 1;
        fakeTimer->update();
    }

    // clean up
    surface.setLive(false);
    surface.unregisterView(view);
}

/*
 * The rule for keys that reach a surface through Qt (devicekeys.h), for both
 * kinds of Mir: while Mir gives the keys from devices to the client itself,
 * only the keys that the shell makes (Qt timestamp 0) go on; otherwise every
 * key does.
 */
TEST(DeviceKeysTest, keysThatGoOnToTheClient)
{
    EXPECT_TRUE(qtmir::keyGoesToClient(true, 0));
    EXPECT_FALSE(qtmir::keyGoesToClient(true, 1));
    EXPECT_FALSE(qtmir::keyGoesToClient(true, 1234));
    EXPECT_TRUE(qtmir::keyGoesToClient(false, 0));
    EXPECT_TRUE(qtmir::keyGoesToClient(false, 1234));
}

/*
 * Test that MirSurface hands its client the keys of that rule, as Mir patch
 * 3004 takes a shell key: no input device, a press and then its release, the
 * key's scan code. This directory is built against Mir 1 only
 * (tests/modules/CMakeLists.txt), so the branch below for a Mir that delivers
 * the keys from devices itself runs only once it is built with WITH_MIR2.
 */
struct KeyRecordingController : public StubWindowModelController
{
    struct Key { MirInputDeviceId device; MirKeyboardAction action; int scanCode; };
    std::vector<Key> keys;
    int activations{0};

    void deliverKeyboardEvent(const miral::Window &, const MirKeyboardEvent *event) override
    {
        keys.push_back({mir_input_event_get_device_id(mir_keyboard_event_input_event(event)),
                        mir_keyboard_event_action(event),
                        mir_keyboard_event_scan_code(event)});
    }
    void activate(const miral::Window &) override { activations++; }
};

namespace {
void sendKey(qtmir::MirSurface &surface, QEvent::Type type, Qt::Key key, quint32 scanCode, quint32 keysym,
             ulong timestamp, bool autoRepeat = false)
{
    QKeyEvent event(type, key, Qt::NoModifier, scanCode, keysym, 0, QString(), autoRepeat);
    event.setTimestamp(timestamp);
    if (type == QEvent::KeyPress)
        surface.keyPressEvent(&event);
    else
        surface.keyReleaseEvent(&event);
}
} // namespace

TEST_F(MirSurfaceTest, onlyKeysTheShellMakesGoThroughQtToTheClient)
{
    miral::Window mockWindow(stubSession, stubSurface);
    ms::SurfaceCreationParameters spec;
    miral::WindowInfo mockWindowInfo(mockWindow, spec);
    KeyRecordingController controller;

    qtmir::MirSurface surface(mockWindowInfo, &controller);

    // A key from an input device: QtEventFeeder gave it a timestamp. Pressed,
    // repeated, released.
    sendKey(surface, QEvent::KeyPress, Qt::Key_A, 30 /* KEY_A */, 0x61 /* XKB_KEY_a */, 1234);
    sendKey(surface, QEvent::KeyPress, Qt::Key_A, 30, 0x61, 1300, true);
    sendKey(surface, QEvent::KeyRelease, Qt::Key_A, 30, 0x61, 1350);
    if (qtmir::mirDeliversDeviceKeys()) {
        EXPECT_TRUE(controller.keys.empty());
        // The press brings Mir's focus to the window, as handing it over would.
        EXPECT_EQ(controller.activations, 1);
    } else {
        ASSERT_EQ(controller.keys.size(), 3u);
        EXPECT_EQ(controller.keys[0].action, mir_keyboard_action_down);
        EXPECT_EQ(controller.keys[1].action, mir_keyboard_action_repeat);
        EXPECT_EQ(controller.keys[2].action, mir_keyboard_action_up);
        EXPECT_EQ(controller.activations, 0);
    }
    controller.keys.clear();
    controller.activations = 0;

    // A key the shell makes, as InputEventGenerator::sendKeyTo() does: no
    // timestamp. Its press and its release go on, without an input device,
    // which is what Mir patch 3004 takes.
    sendKey(surface, QEvent::KeyPress, Qt::Key_Back, 158 /* KEY_BACK */, 0x1008ff26 /* XKB_KEY_XF86Back */, 0);
    sendKey(surface, QEvent::KeyRelease, Qt::Key_Back, 158, 0x1008ff26, 0);
    ASSERT_EQ(controller.keys.size(), 2u);
    EXPECT_EQ(controller.keys[0].device, 0);
    EXPECT_EQ(controller.keys[0].action, mir_keyboard_action_down);
    EXPECT_EQ(controller.keys[0].scanCode, 158);
    EXPECT_EQ(controller.keys[1].device, 0);
    EXPECT_EQ(controller.keys[1].action, mir_keyboard_action_up);
    EXPECT_EQ(controller.keys[1].scanCode, 158);
    EXPECT_EQ(controller.activations, 0);
}
