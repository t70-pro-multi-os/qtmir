/*
 * Copyright (C) 2024 UBports Foundation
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

#include <gtest/gtest.h>

// the test subject
#include <QtMir/Application/mirsurfaceitem.h>

using namespace qtmir;

namespace {

const qreal tolerance = 1e-6;

void expectRect(const QRectF &actual, qreal x, qreal y, qreal w, qreal h)
{
    EXPECT_NEAR(actual.x(), x, tolerance);
    EXPECT_NEAR(actual.y(), y, tolerance);
    EXPECT_NEAR(actual.width(), w, tolerance);
    EXPECT_NEAR(actual.height(), h, tolerance);
}

} // namespace

// Cases 1-3 pin the formulas MirSurfaceItem::updatePaintNode used before the node tree
// was unified, so the primary's mapping is unchanged for a surface at offset (0,0).

TEST(MirSurfaceItemGeometry, StretchMapsPrimaryOntoWholeItem)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(400, 300),
                                                        QRectF(0, 0, 200, 150),
                                                        MirSurfaceItem::Stretch,
                                                        &placement));
    expectRect(placement.targetRect, 0, 0, 200, 150);
    expectRect(placement.subSourceRect, 0, 0, 1, 1);
}

TEST(MirSurfaceItemGeometry, PadOrCropCropsPrimaryToItem)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(400, 300),
                                                        QRectF(0, 0, 200, 150),
                                                        MirSurfaceItem::PadOrCrop,
                                                        &placement));
    expectRect(placement.targetRect, 0, 0, 200, 150);
    expectRect(placement.subSourceRect, 0, 0, 0.5, 0.5);
}

TEST(MirSurfaceItemGeometry, PadOrCropDoesNotUpscaleASmallTexture)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(100, 100),
                                                        QRectF(0, 0, 200, 150),
                                                        MirSurfaceItem::PadOrCrop,
                                                        &placement));
    expectRect(placement.targetRect, 0, 0, 100, 100);
    expectRect(placement.subSourceRect, 0, 0, 1, 1);
}

TEST(MirSurfaceItemGeometry, SubsurfaceOverflowingBottomRightIsCropped)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(380, 280, 40, 40),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(400, 300),
                                                        QRectF(0, 0, 400, 300),
                                                        MirSurfaceItem::Stretch,
                                                        &placement));
    expectRect(placement.targetRect, 380, 280, 20, 20);
    expectRect(placement.subSourceRect, 0, 0, 0.5, 0.5);
}

// A CSD shadow at a negative offset. The only case producing a non-zero
// subSourceRect origin.
TEST(MirSurfaceItemGeometry, SubsurfaceOverflowingTopLeftOffsetsTheSource)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(-20, -10, 40, 30),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(400, 300),
                                                        QRectF(0, 0, 400, 300),
                                                        MirSurfaceItem::Stretch,
                                                        &placement));
    expectRect(placement.targetRect, 0, 0, 20, 20);
    expectRect(placement.subSourceRect, 0.5, 1.0 / 3.0, 0.5, 2.0 / 3.0);
}

TEST(MirSurfaceItemGeometry, SubsurfaceScalesWithThePrimaryInStretch)
{
    MirSurfaceItem::TexturePlacement placement;
    ASSERT_TRUE(MirSurfaceItem::computeTexturePlacement(QRectF(100, 50, 80, 60),
                                                        QRectF(0, 0, 400, 300),
                                                        QSize(400, 300),
                                                        QRectF(0, 0, 200, 150),
                                                        MirSurfaceItem::Stretch,
                                                        &placement));
    expectRect(placement.targetRect, 50, 25, 40, 30);
    expectRect(placement.subSourceRect, 0, 0, 1, 1);
}

TEST(MirSurfaceItemGeometry, FullyOffscreenSubsurfaceGetsNoNode)
{
    MirSurfaceItem::TexturePlacement placement;
    EXPECT_FALSE(MirSurfaceItem::computeTexturePlacement(QRectF(500, 500, 40, 40),
                                                         QRectF(0, 0, 400, 300),
                                                         QSize(400, 300),
                                                         QRectF(0, 0, 400, 300),
                                                         MirSurfaceItem::Stretch,
                                                         &placement));
}

TEST(MirSurfaceItemGeometry, DegenerateInputsAreRejected)
{
    MirSurfaceItem::TexturePlacement placement;

    // Empty extent
    EXPECT_FALSE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 0, 0),
                                                         QRectF(0, 0, 400, 300),
                                                         QSize(400, 300),
                                                         QRectF(0, 0, 400, 300),
                                                         MirSurfaceItem::Stretch,
                                                         &placement));
    // Empty item
    EXPECT_FALSE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                         QRectF(0, 0, 400, 300),
                                                         QSize(400, 300),
                                                         QRectF(0, 0, 0, 0),
                                                         MirSurfaceItem::Stretch,
                                                         &placement));
    // Empty primary extent: would divide by zero
    EXPECT_FALSE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                         QRectF(0, 0, 0, 0),
                                                         QSize(400, 300),
                                                         QRectF(0, 0, 400, 300),
                                                         MirSurfaceItem::Stretch,
                                                         &placement));
    // Empty texture, PadOrCrop: would divide by zero
    EXPECT_FALSE(MirSurfaceItem::computeTexturePlacement(QRectF(0, 0, 400, 300),
                                                         QRectF(0, 0, 400, 300),
                                                         QSize(0, 0),
                                                         QRectF(0, 0, 400, 300),
                                                         MirSurfaceItem::PadOrCrop,
                                                         &placement));
}

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
// Where a buffer the scene leaves a hole for (protected video) is in the window, for the
// sink that shows it below the frame. The texture's own axes are the item's; the item is
// upright, turned by quarter turns (the shell turned in the scene) or mirrored.

namespace {

const MirSurfaceItem::TexturePlacement wholeAt(const QRectF &target)
{
    return MirSurfaceItem::TexturePlacement{target, QRectF(0, 0, 1, 1)};
}

// The item's (0,0) at (x,y) in the window, turned clockwise by degrees around it
QTransform turned(qreal degrees, qreal x, qreal y)
{
    QTransform t;
    t.translate(x, y);
    t.rotate(degrees);
    return t;
}

} // namespace

TEST(MirSurfaceItemPassThrough, UprightWholeBufferIsPlain)
{
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                            QSize(1920, 1080),
                                                            QTransform::fromTranslate(100, 50),
                                                            QSize(),
                                                            &where));
    EXPECT_EQ(QRect(100, 50, 400, 300), where.position);
    EXPECT_TRUE(where.source.isEmpty());
    EXPECT_FALSE(where.mirrored);
    EXPECT_EQ(0, where.rotation);
    EXPECT_TRUE(where.plain());
}

TEST(MirSurfaceItemPassThrough, ScaledByTheSceneAndTheDevicePixelRatio)
{
    // Half size in the scene (a window in the spread), two pixels per unit
    QTransform t = QTransform::fromScale(0.5, 0.5) * QTransform::fromTranslate(10, 20) * QTransform::fromScale(2, 2);
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                            QSize(1920, 1080), t, QSize(), &where));
    EXPECT_EQ(QRect(20, 40, 400, 300), where.position);
    EXPECT_TRUE(where.plain());
}

TEST(MirSurfaceItemPassThrough, QuarterTurns)
{
    // The item's rect is 400x300; its origin is put so that the box stays in sight
    struct { qreal degrees; qreal x, y; QRect box; int rotation; } const cases[] = {
        {0,   100, 50,  QRect(100, 50, 400, 300), 0},
        // x runs down, y runs left: the box lies left of the origin
        {90,  500, 50,  QRect(200, 50, 300, 400), 90},
        {180, 500, 350, QRect(100, 50, 400, 300), 180},
        // x runs up, y runs right: the box lies above the origin
        {270, 100, 450, QRect(100, 50, 300, 400), 270},
        {-90, 100, 450, QRect(100, 50, 300, 400), 270},
    };
    for (auto const &c : cases) {
        MirSurfaceItem::PassThroughPlacement where;
        ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                                QSize(1920, 1080),
                                                                turned(c.degrees, c.x, c.y),
                                                                QSize(),
                                                                &where)) << c.degrees;
        EXPECT_EQ(c.box, where.position) << c.degrees;
        EXPECT_EQ(c.rotation, where.rotation) << c.degrees;
        EXPECT_FALSE(where.mirrored) << c.degrees;
        EXPECT_TRUE(where.source.isEmpty()) << c.degrees;
        EXPECT_EQ(c.rotation == 0, where.plain()) << c.degrees;
    }
}

TEST(MirSurfaceItemPassThrough, MirroredIsAFlipBeforeTheTurn)
{
    // Flipped left to right about the item's own left edge, then turned
    struct { qreal degrees; int rotation; } const cases[] = {{0, 0}, {90, 90}, {180, 180}, {270, 270}};
    for (auto const &c : cases) {
        QTransform t = QTransform::fromScale(-1, 1) * turned(c.degrees, 1000, 1000);
        MirSurfaceItem::PassThroughPlacement where;
        ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                                QSize(1920, 1080), t, QSize(), &where)) << c.degrees;
        EXPECT_TRUE(where.mirrored) << c.degrees;
        EXPECT_EQ(c.rotation, where.rotation) << c.degrees;
        EXPECT_FALSE(where.plain()) << c.degrees;
    }
}

TEST(MirSurfaceItemPassThrough, PartWayThroughARotationIsRefused)
{
    MirSurfaceItem::PassThroughPlacement where;
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(1920, 1080), turned(30, 500, 500), QSize(), &where));
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(1920, 1080), turned(89, 500, 500), QSize(), &where));
    // Sheared
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(1920, 1080), QTransform(1, 0, 0.3, 1, 0, 0),
                                                             QSize(), &where));
    // Flattened to nothing
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(1920, 1080), QTransform::fromScale(0, 1),
                                                             QSize(), &where));
}

TEST(MirSurfaceItemPassThrough, CroppedTextureGivesItsPartOfTheBuffer)
{
    // The item shows the middle half of the texture's width (PadOrCrop, or a wp_viewport source)
    MirSurfaceItem::TexturePlacement placement{QRectF(0, 0, 200, 300), QRectF(0.25, 0, 0.5, 1)};
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(placement, QSize(1920, 1080),
                                                            QTransform(), QSize(), &where));
    EXPECT_EQ(QRect(0, 0, 200, 300), where.position);
    expectRect(where.source, 480, 0, 960, 1080);
    EXPECT_FALSE(where.plain());
}

TEST(MirSurfaceItemPassThrough, DecoderPaddingRowsAreLeftOut)
{
    // 1920x1088 buffer of which the client shows 1920x1080 (wp_viewport source)
    MirSurfaceItem::TexturePlacement placement{QRectF(0, 0, 1920, 1080), QRectF(0, 0, 1, 1080.0 / 1088.0)};
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(placement, QSize(1920, 1088),
                                                            QTransform(), QSize(1920, 1200), &where));
    EXPECT_EQ(QRect(0, 0, 1920, 1080), where.position);
    expectRect(where.source, 0, 0, 1920, 1080);
}

TEST(MirSurfaceItemPassThrough, CutToTheWindowUpright)
{
    // 400x300 shown from a 800x600 buffer, a quarter of it off the left edge of the window
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                            QSize(800, 600),
                                                            QTransform::fromTranslate(-100, 50),
                                                            QSize(1000, 1000),
                                                            &where));
    EXPECT_EQ(QRect(0, 50, 300, 300), where.position);
    expectRect(where.source, 200, 0, 600, 600);

    // The same without a window to cut to: left as it is
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                            QSize(800, 600),
                                                            QTransform::fromTranslate(-100, 50),
                                                            QSize(),
                                                            &where));
    EXPECT_EQ(QRect(-100, 50, 400, 300), where.position);
    EXPECT_TRUE(where.plain());
}

TEST(MirSurfaceItemPassThrough, CutToTheWindowTurned)
{
    // Turned a quarter clockwise: the texture's x runs down the window. The box is
    // x 200..500, y 900..1300 in a window 1000 high, so the last 300 of the 400 along
    // the texture's x (three quarters of the buffer's width) are below the window.
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                            QSize(800, 600),
                                                            turned(90, 500, 900),
                                                            QSize(1000, 1000),
                                                            &where));
    EXPECT_EQ(QRect(200, 900, 300, 100), where.position);
    EXPECT_EQ(90, where.rotation);
    expectRect(where.source, 0, 0, 200, 600);
}

TEST(MirSurfaceItemPassThrough, NothingInTheWindow)
{
    MirSurfaceItem::PassThroughPlacement where;
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(800, 600),
                                                             QTransform::fromTranslate(2000, 0),
                                                             QSize(1000, 1000),
                                                             &where));
    // No buffer, no rect
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 400, 300)),
                                                             QSize(), QTransform(), QSize(), &where));
    EXPECT_FALSE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF()),
                                                             QSize(800, 600), QTransform(), QSize(), &where));
}

TEST(MirSurfaceItemPassThrough, EdgesGoToWholePixelsTogether)
{
    // 10.4 .. 110.6 is 100.2 wide: the edges round to 10 and 111, as the hole's do
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(wholeAt(QRectF(0, 0, 100.2, 50)),
                                                            QSize(800, 600),
                                                            QTransform::fromTranslate(10.4, 0),
                                                            QSize(),
                                                            &where));
    EXPECT_EQ(QRect(10, 0, 101, 50), where.position);
}

// What each kind of sink is asked (passThroughPlacement()): the scene graph
// asks in every frame, with the item's place in that frame

TEST(MirSurfaceItemPassThrough, ASinkThatOnlyShowsWholeBuffersGetsTheWholeBoxOrNothing)
{
    // The client shows 1920x1080 of its 1920x1088 buffer; the item all of that
    const MirSurfaceItem::TexturePlacement placement{QRectF(0, 0, 400, 300), QRectF(0, 0, 1, 1080.0 / 1088.0)};
    const QRectF all(0, 0, 1, 1);
    MirSurfaceItem::PassThroughPlacement where;
    // Upright, partly outside the window: not cut, nothing said of the source
    ASSERT_TRUE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1920, 1088),
                                                     QTransform::fromTranslate(-100, 50), QSize(1000, 1000),
                                                     false, &where));
    EXPECT_EQ(QRect(-100, 50, 400, 300), where.position);
    EXPECT_TRUE(where.plain());
    // Turned, or showing a part of the client's picture: not for that sink
    EXPECT_FALSE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1920, 1088),
                                                      turned(90, 500, 50), QSize(1000, 1000), false, &where));
    EXPECT_FALSE(MirSurfaceItem::passThroughPlacement(placement, QRectF(0, 0, 0.5, 1), QSize(1920, 1088),
                                                      QTransform::fromTranslate(100, 50), QSize(1000, 1000),
                                                      false, &where));
}

TEST(MirSurfaceItemPassThrough, ASinkThatPlacesGetsTheSameItemCutAndTurned)
{
    const MirSurfaceItem::TexturePlacement placement{QRectF(0, 0, 400, 300), QRectF(0, 0, 1, 1080.0 / 1088.0)};
    const QRectF all(0, 0, 1, 1);
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1920, 1088),
                                                     QTransform::fromTranslate(-100, 50), QSize(1000, 1000),
                                                     true, &where));
    EXPECT_EQ(QRect(0, 50, 300, 300), where.position);
    expectRect(where.source, 480, 0, 1440, 1080);
    EXPECT_EQ(0, where.rotation);
    ASSERT_TRUE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1920, 1088),
                                                     turned(90, 500, 50), QSize(1000, 1000), true, &where));
    EXPECT_EQ(QRect(200, 50, 300, 400), where.position);
    EXPECT_EQ(90, where.rotation);
}
#endif

// A buffer whose content its client turned or mirrored (wl_surface.set_buffer_transform):
// mirrored left to right first, then turned counter-clockwise. The item shows it upright.

namespace {

struct TransformCase
{
    const char *name;
    BufferTransform transform;
    // The buffer's corner (0 or 1 along x and y) drawn at the top left, top right,
    // bottom left and bottom right of the place the content is shown in
    QPointF corners[4];
    // Where the part (0.1, 0.2) 0.3 x 0.4 of the upright content is in the buffer
    QRectF part;
};

const QPointF topLeft(0, 0), topRight(1, 0), bottomLeft(0, 1), bottomRight(1, 1);

// Turned by 90 degrees, the top left of the content is at the buffer's bottom left
const TransformCase transformCases[] = {
    {"normal",      {false, 0}, {topLeft, topRight, bottomLeft, bottomRight}, QRectF(0.1, 0.2, 0.3, 0.4)},
    {"90",          {false, 1}, {bottomLeft, topLeft, bottomRight, topRight}, QRectF(0.2, 0.6, 0.4, 0.3)},
    {"180",         {false, 2}, {bottomRight, bottomLeft, topRight, topLeft}, QRectF(0.6, 0.4, 0.3, 0.4)},
    {"270",         {false, 3}, {topRight, bottomRight, topLeft, bottomLeft}, QRectF(0.4, 0.1, 0.4, 0.3)},
    {"flipped",     {true, 0},  {topRight, topLeft, bottomRight, bottomLeft}, QRectF(0.6, 0.2, 0.3, 0.4)},
    {"flipped 90",  {true, 1},  {topLeft, bottomLeft, topRight, bottomRight}, QRectF(0.2, 0.1, 0.4, 0.3)},
    {"flipped 180", {true, 2},  {bottomLeft, bottomRight, topLeft, topRight}, QRectF(0.1, 0.4, 0.3, 0.4)},
    {"flipped 270", {true, 3},  {bottomRight, topRight, bottomLeft, topLeft}, QRectF(0.4, 0.6, 0.4, 0.3)},
};

} // namespace

TEST(BufferTransformGeometry, UprightIsOnlyTheNormalTransform)
{
    for (auto const &c : transformCases)
        EXPECT_EQ(c.transform.upright(), QByteArray(c.name) == "normal") << c.name;
}

TEST(BufferTransformGeometry, EachCornerOfTheTargetSamplesTheBufferCornerShownThere)
{
    for (auto const &c : transformCases) {
        const auto corners = c.transform.textureCorners(QRectF(0, 0, 1, 1));
        for (int i = 0; i < 4; i++) {
            EXPECT_NEAR(corners[i].x(), c.corners[i].x(), tolerance) << c.name << " corner " << i;
            EXPECT_NEAR(corners[i].y(), c.corners[i].y(), tolerance) << c.name << " corner " << i;
        }
    }
}

TEST(BufferTransformGeometry, TextureCornersStayWithinTheSourceRectangle)
{
    // The client shows the part (0.25, 0.5) 0.5 x 0.25 of its buffer
    const QRectF source(0.25, 0.5, 0.5, 0.25);
    for (auto const &c : transformCases) {
        const auto corners = c.transform.textureCorners(source);
        for (int i = 0; i < 4; i++) {
            EXPECT_NEAR(corners[i].x(), 0.25 + c.corners[i].x() * 0.5, tolerance) << c.name << " corner " << i;
            EXPECT_NEAR(corners[i].y(), 0.5 + c.corners[i].y() * 0.25, tolerance) << c.name << " corner " << i;
        }
    }
}

TEST(BufferTransformGeometry, APartOfTheContentIsMappedIntoTheBuffer)
{
    for (auto const &c : transformCases) {
        SCOPED_TRACE(c.name);
        const QRectF part = c.transform.toBuffer(QRectF(0.1, 0.2, 0.3, 0.4));
        expectRect(part, c.part.x(), c.part.y(), c.part.width(), c.part.height());
        // All of the content is all of the buffer
        const QRectF all = c.transform.toBuffer(QRectF(0, 0, 1, 1));
        expectRect(all, 0, 0, 1, 1);
    }
}

TEST(BufferTransformGeometry, WithRowsInvertedEveryPointIsInTheOppositeRow)
{
    const QPointF points[] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0.1, 0.2}, {0.7, 0.4}};
    for (auto const &c : transformCases) {
        const BufferTransform inverted = c.transform.withRowsInverted();
        for (auto const &point : points) {
            const QPointF stored = c.transform.toBuffer(point);
            const QPointF inTexture = inverted.toBuffer(point);
            EXPECT_NEAR(inTexture.x(), stored.x(), tolerance) << c.name;
            EXPECT_NEAR(inTexture.y(), 1 - stored.y(), tolerance) << c.name;
        }
        // Twice is the transform itself
        EXPECT_TRUE(inverted.withRowsInverted() == c.transform) << c.name;
    }
}

TEST(BufferTransformGeometry, TheBufferAxesStartWhereItsTopLeftIsShown)
{
    const QRectF target(10, 20, 300, 400);
    const QPointF targetCorners[4] = {target.topLeft(), target.topRight(), target.bottomLeft(), target.bottomRight()};
    for (auto const &c : transformCases) {
        const auto axes = c.transform.bufferAxes(target);
        // axes: where the buffer's top left, top right and bottom left are drawn
        const QPointF stored[3] = {topLeft, topRight, bottomLeft};
        for (int a = 0; a < 3; a++) {
            int shownAt = -1;
            for (int i = 0; i < 4; i++) {
                if (c.corners[i] == stored[a])
                    shownAt = i;
            }
            ASSERT_GE(shownAt, 0);
            EXPECT_EQ(axes[a], targetCorners[shownAt]) << c.name << " axis point " << a;
        }
    }
}

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH
namespace {

MirSurfaceItem::TexturePlacement wholeTransformedAt(const QRectF &target, const BufferTransform &transform)
{
    return MirSurfaceItem::TexturePlacement{target, QRectF(0, 0, 1, 1), transform};
}

} // namespace

TEST(MirSurfaceItemPassThrough, ABufferTransformIsTheSinksRotationAndMirroring)
{
    // The sink flips left to right first and then turns clockwise; a client that
    // turned its content counter-clockwise has it turned back clockwise by as much,
    // and one that mirrored it first has that undone last: the opposite quarter turn
    struct { BufferTransform transform; bool mirrored; int rotation; } const cases[] = {
        {{false, 0}, false, 0},
        {{false, 1}, false, 90},
        {{false, 2}, false, 180},
        {{false, 3}, false, 270},
        {{true, 0},  true,  0},
        {{true, 1},  true,  270},
        {{true, 2},  true,  180},
        {{true, 3},  true,  90},
    };
    for (auto const &c : cases) {
        SCOPED_TRACE(testing::Message() << "mirrored " << c.transform.mirrored
                                        << " quarter turns " << c.transform.quarterTurns);
        MirSurfaceItem::PassThroughPlacement where;
        ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(
            wholeTransformedAt(QRectF(0, 0, 400, 300), c.transform), QSize(1080, 1920),
            QTransform::fromTranslate(100, 50), QSize(), &where));
        // The item is not turned: the box is its own
        EXPECT_EQ(QRect(100, 50, 400, 300), where.position);
        EXPECT_TRUE(where.source.isEmpty());
        EXPECT_EQ(c.mirrored, where.mirrored);
        EXPECT_EQ(c.rotation, where.rotation);
        EXPECT_EQ(c.transform.upright(), where.plain());
    }
}

TEST(MirSurfaceItemPassThrough, ABufferTransformAndTheShellsTurnAddUp)
{
    // Content turned by 90 degrees in its buffer, in an item the shell turned a
    // quarter clockwise: the sink turns the buffer half way round
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(
        wholeTransformedAt(QRectF(0, 0, 400, 300), BufferTransform{false, 1}), QSize(1080, 1920),
        turned(90, 500, 50), QSize(), &where));
    EXPECT_EQ(QRect(200, 50, 300, 400), where.position);
    EXPECT_FALSE(where.mirrored);
    EXPECT_EQ(180, where.rotation);

    // Turned by 270 degrees in its buffer, the shell's quarter turn brings it upright
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(
        wholeTransformedAt(QRectF(0, 0, 400, 300), BufferTransform{false, 3}), QSize(1080, 1920),
        turned(90, 500, 50), QSize(), &where));
    EXPECT_FALSE(where.mirrored);
    EXPECT_EQ(0, where.rotation);
    EXPECT_TRUE(where.plain());
}

TEST(MirSurfaceItemPassThrough, CutToTheWindowWithABufferTransform)
{
    // A 600x800 buffer whose content was turned by 90 degrees, shown 400x300 with its
    // left quarter off the window. The left of the content is the bottom of the buffer:
    // the lowest quarter of the buffer's rows is cut
    MirSurfaceItem::PassThroughPlacement where;
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(
        wholeTransformedAt(QRectF(0, 0, 400, 300), BufferTransform{false, 1}), QSize(600, 800),
        QTransform::fromTranslate(-100, 50), QSize(1000, 1000), &where));
    EXPECT_EQ(QRect(0, 50, 300, 300), where.position);
    EXPECT_EQ(90, where.rotation);
    expectRect(where.source, 0, 0, 600, 600);

    // Turned by 270 degrees, the left of the content is the top of the buffer
    ASSERT_TRUE(MirSurfaceItem::computePassThroughPlacement(
        wholeTransformedAt(QRectF(0, 0, 400, 300), BufferTransform{false, 3}), QSize(600, 800),
        QTransform::fromTranslate(-100, 50), QSize(1000, 1000), &where));
    EXPECT_EQ(270, where.rotation);
    expectRect(where.source, 0, 200, 600, 600);
}

TEST(MirSurfaceItemPassThrough, ASinkThatOnlyShowsWholeUprightBuffersGetsATurnedOneAsItIsStored)
{
    const QRectF all(0, 0, 1, 1);
    MirSurfaceItem::PassThroughPlacement where;
    for (auto const &c : transformCases) {
        const auto placement = wholeTransformedAt(QRectF(0, 0, 400, 300), c.transform);
        // The whole buffer in the item's box, not turned or mirrored back
        ASSERT_TRUE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1080, 1920),
                                                         QTransform::fromTranslate(100, 50), QSize(1000, 1000),
                                                         false, &where)) << c.name;
        EXPECT_TRUE(where.plain()) << c.name;
        EXPECT_EQ(QRect(100, 50, 400, 300), where.position) << c.name;
        // One that places takes them all
        EXPECT_TRUE(MirSurfaceItem::passThroughPlacement(placement, all, QSize(1080, 1920),
                                                         QTransform::fromTranslate(100, 50), QSize(1000, 1000),
                                                         true, &where)) << c.name;
    }
}
#endif
