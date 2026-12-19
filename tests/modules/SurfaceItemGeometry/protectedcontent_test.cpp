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
 * What MirSurfaceItem draws for client buffers that Qt's sampler2D shader is
 * not for, rendered for real with Qt's scene graph into a framebuffer object
 * with alpha:
 *  - protected ones (a secure video decoder's output): a hole or black, and
 *    what it offers the window's sink;
 *  - linux-dmabuf buffers in an external-only format (a video decoder's YUV
 *    output): sampled through their GL_TEXTURE_EXTERNAL_OES texture. The
 *    texture here is an EGL image of an RGBA texture, which is as external
 *    to GL's samplers as a YUV one; what a driver makes of YUV is not tested.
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
#if __has_include(<mir/graphics/external_image_texture.h>)
#include <mir/graphics/dmabuf_buffer.h>
#include <mir/graphics/external_image_texture.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#define QTMIR_TEST_EXTERNAL_IMAGES 1
#else
#define QTMIR_TEST_EXTERNAL_IMAGES 0
#endif

#include <QGuiApplication>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <private/qquickitem_p.h>
#include <private/qquickrectangle_p.h>
#include <private/qquickshadereffectsource_p.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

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

    // One frame, as the render loop makes it; then what the window's swap would take.
    // With clientPosted false, a frame the client has no new buffer for and
    // the item is not updated in (updatePaintNode() is not called): only
    // something else in the scene changed.
    QImage frame(std::vector<ClientBufferPassthrough::Element> *elements, bool *sinkHears = nullptr)
    {
        return frame(elements, nullptr, sinkHears);
    }

    QImage frame(std::vector<ClientBufferPassthrough::Element> *elements,
                 std::vector<ClientBufferPassthrough::Placement> *placements, bool *sinkHears)
    {
        if (clientPosted) {
            mirSurface.frame++;
            item->update();
        }
        QCoreApplication::processEvents();
        context.makeCurrent(&surface);
        control->polishItems();
        control->sync();
        control->render();
        context.functions()->glFlush();
        QImage const image = fbo->toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        std::vector<ClientBufferPassthrough::Element> taken;
        std::vector<ClientBufferPassthrough::Placement> takenPlacements;
        bool const hears = ClientBufferPassthrough::instance().take(window.data(), &taken, &takenPlacements);
        EXPECT_EQ(taken.size(), takenPlacements.size());
        if (sinkHears)
            *sinkHears = hears;
        if (elements)
            *elements = taken;
        if (placements)
            *placements = takenPlacements;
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

    bool clientPosted{true};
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

    // Fully opaque: a clear hole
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

TEST_F(ProtectedContent, ASourceRectangleDoesNotKeepItFromASinkThatOnlyShowsWholeBuffers)
{
    // The client shows 1920x1080 of its 1920x1088 buffer (wp_viewport). The
    // sink (lomiri-system-compositor, nested) has no word for that; it gets
    // the whole buffer for the box, as a sink without source rectangles does
    mirSurface.slots[0].source = QRectF(0, 0, 1, 1080.0 / 1088.0);

    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    QImage const image = frame(&elements, &placements, nullptr);
    expectPixel(image, 120, 75, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(buffer, elements[0].buffer);
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);
    EXPECT_TRUE(placements[0].plain());
    EXPECT_EQ(0, buffer->consumedCount);
}

TEST_F(ProtectedContent, PartlyOutsideTheWindowGoesWholeToASinkThatOnlyShowsWholeBuffers)
{
    // Not cut to the window: that sink is given the box as it is
    item->setPosition(QPointF(-40, 30));

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    expectPixel(image, 60, 75, 0, 0, 0, 0);
    expectPixel(image, 124, 75, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{-40, 30}, {160, 90}}), elements[0].position);
}

TEST_F(ProtectedContent, ABoxBetweenPixelsIsRoundedForEachKindOfSink)
{
    // 160.4 wide from 40.4: the hole is rasterised from 40 to 201
    item->setPosition(QPointF(40.4, 30));
    item->setSize(QSizeF(160.4, 90));
    mirSurface.slots[0].extent = QRectF(0, 0, 160.4, 90);

    // Whole buffers only: corner and size, each rounded, as without placements
    std::vector<ClientBufferPassthrough::Element> elements;
    frame(&elements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);

    // One that places buffers: the two corners, where the hole's edges are
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    frame(&elements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {161, 90}}), elements[0].position);
}

// The window says whether its sink places buffers (setCanPlace(); Mir's
// ClientBufferPassthroughSink::can_place(), mir2 patch 4012)

TEST_F(ProtectedContent, TurnedGoesToASinkThatCanPlace)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    turner->setRotation(90);

    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    QImage const image = frame(&elements, &placements, nullptr);

    expectPixel(image, 205, 80, 0, 0, 0, 0);
    expectPixel(image, 156, 80, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{160, 0}, {90, 160}}), elements[0].position);
    EXPECT_EQ(QRect(160, 0, 90, 160), placements[0].position);
    EXPECT_EQ(90, placements[0].rotation);
    EXPECT_FALSE(placements[0].mirrored);
    EXPECT_TRUE(placements[0].source.isEmpty());   // all of the buffer
    EXPECT_FALSE(placements[0].plain());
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
    std::vector<ClientBufferPassthrough::Placement> placements;
    frame(&elements, &placements, nullptr);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{0, 30}, {120, 90}}), elements[0].position);
    EXPECT_NEAR(480, placements[0].source.x(), 1e-6);
    EXPECT_NEAR(0, placements[0].source.y(), 1e-6);
    EXPECT_NEAR(1440, placements[0].source.width(), 1e-6);
    EXPECT_NEAR(1080, placements[0].source.height(), 1e-6);
    EXPECT_EQ(0, placements[0].rotation);
    EXPECT_FALSE(placements[0].mirrored);
}

// Where the hole is, and whether it is one, is decided for each frame that is
// rendered, as the item is in its window in that frame: also in the frames
// the client has no new buffer for (a paused video; the frames between a
// video's), in which only an ancestor moved

TEST_F(ProtectedContent, AnAncestorMovedWithoutANewClientFrame)
{
    std::vector<ClientBufferPassthrough::Element> elements;
    frame(&elements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);

    clientPosted = false;
    turner->setX(50);
    QImage const image = frame(&elements);
    expectPixel(image, 240, 75, 0, 0, 0, 0);      // the hole follows in the scene
    expectPixel(image, 60, 75, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{90, 30}, {160, 90}}), elements[0].position);
}

TEST_F(ProtectedContent, AnAncestorScaledWithoutANewClientFrame)
{
    std::vector<ClientBufferPassthrough::Element> elements;
    frame(&elements);
    ASSERT_EQ(1u, elements.size());

    // As a window in the application switcher
    clientPosted = false;
    turner->setTransformOrigin(QQuickItem::TopLeft);
    turner->setScale(0.5);
    QImage const image = frame(&elements);
    expectPixel(image, 60, 37, 0, 0, 0, 0);
    expectPixel(image, 120, 75, 0, 0, 255, 255);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{20, 15}, {80, 45}}), elements[0].position);
}

TEST_F(ProtectedContent, TheShellTurnedWithoutANewClientFrame)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    frame(&elements, &placements, nullptr);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(0, placements[0].rotation);

    clientPosted = false;
    turner->setRotation(90);
    QImage const image = frame(&elements, &placements, nullptr);
    expectPixel(image, 205, 80, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(QRect(160, 0, 90, 160), placements[0].position);
    EXPECT_EQ(90, placements[0].rotation);
}

TEST_F(ProtectedContent, PartWayThroughATurnWithoutANewClientFrame)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    std::vector<ClientBufferPassthrough::Element> elements;
    bool hears = false;
    frame(&elements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(0, buffer->consumedCount);

    clientPosted = false;
    turner->setRotation(30);
    QImage image = frame(&elements, &hears);
    expectPixel(image, 148, 61, 0, 0, 0, 255);    // black, as PartWayThroughATurnIsBlack
    EXPECT_TRUE(elements.empty());
    EXPECT_TRUE(hears);                           // to stop showing the upright one
    EXPECT_GT(buffer->consumedCount, 0);

    // And a hole again once the turn is over
    turner->setRotation(90);
    image = frame(&elements);
    expectPixel(image, 205, 80, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{160, 0}, {90, 160}}), elements[0].position);
}

TEST_F(ProtectedContent, TheSinkStartsToPlaceWithoutANewClientFrame)
{
    turner->setRotation(90);
    std::vector<ClientBufferPassthrough::Element> elements;
    QImage image = frame(&elements);
    expectPixel(image, 205, 80, 0, 0, 0, 255);
    EXPECT_TRUE(elements.empty());

    // The window learns of its sink at its first swap
    clientPosted = false;
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    window->update();
    image = frame(&elements);
    expectPixel(image, 205, 80, 0, 0, 0, 0);
    EXPECT_EQ(1u, elements.size());
}

// A hole is rendered by every renderer that draws it: the window's, and that
// of each effect source or layer it is in. It is one hole for the sink.

TEST_F(ProtectedContent, RenderedTwiceBeforeOneSwapIsOfferedOnce)
{
    // As a grab of the window between two swaps
    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    mirSurface.frame++;
    item->update();
    QCoreApplication::processEvents();
    context.makeCurrent(&surface);
    control->polishItems();
    control->sync();
    control->render();
    control->render();
    ClientBufferPassthrough::instance().take(window.data(), &elements, &placements);
    EXPECT_EQ(1u, elements.size());
    EXPECT_EQ(1u, placements.size());
}

TEST_F(ProtectedContent, TheLastRenderingBeforeTheSwapCounts)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    auto const render = [this] {
        QCoreApplication::processEvents();
        context.makeCurrent(&surface);
        control->polishItems();
        control->sync();
        control->render();
    };
    item->update();
    render();
    turner->setX(50);
    render();
    ClientBufferPassthrough::instance().take(window.data(), &elements, &placements);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{90, 30}, {160, 90}}), elements[0].position);

    // Black in the last one: what the one before offered is not shown
    render();
    turner->setRotation(30);
    render();
    ClientBufferPassthrough::instance().take(window.data(), &elements, &placements);
    EXPECT_TRUE(elements.empty());
}

TEST_F(ProtectedContent, TheSourceOfAnEffectThatIsShownTooIsOfferedOnce)
{
    // As Lomiri's BackgroundBlur (com.lomiri.Shell enable-blur): the stage is
    // the live source, not hidden, of a ShaderEffectSource that is on screen
    // while the indicators or the drawer are open
    auto *source = new QQuickShaderEffectSource(window->contentItem());
    source->setSourceItem(turner);
    source->setHideSource(false);
    source->setLive(true);
    source->setPosition(QPointF(0, 200));
    source->setSize(QSizeF(32, 24));

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage image = frame(&elements);
    expectPixel(image, 120, 75, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);

    source->setSourceRect(QRectF(0, 0, 300, 200));   // the panel is dragged
    image = frame(&elements);
    expectPixel(image, 120, 75, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);
    EXPECT_EQ(0, buffer->consumedCount);
}

TEST_F(ProtectedContent, InALayerThatIsDrawnInItsPlaceItIsBlack)
{
    // layer.enabled, or the hidden source of an effect: the window's frame
    // gets the layer's texture, blended, and a hole in a texture is no hole
    // in the frame. The buffer cannot be shown there.
    static_cast<QObject*>(QQuickItemPrivate::get(turner)->layer())->setProperty("enabled", true);

    std::vector<ClientBufferPassthrough::Element> elements;
    frame(&elements);
    QImage const image = frame(&elements);
    expectPixel(image, 120, 75, 0, 0, 0, 255);
    expectPixel(image, 38, 75, 0, 0, 255, 255);
    EXPECT_TRUE(elements.empty());
    EXPECT_GT(buffer->consumedCount, 0);
}

// What the window's sink is asked, for the frame's holes (qtmir::passBelow())

namespace {

// A sink as lomiri-system-compositor's output is one: pass_below() alone
class WholeBufferSink : public mg::ClientBufferPassthroughSink
{
public:
    auto pass_below(std::vector<Element> const &elements) -> bool override
    {
        ++passCalls;
        passed = elements;
        return accepts;
    }

    bool accepts{true};
    int passCalls{0};
    std::vector<Element> passed;
};

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT
// A sink as a KMS display with a blitter is one
class PlacingSink : public WholeBufferSink
{
public:
    auto can_place() const -> bool override { return true; }
    auto place_below(std::vector<Element> const &elements, std::vector<Placement> const &placements)
        -> bool override
    {
        ++placeCalls;
        placed = elements;
        placedAs = placements;
        return accepts;
    }

    int placeCalls{0};
    std::vector<Element> placed;
    std::vector<Placement> placedAs;
};
#endif

ClientBufferPassthrough::Element anElement(QRect const &position)
{
    return {std::make_shared<ProtectedBuffer>(QSize(1920, 1088)),
            mir::geometry::Rectangle{{position.x(), position.y()}, {position.width(), position.height()}}};
}

} // namespace

TEST(PassBelow, PlainPlacementsAreWhatEverySinkWasGivenBefore)
{
    WholeBufferSink sink;
    ClientBufferPassthrough::Placement plain;
    plain.position = QRect(40, 30, 160, 90);
    auto const element = anElement(plain.position);

    EXPECT_TRUE(passBelow(&sink, {element}, {plain}));
    EXPECT_EQ(1, sink.passCalls);
    ASSERT_EQ(1u, sink.passed.size());
    EXPECT_EQ(element.buffer, sink.passed[0].buffer);
    EXPECT_EQ(element.position, sink.passed[0].position);

    // A frame with none: the sink hears, to stop showing the last ones
    EXPECT_TRUE(passBelow(&sink, {}, {}));
    EXPECT_EQ(2, sink.passCalls);
    EXPECT_TRUE(sink.passed.empty());

    sink.accepts = false;
    EXPECT_FALSE(passBelow(&sink, {element}, {plain}));
    EXPECT_FALSE(passBelow(nullptr, {element}, {plain}));
}

TEST(PassBelow, OtherThanPlainIsNotForASinkThatCannotPlace)
{
    WholeBufferSink sink;
    ClientBufferPassthrough::Placement turned;
    turned.position = QRect(160, 0, 90, 160);
    turned.rotation = 90;
    auto const element = anElement(turned.position);
    sink.passed.push_back(element);

    EXPECT_FALSE(passBelow(&sink, {element}, {turned}));
    // Told to show none: not last frame's in this frame's hole
    EXPECT_EQ(1, sink.passCalls);
    EXPECT_TRUE(sink.passed.empty());
}

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT
TEST(PassBelow, ASinkThatPlacesGetsThePlacements)
{
    PlacingSink sink;
    ClientBufferPassthrough::Placement cropped, turned;
    cropped.position = QRect(0, 30, 120, 90);
    cropped.source = QRectF(480, 0, 1440, 1080);
    turned.position = QRect(160, 0, 90, 160);
    turned.rotation = 270;
    turned.mirrored = true;
    auto const first = anElement(cropped.position);
    auto const second = anElement(turned.position);

    EXPECT_TRUE(passBelow(&sink, {first, second}, {cropped, turned}));
    EXPECT_EQ(1, sink.placeCalls);
    EXPECT_EQ(0, sink.passCalls);
    ASSERT_EQ(2u, sink.placed.size());
    ASSERT_EQ(2u, sink.placedAs.size());
    EXPECT_EQ(first.buffer, sink.placed[0].buffer);
    EXPECT_EQ((mir::geometry::Rectangle{{0, 30}, {120, 90}}), sink.placed[0].position);
    EXPECT_EQ((mir::geometry::RectangleD{{480, 0}, {1440, 1080}}), sink.placedAs[0].source);
    EXPECT_EQ(0, sink.placedAs[0].rotation);
    EXPECT_FALSE(sink.placedAs[0].mirrored);
    EXPECT_EQ(second.buffer, sink.placed[1].buffer);
    // All of the buffer is said with an empty source
    EXPECT_FALSE(sink.placedAs[1].source.size.width.as_value() > 0);
    EXPECT_EQ(270, sink.placedAs[1].rotation);
    EXPECT_TRUE(sink.placedAs[1].mirrored);

    sink.accepts = false;
    EXPECT_FALSE(passBelow(&sink, {first, second}, {cropped, turned}));

    // All plain: through pass_below(), which such a sink has as well
    ClientBufferPassthrough::Placement plain;
    plain.position = QRect(40, 30, 160, 90);
    sink.accepts = true;
    EXPECT_TRUE(passBelow(&sink, {anElement(plain.position)}, {plain}));
    EXPECT_EQ(1, sink.passCalls);
    EXPECT_EQ(2, sink.placeCalls);
}
#endif

#if QTMIR_TEST_EXTERNAL_IMAGES

namespace {

// As Mir's texture of a linux-dmabuf buffer in an external-only format
// (DMABufTex, mir2 patch 4011): on GL_TEXTURE_EXTERNAL_OES and nowhere else
class ExternalTexture : public mg::gl::Texture, public mg::gl::ExternalImageTexture
{
public:
    using Texel = std::array<GLubyte, 4>;

    // One colour per row, the top row first (premultiplied RGBA). Null, and
    // why, where the GL here has no external images.
    static std::shared_ptr<ExternalTexture> create(std::vector<Texel> const &rows, std::string *whyNot)
    {
        EGLDisplay const display = eglGetCurrentDisplay();
        EGLContext const eglContext = eglGetCurrentContext();
        QOpenGLContext *const context = QOpenGLContext::currentContext();
        if (display == EGL_NO_DISPLAY || eglContext == EGL_NO_CONTEXT || !context) {
            *whyNot = "the context is not an EGL one";
            return nullptr;
        }
        char const *const eglExtensions = eglQueryString(display, EGL_EXTENSIONS);
        if (!eglExtensions || !strstr(eglExtensions, "EGL_KHR_gl_texture_2D_image")) {
            *whyNot = "no EGL_KHR_gl_texture_2D_image";
            return nullptr;
        }
        if (!context->hasExtension("GL_OES_EGL_image_external")) {
            *whyNot = "no GL_OES_EGL_image_external";
            return nullptr;
        }
        auto const createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        auto const destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        typedef void (*ImageTargetTexture)(GLenum, void *);
        auto const imageTargetTexture =
            reinterpret_cast<ImageTargetTexture>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        if (!createImage || !destroyImage || !imageTargetTexture) {
            *whyNot = "no eglCreateImageKHR or glEGLImageTargetTexture2DOES";
            return nullptr;
        }

        QOpenGLFunctions *const f = context->functions();
        std::vector<GLubyte> pixels;
        for (auto const &row : rows) {
            for (int column = 0; column < 2; column++)
                pixels.insert(pixels.end(), row.begin(), row.end());
        }
        GLuint source = 0;
        f->glGenTextures(1, &source);
        f->glBindTexture(GL_TEXTURE_2D, source);
        f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, GLsizei(rows.size()), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                        pixels.data());
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        f->glBindTexture(GL_TEXTURE_2D, 0);

        EGLint const attributes[] = {EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_NONE};
        EGLImageKHR const image = createImage(display, eglContext, EGL_GL_TEXTURE_2D_KHR,
                                              reinterpret_cast<EGLClientBuffer>(quintptr(source)), attributes);
        if (image == EGL_NO_IMAGE_KHR) {
            f->glDeleteTextures(1, &source);
            *whyNot = "no EGL image of a texture";
            return nullptr;
        }
        while (f->glGetError() != GL_NO_ERROR) {}
        GLuint external = 0;
        f->glGenTextures(1, &external);
        f->glBindTexture(externalTarget, external);
        imageTargetTexture(externalTarget, image);
        f->glTexParameteri(externalTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(externalTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        f->glBindTexture(externalTarget, 0);
        bool const failed = f->glGetError() != GL_NO_ERROR;
        // The texture keeps the image's memory, as DMABufTex's does
        destroyImage(display, image);
        if (failed) {
            f->glDeleteTextures(1, &external);
            f->glDeleteTextures(1, &source);
            *whyNot = "the EGL image could not be bound to GL_TEXTURE_EXTERNAL_OES";
            return nullptr;
        }
        return std::shared_ptr<ExternalTexture>(new ExternalTexture(source, external));
    }

    ~ExternalTexture() override
    {
        if (auto *const context = QOpenGLContext::currentContext()) {
            context->functions()->glDeleteTextures(1, &m_external);
            context->functions()->glDeleteTextures(1, &m_source);
        }
    }

    mg::gl::Program const &shader(mg::gl::ProgramFactory &) const override
    {
        throw std::logic_error{"Mir's renderer is not here"};
    }
    Layout layout() const override { return rowLayout; }
    // What DMABufTex does: the external target. Not for a sampler2D.
    void bind() override
    {
        ++boundForMirsShader;
        QOpenGLContext::currentContext()->functions()->glBindTexture(externalTarget, m_external);
    }
    auto tex_id() const -> GLuint override { return m_external; }
    void add_syncpoint() override {}

    auto has_external_image() const -> bool override { return true; }
    auto external_tex_id() const -> GLuint override { return m_external; }
    void bind_external() override
    {
        ++boundExternal;
        QOpenGLContext::currentContext()->functions()->glBindTexture(externalTarget, m_external);
    }

    int boundForMirsShader{0};
    int boundExternal{0};
    // Layout::GL: texture row 0 is the top row of the picture, as for every
    // buffer without the y_invert flag
    Layout rowLayout{Layout::GL};

private:
    static constexpr GLenum externalTarget{0x8D65};     // GL_TEXTURE_EXTERNAL_OES

    ExternalTexture(GLuint source, GLuint external) : m_source(source), m_external(external) {}

    GLuint const m_source;
    GLuint const m_external;
};

// A linux-dmabuf buffer, as far as qtmir looks at one: what it is, never its memory
class DmabufBuffer : public mg::Buffer, public mg::DMABufBuffer
{
public:
    DmabufBuffer(QSize size, uint32_t fourcc) : m_size(size), m_fourcc(fourcc) {}

    auto id() const -> mg::BufferID override { return mg::BufferID{2}; }
    auto size() const -> mir::geometry::Size override { return {m_size.width(), m_size.height()}; }
    // What Mir says of formats it does not know, the YUV ones among them
    auto pixel_format() const -> MirPixelFormat override { return mir_pixel_format_argb_8888; }
    auto native_buffer_base() -> mg::NativeBufferBase* override { return this; }
    auto map_readable() const -> std::unique_ptr<mir::renderer::software::Mapping<std::byte const>> override
    {
        ADD_FAILURE() << "the buffer was read";
        throw std::logic_error{"not mapped here"};
    }

    auto format() const -> mg::DRMFormat override { return mg::DRMFormat{m_fourcc}; }
    auto modifier() const -> std::optional<uint64_t> override { return std::nullopt; }
    auto planes() const -> std::vector<PlaneDescriptor> const& override { return m_planes; }
    auto layout() const -> mg::gl::Texture::Layout override { return mg::gl::Texture::Layout::GL; }

private:
    QSize const m_size;
    uint32_t const m_fourcc;
    std::vector<PlaneDescriptor> const m_planes;
};

class OneTexture : public NoTextures
{
public:
    auto as_texture(std::shared_ptr<mg::Buffer>) -> std::shared_ptr<mg::gl::Texture> override
    {
        ++asked;
        return texture;
    }

    std::shared_ptr<mg::gl::Texture> texture;
};

uint32_t const fourccNV12{0x3231564e};
uint32_t const fourccARGB8888{0x34325241};

class ExternalImages : public ProtectedContent
{
protected:
    void TearDown() override
    {
        if (window)
            context.makeCurrent(&surface);
        sgTexture = nullptr;
        ProtectedContent::TearDown();
        // After the item and the surface's slots let go of it, with the context
        if (window.isNull() && context.isValid() && context.makeCurrent(&surface)) {
            texture.reset();
            textures.texture.reset();
            context.doneCurrent();
        }
    }

    // In the surface's place: an external-only dma-buf of four rows, red,
    // green, white and nothing (transparent). False, and why, where the GL
    // here cannot make an external texture.
    bool show(uint32_t fourcc, std::string *whyNot)
    {
        context.makeCurrent(&surface);
        texture = ExternalTexture::create({{{255, 0, 0, 255}}, {{0, 255, 0, 255}}, {{255, 255, 255, 255}}, {{0, 0, 0, 0}}},
                                          whyNot);
        if (!texture)
            return false;
        textures.texture = texture;
        dmabuf = std::make_shared<DmabufBuffer>(QSize(2, 4), fourcc);
        sgTexture = new MirBufferSGTexture;
        sgTexture->setBuffer(dmabuf, textures);
        sgTexture->setTextureSize(QSize(160, 90));
        mirSurface.slots[0].texture = QSharedPointer<QSGTexture>(sgTexture);
        // Row edges are at whole and half pixels: no filtering across them
        item->setSmooth(false);
        return true;
    }

    OneTexture textures;
    std::shared_ptr<ExternalTexture> texture;
    std::shared_ptr<DmabufBuffer> dmabuf;
    MirBufferSGTexture *sgTexture{nullptr};
};

} // namespace

// The item is at (40,30), 160x90: four rows of 22.5 pixels

TEST_F(ExternalImages, AYuvDmabufIsSampledThroughItsExternalTexture)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;

    EXPECT_TRUE(sgTexture->hasBuffer());
    EXPECT_TRUE(sgTexture->hasExternalImage());
    EXPECT_TRUE(sgTexture->externalImageOnly());
    EXPECT_FALSE(sgTexture->isProtected());
    // Mir calls every format it does not know one with alpha
    EXPECT_FALSE(sgTexture->hasAlphaChannel());

    std::vector<ClientBufferPassthrough::Element> elements;
    QImage const image = frame(&elements);
    expectPixel(image, 120, 41, 255, 0, 0, 255);
    expectPixel(image, 120, 63, 0, 255, 0, 255);
    expectPixel(image, 120, 86, 255, 255, 255, 255);
    // Drawn as opaque: what the texture holds is what the frame gets
    expectPixel(image, 120, 108, 0, 0, 0, 0);
    expectPixel(image, 41, 41, 255, 0, 0, 255);
    expectPixel(image, 198, 41, 255, 0, 0, 255);
    expectPixel(image, 38, 41, 0, 0, 255, 255);
    expectPixel(image, 202, 41, 0, 0, 255, 255);
    expectPixel(image, 120, 28, 0, 0, 255, 255);
    expectPixel(image, 120, 122, 0, 0, 255, 255);

    // Never on a sampler2D, and nothing for the sink
    EXPECT_GT(texture->boundExternal, 0);
    EXPECT_EQ(0, texture->boundForMirsShader);
    EXPECT_TRUE(elements.empty());
}

TEST_F(ExternalImages, OneWithAlphaIsBlended)
{
    std::string whyNot;
    if (!show(fourccARGB8888, &whyNot))
        GTEST_SKIP() << whyNot;

    EXPECT_TRUE(sgTexture->externalImageOnly());
    EXPECT_TRUE(sgTexture->hasAlphaChannel());

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 41, 255, 0, 0, 255);
    expectPixel(image, 120, 108, 0, 0, 255, 255);
    EXPECT_EQ(0, texture->boundForMirsShader);
}

TEST_F(ExternalImages, OnlyThePartTheClientShows)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    // wp_viewport: the top two of the four rows, in the same place
    mirSurface.slots[0].source = QRectF(0, 0, 1, 0.5);

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 33, 255, 0, 0, 255);
    expectPixel(image, 120, 72, 255, 0, 0, 255);
    expectPixel(image, 120, 78, 0, 255, 0, 255);
    expectPixel(image, 120, 117, 0, 255, 0, 255);
}

TEST_F(ExternalImages, CroppedByItsItemAndTheClient)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    // The client shows the lower three rows (30 pixels each); the item, half
    // as high, the upper half of that: green down to y = 60, then white
    mirSurface.slots[0].source = QRectF(0, 0.25, 1, 0.75);
    item->setFillMode(MirSurfaceItem::PadOrCrop);
    item->setSize(QSizeF(160, 45));

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 32, 0, 255, 0, 255);
    expectPixel(image, 120, 58, 0, 255, 0, 255);
    expectPixel(image, 120, 62, 255, 255, 255, 255);
    expectPixel(image, 120, 73, 255, 255, 255, 255);
    expectPixel(image, 120, 77, 0, 0, 255, 255);
}

TEST_F(ExternalImages, FadesWithItsWindow)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    turner->setOpacity(0.5);

    QImage const image = frame(nullptr);
    expectPixel(image, 120, 41, 128, 0, 128, 255);
    expectPixel(image, 120, 63, 0, 128, 128, 255);
}

TEST_F(ExternalImages, TurnedWithTheShell)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    turner->setRotation(90);

    // The item's 160x90 turned about the window's centre (160,120): x 160..250,
    // y 0..160, and its top row is now the right hand column
    QImage const image = frame(nullptr);
    expectPixel(image, 239, 80, 255, 0, 0, 255);
    expectPixel(image, 216, 80, 0, 255, 0, 255);
    expectPixel(image, 194, 80, 255, 255, 255, 255);
    expectPixel(image, 156, 80, 0, 0, 255, 255);
}

/*
 * Buffers whose content the client turned or mirrored (a buffer transform):
 * the item shows the content upright in the surface's extent.
 */

namespace {

// As Mir's texture of a wl_shm or RGBA EGL buffer: GL_TEXTURE_2D, 2x2 texels,
// the top row first
class PlainTexture : public mg::gl::Texture
{
public:
    using Texel = std::array<GLubyte, 4>;

    PlainTexture(Texel topLeft, Texel topRight, Texel bottomLeft, Texel bottomRight, Layout rowLayout = Layout::GL)
        : m_layout(rowLayout)
    {
        QOpenGLFunctions *const f = QOpenGLContext::currentContext()->functions();
        std::vector<GLubyte> pixels;
        for (auto const &texel : {topLeft, topRight, bottomLeft, bottomRight})
            pixels.insert(pixels.end(), texel.begin(), texel.end());
        f->glGenTextures(1, &m_id);
        f->glBindTexture(GL_TEXTURE_2D, m_id);
        f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        f->glBindTexture(GL_TEXTURE_2D, 0);
    }

    ~PlainTexture() override
    {
        if (auto *const context = QOpenGLContext::currentContext())
            context->functions()->glDeleteTextures(1, &m_id);
    }

    mg::gl::Program const &shader(mg::gl::ProgramFactory &) const override
    {
        throw std::logic_error{"Mir's renderer is not here"};
    }
    Layout layout() const override { return m_layout; }
    void bind() override { QOpenGLContext::currentContext()->functions()->glBindTexture(GL_TEXTURE_2D, m_id); }
    auto tex_id() const -> GLuint override { return m_id; }
    void add_syncpoint() override {}

private:
    GLuint m_id{0};
    Layout const m_layout;
};

// A client's RGB buffer, as far as qtmir looks at one
class PlainBuffer : public mg::Buffer, public mg::NativeBufferBase
{
public:
    auto id() const -> mg::BufferID override { return mg::BufferID{3}; }
    auto size() const -> mir::geometry::Size override { return {2, 2}; }
    auto pixel_format() const -> MirPixelFormat override { return mir_pixel_format_xrgb_8888; }
    auto native_buffer_base() -> mg::NativeBufferBase* override { return this; }
    auto map_readable() const -> std::unique_ptr<mir::renderer::software::Mapping<std::byte const>> override
    {
        throw std::logic_error{"not mapped here"};
    }
};

struct Colour { int r, g, b; };
Colour const red{255, 0, 0}, green{0, 255, 0}, white{255, 255, 255}, yellow{255, 255, 0};

struct ShownTransform
{
    char const *name;
    BufferTransform transform;
    // What the item shows at its top left, top right, bottom left and bottom
    // right of a buffer that is red, green / white, yellow as it is stored
    Colour shown[4];
};

// The content turned counter-clockwise by 90 degrees has its top left at the
// buffer's bottom left: the item shows the buffer turned back, clockwise
ShownTransform const shownTransforms[] = {
    {"normal",      {false, 0}, {red, green, white, yellow}},
    {"90",          {false, 1}, {white, red, yellow, green}},
    {"180",         {false, 2}, {yellow, white, green, red}},
    {"270",         {false, 3}, {green, yellow, red, white}},
    {"flipped",     {true, 0},  {green, red, yellow, white}},
    {"flipped 90",  {true, 1},  {red, white, green, yellow}},
    {"flipped 180", {true, 2},  {white, yellow, red, green}},
    {"flipped 270", {true, 3},  {yellow, green, white, red}},
};

class TransformedBuffers : public ProtectedContent
{
protected:
    void TearDown() override
    {
        if (window)
            context.makeCurrent(&surface);
        ProtectedContent::TearDown();
        if (window.isNull() && context.isValid() && context.makeCurrent(&surface)) {
            textures.texture.reset();
            context.doneCurrent();
        }
    }

    // In the surface's place: an RGB buffer of four texels, red and green
    // over white and yellow. With rowsInverted, as a buffer with the y_invert
    // flag holds that picture: its rows the other way up in the texture.
    void showPlain(bool rowsInverted = false)
    {
        context.makeCurrent(&surface);
        PlainTexture::Texel const red{255, 0, 0, 255}, green{0, 255, 0, 255};
        PlainTexture::Texel const white{255, 255, 255, 255}, yellow{255, 255, 0, 255};
        textures.texture = rowsInverted
            ? std::make_shared<PlainTexture>(white, yellow, red, green, mg::gl::Texture::Layout::TopRowFirst)
            : std::make_shared<PlainTexture>(red, green, white, yellow);
        plain = std::make_shared<PlainBuffer>();
        auto *const sgTexture = new MirBufferSGTexture;
        sgTexture->setBuffer(plain, textures);
        sgTexture->setTextureSize(QSize(160, 90));
        mirSurface.slots[0].texture = QSharedPointer<QSGTexture>(sgTexture);
        // Texel edges are at the middle of the item: no filtering across them
        item->setSmooth(false);
    }

    void expectColour(QImage const &image, int x, int y, Colour const &colour)
    {
        expectPixel(image, x, y, colour.r, colour.g, colour.b, 255);
    }

    OneTexture textures;
    std::shared_ptr<PlainBuffer> plain;
};

} // namespace

// The item is at (40,30), 160x90: its quarters are 80x45

TEST_F(TransformedBuffers, AnRgbBufferIsShownUprightForEveryTransform)
{
    showPlain();
    for (auto const &c : shownTransforms) {
        SCOPED_TRACE(c.name);
        mirSurface.slots[0].transform = c.transform;

        QImage const image = frame(nullptr);
        expectColour(image, 80, 52, c.shown[0]);
        expectColour(image, 160, 52, c.shown[1]);
        expectColour(image, 80, 97, c.shown[2]);
        expectColour(image, 160, 97, c.shown[3]);
        // Right up to the item's edges, and nothing beyond them
        expectColour(image, 41, 31, c.shown[0]);
        expectColour(image, 198, 118, c.shown[3]);
        expectPixel(image, 38, 75, 0, 0, 255, 255);
        expectPixel(image, 202, 75, 0, 0, 255, 255);
        expectPixel(image, 120, 28, 0, 0, 255, 255);
        expectPixel(image, 120, 122, 0, 0, 255, 255);
    }
}

TEST_F(TransformedBuffers, ATextureWithItsRowsTheOtherWayUpShowsTheSamePicture)
{
    showPlain(true);
    for (auto const &c : shownTransforms) {
        SCOPED_TRACE(c.name);
        mirSurface.slots[0].transform = c.transform;

        QImage const image = frame(nullptr);
        expectColour(image, 80, 52, c.shown[0]);
        expectColour(image, 160, 52, c.shown[1]);
        expectColour(image, 80, 97, c.shown[2]);
        expectColour(image, 160, 97, c.shown[3]);
    }
}

TEST_F(TransformedBuffers, TheSourceRectangleOfATextureWithItsRowsTheOtherWayUp)
{
    showPlain(true);
    // wp_viewport: the top half of the picture (red, green), upright
    mirSurface.slots[0].source = QRectF(0, 0, 1, 0.5);

    QImage image = frame(nullptr);
    expectColour(image, 80, 52, red);
    expectColour(image, 160, 52, green);
    expectColour(image, 80, 97, red);
    expectColour(image, 160, 97, green);

    // The same half, its content turned by 270 degrees: green over red
    mirSurface.slots[0].transform = BufferTransform{false, 3};

    image = frame(nullptr);
    expectColour(image, 80, 52, green);
    expectColour(image, 160, 52, green);
    expectColour(image, 80, 97, red);
    expectColour(image, 160, 97, red);
}

TEST_F(TransformedBuffers, TheClientsSourceRectangleIsAPartOfTheBufferAsItIsStored)
{
    showPlain();
    // wp_viewport: the left half of the buffer (red over white), whose
    // content was turned by 90 degrees: white on the left, red on the right
    mirSurface.slots[0].source = QRectF(0, 0, 0.5, 1);
    mirSurface.slots[0].transform = BufferTransform{false, 1};

    QImage image = frame(nullptr);
    expectColour(image, 80, 52, white);
    expectColour(image, 80, 97, white);
    expectColour(image, 160, 52, red);
    expectColour(image, 160, 97, red);

    // Turned by 270 degrees, the top half of the buffer (red, green) is
    // green over red
    mirSurface.slots[0].source = QRectF(0, 0, 1, 0.5);
    mirSurface.slots[0].transform = BufferTransform{false, 3};

    image = frame(nullptr);
    expectColour(image, 80, 52, green);
    expectColour(image, 160, 52, green);
    expectColour(image, 80, 97, red);
    expectColour(image, 160, 97, red);
}

TEST_F(TransformedBuffers, CroppedByItsItem)
{
    showPlain();
    // The item shows the left half of the extent, at the same scale. Content
    // turned by 90 degrees: the left half of the content is the lower half
    // of the buffer, its top at the buffer's left (white over yellow)
    mirSurface.slots[0].transform = BufferTransform{false, 1};
    item->setFillMode(MirSurfaceItem::PadOrCrop);
    item->setSize(QSizeF(80, 90));

    QImage const image = frame(nullptr);
    expectColour(image, 60, 52, white);
    expectColour(image, 100, 52, white);
    expectColour(image, 60, 97, yellow);
    expectColour(image, 100, 97, yellow);
    expectPixel(image, 124, 75, 0, 0, 255, 255);
}

TEST_F(TransformedBuffers, FadesWithItsWindow)
{
    showPlain();
    mirSurface.slots[0].transform = BufferTransform{false, 1};
    turner->setOpacity(0.5);

    QImage const image = frame(nullptr);
    // White and red, half over the blue background
    expectPixel(image, 80, 52, 128, 128, 255, 255);
    expectPixel(image, 160, 52, 128, 0, 128, 255);
}

TEST_F(TransformedBuffers, TurnedWithTheShellAsWell)
{
    showPlain();
    // Content turned by 270 degrees (shown: green, yellow over red, white),
    // in an item the shell turned a quarter clockwise about the window's
    // centre (160,120): x 160..250, y 0..160. The item's top left is now at
    // the top right
    mirSurface.slots[0].transform = BufferTransform{false, 3};
    turner->setRotation(90);

    QImage const image = frame(nullptr);
    expectColour(image, 227, 40, green);
    expectColour(image, 227, 120, yellow);
    expectColour(image, 182, 40, red);
    expectColour(image, 182, 120, white);
}

TEST_F(TransformedBuffers, BackToTheDefaultNodeWhenTheTransformGoes)
{
    showPlain();
    mirSurface.slots[0].transform = BufferTransform{false, 2};
    QImage image = frame(nullptr);
    expectColour(image, 80, 52, yellow);

    mirSurface.slots[0].transform = BufferTransform{};
    image = frame(nullptr);
    expectColour(image, 80, 52, red);
    expectColour(image, 160, 97, yellow);
}

TEST_F(ExternalImages, TurnedByItsClient)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;

    // Rows of red, green, white and nothing. Content turned by 90 degrees:
    // the buffer's bottom row is the left column of the picture (four
    // columns of 40 pixels)
    mirSurface.slots[0].transform = BufferTransform{false, 1};
    QImage image = frame(nullptr);
    expectPixel(image, 60, 75, 0, 0, 0, 0);
    expectPixel(image, 100, 75, 255, 255, 255, 255);
    expectPixel(image, 140, 75, 0, 255, 0, 255);
    expectPixel(image, 180, 75, 255, 0, 0, 255);
    expectPixel(image, 180, 32, 255, 0, 0, 255);
    expectPixel(image, 180, 118, 255, 0, 0, 255);
    EXPECT_EQ(0, texture->boundForMirsShader);

    // By 270 degrees: the buffer's top row is the left column
    mirSurface.slots[0].transform = BufferTransform{false, 3};
    image = frame(nullptr);
    expectPixel(image, 60, 75, 255, 0, 0, 255);
    expectPixel(image, 100, 75, 0, 255, 0, 255);
    expectPixel(image, 140, 75, 255, 255, 255, 255);
    expectPixel(image, 180, 75, 0, 0, 0, 0);

    // Half way round: the rows from the bottom up (22.5 pixels each)
    mirSurface.slots[0].transform = BufferTransform{false, 2};
    image = frame(nullptr);
    expectPixel(image, 120, 41, 0, 0, 0, 0);
    expectPixel(image, 120, 63, 255, 255, 255, 255);
    expectPixel(image, 120, 86, 0, 255, 0, 255);
    expectPixel(image, 120, 108, 255, 0, 0, 255);

    // Mirrored left to right and turned by 90 degrees: the top row is the
    // left column, as when turned by 270 degrees (the rows have one colour)
    mirSurface.slots[0].transform = BufferTransform{true, 1};
    image = frame(nullptr);
    expectPixel(image, 60, 75, 255, 0, 0, 255);
    expectPixel(image, 180, 75, 0, 0, 0, 0);
}

TEST_F(ExternalImages, OneWithItsRowsTheOtherWayUp)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    // The texture's rows are red, green, white and nothing from row 0 on;
    // with the y_invert flag row 0 is the bottom of the picture
    texture->rowLayout = mg::gl::Texture::Layout::TopRowFirst;

    QImage image = frame(nullptr);
    expectPixel(image, 120, 41, 0, 0, 0, 0);
    expectPixel(image, 120, 63, 255, 255, 255, 255);
    expectPixel(image, 120, 86, 0, 255, 0, 255);
    expectPixel(image, 120, 108, 255, 0, 0, 255);

    // wp_viewport: the top half of the picture, which is nothing over white
    mirSurface.slots[0].source = QRectF(0, 0, 1, 0.5);
    image = frame(nullptr);
    expectPixel(image, 120, 52, 0, 0, 0, 0);
    expectPixel(image, 120, 97, 255, 255, 255, 255);
}

TEST_F(ExternalImages, TurnedByItsClientWithASourceRectangle)
{
    std::string whyNot;
    if (!show(fourccNV12, &whyNot))
        GTEST_SKIP() << whyNot;
    // wp_viewport: the top two of the four rows (a decoder's picture without
    // its padding rows), content turned by 270 degrees: red on the left,
    // green on the right
    mirSurface.slots[0].source = QRectF(0, 0, 1, 0.5);
    mirSurface.slots[0].transform = BufferTransform{false, 3};

    QImage const image = frame(nullptr);
    expectPixel(image, 45, 75, 255, 0, 0, 255);
    expectPixel(image, 115, 75, 255, 0, 0, 255);
    expectPixel(image, 125, 75, 0, 255, 0, 255);
    expectPixel(image, 195, 75, 0, 255, 0, 255);
}

TEST_F(ProtectedContent, TurnedByItsClientGoesAsItIsStoredToASinkThatOnlyShowsUprightBuffers)
{
    // That sink cannot turn it back: it shows the buffer as it is stored, in
    // the item's box, rather than nothing at all
    mirSurface.slots[0].transform = BufferTransform{false, 3};

    std::vector<ClientBufferPassthrough::Element> elements;
    bool hears = false;
    QImage const image = frame(&elements, &hears);

    expectPixel(image, 120, 75, 0, 0, 0, 0);
    EXPECT_TRUE(hears);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(buffer, elements[0].buffer);
    EXPECT_EQ((mir::geometry::Rectangle{{40, 30}, {160, 90}}), elements[0].position);

    // The whole-buffer sink can still show it when the two turns cancel.
    clientPosted = false;
    turner->setRotation(90);
    QImage const upright = frame(&elements);
    expectPixel(upright, 205, 80, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(buffer, elements[0].buffer);
    EXPECT_EQ((mir::geometry::Rectangle{{160, 0}, {90, 160}}), elements[0].position);
}

TEST_F(ProtectedContent, TurnedByItsClientGoesToASinkThatCanPlace)
{
    ClientBufferPassthrough::instance().setCanPlace(window.data(), true);
    // Content turned by 270 degrees in its buffer (a decoder's frames for a
    // display held the other way): the sink turns the buffer by 270 degrees
    // clockwise, in the item's own box
    mirSurface.slots[0].transform = BufferTransform{false, 3};

    std::vector<ClientBufferPassthrough::Element> elements;
    std::vector<ClientBufferPassthrough::Placement> placements;
    QImage const image = frame(&elements, &placements, nullptr);

    expectPixel(image, 120, 75, 0, 0, 0, 0);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(QRect(40, 30, 160, 90), placements[0].position);
    EXPECT_EQ(270, placements[0].rotation);
    EXPECT_FALSE(placements[0].mirrored);
    EXPECT_TRUE(placements[0].source.isEmpty());

    // The shell turned a quarter clockwise as well: upright again, and the
    // sink is given the buffer as it is
    turner->setRotation(90);
    frame(&elements, &placements, nullptr);
    ASSERT_EQ(1u, elements.size());
    EXPECT_EQ(QRect(160, 0, 90, 160), placements[0].position);
    EXPECT_EQ(0, placements[0].rotation);
    EXPECT_FALSE(placements[0].mirrored);
    EXPECT_TRUE(placements[0].plain());
}

#endif // QTMIR_TEST_EXTERNAL_IMAGES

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
