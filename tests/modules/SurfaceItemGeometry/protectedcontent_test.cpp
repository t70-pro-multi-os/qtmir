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
 * What MirSurfaceItem draws for protected client buffers (a secure video
 * decoder's output), rendered for real with Qt's scene graph into a
 * framebuffer object with alpha, and what it offers the window's sink.
 *
 * Needs a display to make a GLES context on; any will do, as nothing is
 * shown: xvfb-run with Mesa's software renderer (LIBGL_ALWAYS_SOFTWARE=1,
 * QT_QPA_PLATFORM=xcb, QT_XCB_GL_INTEGRATION=xcb_egl). Without a display the
 * program says so and passes; without a context every test is skipped.
 */

#include <gtest/gtest.h>

#include <QtMir/Application/mirsurfaceitem.h>
#include <QtMir/Application/mirbuffersgtexture.h>
#include "fake_mirsurface.h"

#include <mir/graphics/buffer.h>
#include <mir/graphics/platform.h>
#include <mir/graphics/texture.h>
#include <mir/renderer/sw/pixel_source.h>

#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <private/qquickrectangle_p.h>

#include <cstdio>
#include <memory>
#include <stdexcept>

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)

namespace mg = mir::graphics;
using namespace qtmir;

namespace {

// A protected buffer as Mir gives one: nothing to sample, only to hand on
class ProtectedBuffer : public mg::Buffer, public mg::NativeBufferBase, public mg::ClientBufferPassthrough
{
public:
    explicit ProtectedBuffer(QSize size) : m_size(size) {}

    auto id() const -> mg::BufferID override { return mg::BufferID{1}; }
    auto size() const -> mir::geometry::Size override { return {m_size.width(), m_size.height()}; }
    auto pixel_format() const -> MirPixelFormat override { return mir_pixel_format_xrgb_8888; }
    auto native_buffer_base() -> mg::NativeBufferBase* override { return this; }
    auto map_readable() const -> std::unique_ptr<mir::renderer::software::Mapping<std::byte const>> override
    {
        ADD_FAILURE() << "a protected buffer was read";
        throw std::logic_error{"protected"};
    }

    auto can_pass_through() const -> bool override { return passable; }
    auto description() const -> Description const& override { throw std::logic_error{"not gralloc"}; }
    auto is_protected() const -> bool override { return true; }
    void consumed() override { ++consumedCount; }

    bool passable{true};
    int consumedCount{0};

private:
    QSize const m_size;
};

// Mir has no texture for a protected buffer; it must not be needed
class NoTextures : public mg::GLRenderingProvider
{
public:
    auto as_texture(std::shared_ptr<mg::Buffer>) -> std::shared_ptr<mg::gl::Texture> override
    {
        ++asked;
        return nullptr;
    }
    auto surface_for_sink(mg::DisplaySink&, mg::GLConfig const&) -> std::unique_ptr<mg::gl::OutputSurface> override
    {
        throw std::logic_error{"not a display"};
    }
    auto suitability_for_display(mg::DisplaySink&) -> mg::probe::Result override { return mg::probe::unsupported; }
    auto suitability_for_allocator(std::shared_ptr<mg::GraphicBufferAllocator> const&) -> mg::probe::Result override
    {
        return mg::probe::unsupported;
    }
    auto make_framebuffer_provider(mg::DisplaySink&) -> std::unique_ptr<FramebufferProvider> override
    {
        return nullptr;
    }

    int asked{0};
};

class OneTextureSurface : public FakeMirSurface
{
public:
    bool updateTexture(qintptr) override { return !slots.empty(); }
    SubSurfaceTextures textures(qintptr) const override { return slots; }
    unsigned int currentFrameNumber(qintptr) const override { return frame; }

    SubSurfaceTextures slots;
    unsigned int frame{1};
};

QSize const windowSize{320, 240};
QColor const background{0, 0, 255};

class ProtectedContent : public ::testing::Test
{
protected:
    void SetUp() override
    {
        QSurfaceFormat format;
        format.setRenderableType(QSurfaceFormat::OpenGLES);
        format.setVersion(2, 0);
        format.setAlphaBufferSize(8);
        format.setDepthBufferSize(24);
        format.setStencilBufferSize(8);
        context.setFormat(format);
        if (!context.create())
            GTEST_SKIP() << "no GLES context here";
        surface.setFormat(context.format());
        surface.create();
        if (!surface.isValid() || !context.makeCurrent(&surface))
            GTEST_SKIP() << "no offscreen GL surface here";

        control.reset(new QQuickRenderControl);
        window.reset(new QQuickWindow(control.data()));
        window->setColor(background);
        window->setGeometry(0, 0, windowSize.width(), windowSize.height());
        window->contentItem()->setSize(windowSize);
        control->initialize(&context);
        QOpenGLFramebufferObjectFormat fboFormat;
        fboFormat.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        fboFormat.setInternalTextureFormat(GL_RGBA);
        fbo.reset(new QOpenGLFramebufferObject(windowSize, fboFormat));
        window->setRenderTarget(fbo.data());

        // A parent to turn, as the shell is turned in the scene, and the
        // surface's item in it: 160x90 at (40,30), showing a 1920x1088 buffer
        turner = new QQuickItem(window->contentItem());
        turner->setSize(windowSize);
        turner->setTransformOrigin(QQuickItem::Center);
        item = new MirSurfaceItem(turner);
        item->setPosition(QPointF(40, 30));
        item->setSize(QSizeF(160, 90));

        buffer = std::make_shared<ProtectedBuffer>(QSize(1920, 1088));
        auto *texture = new MirBufferSGTexture;
        texture->setBuffer(buffer, provider);
        texture->setTextureSize(QSize(160, 90));
        MirSurfaceInterface::SubSurfaceTexture slot;
        slot.extent = QRectF(0, 0, 160, 90);
        slot.texture = QSharedPointer<QSGTexture>(texture);
        mirSurface.slots.push_back(slot);
        item->setSurface(&mirSurface);
    }

    void TearDown() override
    {
        if (!window)
            return;
        ClientBufferPassthrough::instance().forget(window.data());
        context.makeCurrent(&surface);
        delete item;
        item = nullptr;
        mirSurface.slots.clear();
        fbo.reset();
        window.reset();
        control.reset();
        context.doneCurrent();
    }

    // One frame, as the render loop makes it; then what the window's swap would take
    QImage frame(std::vector<ClientBufferPassthrough::Element> *elements, bool *sinkHears = nullptr)
    {
        mirSurface.frame++;
        item->update();
        QCoreApplication::processEvents();
        context.makeCurrent(&surface);
        control->polishItems();
        control->sync();
        control->render();
        context.functions()->glFlush();
        QImage const image = fbo->toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        std::vector<ClientBufferPassthrough::Element> taken;
        bool const hears = ClientBufferPassthrough::instance().take(window.data(), &taken);
        if (sinkHears)
            *sinkHears = hears;
        if (elements)
            *elements = taken;
        return image;
    }

    static void expectPixel(QImage const &image, int x, int y, int r, int g, int b, int a)
    {
        QRgb const p = image.pixel(x, y);
        EXPECT_NEAR(qRed(p), r, 2) << "at " << x << "," << y;
        EXPECT_NEAR(qGreen(p), g, 2) << "at " << x << "," << y;
        EXPECT_NEAR(qBlue(p), b, 2) << "at " << x << "," << y;
        EXPECT_NEAR(qAlpha(p), a, 2) << "at " << x << "," << y;
    }

    QOpenGLContext context;
    QOffscreenSurface surface;
    QScopedPointer<QQuickRenderControl> control;
    QScopedPointer<QQuickWindow> window;
    QScopedPointer<QOpenGLFramebufferObject> fbo;
    QQuickItem *turner{nullptr};
    MirSurfaceItem *item{nullptr};
    NoTextures provider;
    OneTextureSurface mirSurface;
    std::shared_ptr<ProtectedBuffer> buffer;
};

} // namespace

TEST_F(ProtectedContent, UprightIsAHoleAndGoesToTheSink)
{
    std::vector<ClientBufferPassthrough::Element> elements;
    bool hears = false;
    QImage const image = frame(&elements, &hears);

    // The hole: nothing at all, not even the background's alpha
    expectPixel(image, 120, 75, 0, 0, 0, 0);
    expectPixel(image, 41, 31, 0, 0, 0, 0);
    expectPixel(image, 198, 118, 0, 0, 0, 0);
    // Around it the scene as it is
    expectPixel(image, 38, 75, 0, 0, 255, 255);
    expectPixel(image, 202, 75, 0, 0, 255, 255);
    expectPixel(image, 120, 28, 0, 0, 255, 255);
    expectPixel(image, 120, 122, 0, 0, 255, 255);

    EXPECT_TRUE(hears);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(buffer, elements[0].buffer);
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);
    // Handed on, not shown yet: the sink says when its client may draw on
    EXPECT_EQ(0, buffer->consumedCount);
}

TEST_F(ProtectedContent, WhatTheSceneDrawsAboveStaysWithItsCoverage)
{
    // Half-transparent white over the left half of the hole, opaque red over its top rows
    auto *veil = new QQuickRectangle(window->contentItem());
    veil->setPosition(QPointF(40, 30));
    veil->setSize(QSizeF(80, 90));
    veil->setColor(QColor(255, 255, 255, 128));
    auto *bar = new QQuickRectangle(window->contentItem());
    bar->setPosition(QPointF(0, 30));
    bar->setSize(QSizeF(320, 10));
    bar->setColor(QColor(255, 0, 0));

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);

    // Premultiplied: the display blends this over the buffer below
    expectPixel(image, 80, 80, 128, 128, 128, 128);
    expectPixel(image, 160, 80, 0, 0, 0, 0);
    expectPixel(image, 160, 35, 255, 0, 0, 255);
    expectPixel(image, 80, 35, 255, 0, 0, 255);
    // The sink still gets the whole buffer's place; the scene covers it, not the sink
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);
}

TEST_F(ProtectedContent, WhatLiesBelowDoesNotShowThroughTheHole)
{
    // Below the surface's item in the scene: opaque and half-transparent
    auto *below = new QQuickRectangle(window->contentItem());
    below->setPosition(QPointF(0, 0));
    below->setSize(QSizeF(320, 240));
    below->setColor(QColor(0, 255, 0));
    below->stackBefore(turner);
    auto *glass = new QQuickRectangle(window->contentItem());
    glass->setPosition(QPointF(0, 0));
    glass->setSize(QSizeF(320, 240));
    glass->setColor(QColor(255, 255, 255, 100));
    glass->stackBefore(turner);
    glass->stackAfter(below);

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 75, 0, 0, 0, 0);
    EXPECT_EQ(255, qAlpha(image.pixel(20, 20)));
}

TEST_F(ProtectedContent, FadingTakesItsShareOfWhatLiesBelow)
{
    // The window fading out (or in) at 25%: the display has to show a quarter
    // of the buffer and three quarters of the scene below it
    turner->setOpacity(0.25);

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    expectPixel(image, 120, 75, 0, 0, 191, 191);
    expectPixel(image, 38, 75, 0, 0, 255, 255);
    EXPECT_EQ(1u, elements.size());

    // And what comes after it in the same frame is blended as ever
    auto *veil = new QQuickRectangle(window->contentItem());
    veil->setPosition(QPointF(0, 0));
    veil->setSize(QSizeF(320, 20));
    veil->setColor(QColor(255, 255, 255, 128));
    QImage const veiled = frame(nullptr);
    expectPixel(veiled, 120, 75, 0, 0, 191, 191);
    expectPixel(veiled, 120, 10, 128, 128, 255, 255);

    // Fully opaque again: a hole as before
    turner->setOpacity(1);
    QImage const opaque = frame(nullptr);
    expectPixel(opaque, 120, 75, 0, 0, 0, 0);
    expectPixel(opaque, 120, 10, 128, 128, 255, 255);
}

TEST_F(ProtectedContent, FadingBlackIsBlackAtThatOpacity)
{
    buffer->passable = false;
    turner->setOpacity(0.25);

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 75, 0, 0, 191, 255);
}

TEST_F(ProtectedContent, ScaledDownWithItsWindow)
{
    turner->setTransformOrigin(QQuickItem::TopLeft);
    turner->setScale(0.5);

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    expectPixel(image, 60, 37, 0, 0, 0, 0);
    expectPixel(image, 104, 37, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{20, 15}, {80, 45}}), elements[0].position);
}

TEST_F(ProtectedContent, TurnedIsBlackForASinkThatOnlyShowsUprightBuffers)
{
    turner->setRotation(90);

    std::vector<ClientBufferPassthrough::Element> elements;
    bool hears = true;
    QImage const image = frame(&elements, &hears);

    // The item's 160x90 turned about the window's centre (160,120): x 160..250, y 0..160
    expectPixel(image, 205, 80, 0, 0, 0, 255);
    expectPixel(image, 162, 4, 0, 0, 0, 255);
    expectPixel(image, 156, 80, 0, 0, 255, 255);
    expectPixel(image, 254, 80, 0, 0, 255, 255);
    EXPECT_TRUE(elements.empty());
    EXPECT_FALSE(hears);
    // Not shown: its client is told right away, or it would wait for ever
    EXPECT_GT(buffer->consumedCount, 0);
}

TEST_F(ProtectedContent, PartWayThroughATurnIsBlack)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    turner->setRotation(30);

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    // The item's centre (120,75) turned by 30 degrees about (160,120)
    expectPixel(image, 148, 61, 0, 0, 0, 255);
    EXPECT_TRUE(elements.empty());
    EXPECT_GT(buffer->consumedCount, 0);
}

TEST_F(ProtectedContent, NotPassableIsBlack)
{
    buffer->passable = false;

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    expectPixel(image, 120, 75, 0, 0, 0, 255);
    EXPECT_TRUE(elements.empty());
    EXPECT_GT(buffer->consumedCount, 0);
}

TEST_F(ProtectedContent, TheSinkHearsOnceMoreWhenTheHoleIsGone)
{
    std::vector<ClientBufferPassthrough::Element> elements;
    bool hears = false;
    frame(&elements, &hears);
    EXPECT_TRUE(hears);
    EXPECT_EQ(1u, elements.size());

    item->setVisible(false);
    frame(&elements, &hears);
    EXPECT_TRUE(hears);     // to stop showing the last one
    EXPECT_TRUE(elements.empty());

    frame(&elements, &hears);
    EXPECT_FALSE(hears);
    EXPECT_TRUE(elements.empty());
}

TEST_F(ProtectedContent, NeverSampled)
{
    frame(nullptr);
    turner->setRotation(30);
    frame(nullptr);
    // Asked of Mir once, when the buffer arrived; having none changed nothing
    EXPECT_EQ(1, provider.asked);
}

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT
TEST_F(ProtectedContent, TurnedGoesToASinkThatCanPlace)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    turner->setRotation(90);

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);

    expectPixel(image, 205, 80, 0, 0, 0, 0);
    expectPixel(image, 156, 80, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{160, 0}, {90, 160}}), elements[0].position);
    EXPECT_EQ(90, elements[0].rotation);
    EXPECT_FALSE(elements[0].mirrored);
    EXPECT_EQ(0, elements[0].source.size.width.as_value());   // all of the buffer
    EXPECT_EQ(0, buffer->consumedCount);
}

TEST_F(ProtectedContent, ASourceRectangleAndTheWindowsEdgeReachTheSink)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    // The client shows 1920x1080 of its 1920x1088 buffer (wp_viewport), and
    // a quarter of the item is off the left edge of the window
    mirSurface.slots[0].source = QRectF(0, 0, 1, 1080.0 / 1088.0);
    item->setPosition(QPointF(-40, 30));

    std::vector<ClientBufferPassthrough::Element> elements;
    frame(&elements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{0, 30}, {120, 90}}), elements[0].position);
    EXPECT_NEAR(480, elements[0].source.top_left.x.as_value(), 1e-6);
    EXPECT_NEAR(0, elements[0].source.top_left.y.as_value(), 1e-6);
    EXPECT_NEAR(1440, elements[0].source.size.width.as_value(), 1e-6);
    EXPECT_NEAR(1080, elements[0].source.size.height.as_value(), 1e-6);
    EXPECT_EQ(0, elements[0].rotation);
}
#endif

#endif // QTMIR_CLIENT_BUFFER_PASSTHROUGH && Qt 5

int main(int argc, char **argv)
{
    // Qt aborts when its platform has no display to connect to
    if (qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        printf("No display (see the top of %s): nothing tested\n", __FILE__);
        return 0;
    }
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
