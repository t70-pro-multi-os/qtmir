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

#ifndef QTMIR_BUFFERTRANSFORM_H
#define QTMIR_BUFFERTRANSFORM_H

#include <QPointF>
#include <QRectF>

#include <array>

namespace qtmir {

/*
 * What a client did to the content of its buffer before it attached it
 * (wl_surface.set_buffer_transform; Mir's Renderable::mirror_mode() and
 * orientation()): mirrored left to right first, then turned counter-clockwise
 * by a number of quarter turns. A buffer whose content was turned by 90
 * degrees is as wide as its surface is high, and the top left of what the
 * surface shows is at the buffer's bottom left.
 *
 * Whoever draws the buffer undoes it: the surface's extent shows the content
 * upright.
 */
struct BufferTransform
{
    bool mirrored{false};
    // Quarter turns counter-clockwise, 0 to 3
    int quarterTurns{0};

    bool upright() const { return !mirrored && quarterTurns == 0; }

    bool operator==(const BufferTransform &other) const
    {
        return mirrored == other.mirrored && quarterTurns == other.quarterTurns;
    }
    bool operator!=(const BufferTransform &other) const { return !(*this == other); }

    // This transform for a texture whose rows are the other way up (Mir's
    // Texture::Layout::TopRowFirst): the texture row of every point of the
    // buffer is the opposite one. Mirrored top to bottom after the turn is
    // mirrored left to right before the opposite turn and half a turn.
    BufferTransform withRowsInverted() const
    {
        return BufferTransform{!mirrored, (2 - quarterTurns) & 3};
    }

    // Where a point of the upright content is in the buffer. Both in unit
    // squares: (0,0) the top left, (1,1) the bottom right.
    QPointF toBuffer(const QPointF &shown) const
    {
        qreal x = mirrored ? 1 - shown.x() : shown.x();
        const qreal y = shown.y();
        switch (quarterTurns & 3) {
        case 1: return QPointF(y, 1 - x);
        case 2: return QPointF(1 - x, 1 - y);
        case 3: return QPointF(1 - y, x);
        default: return QPointF(x, y);
        }
    }

    // The part of the buffer that holds a part of the upright content
    QRectF toBuffer(const QRectF &shown) const
    {
        return QRectF(toBuffer(shown.topLeft()), toBuffer(shown.bottomRight())).normalized();
    }

    // The points of `source` (a rectangle of the buffer, in the texture's
    // normalised coordinates) that are drawn at the top left, top right,
    // bottom left and bottom right corner of the place it is shown upright in
    std::array<QPointF, 4> textureCorners(const QRectF &source) const
    {
        static const QPointF corners[4] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        std::array<QPointF, 4> result;
        for (int i = 0; i < 4; i++) {
            const QPointF inBuffer = toBuffer(corners[i]);
            result[i] = QPointF(source.x() + inBuffer.x() * source.width(),
                                source.y() + inBuffer.y() * source.height());
        }
        return result;
    }

    // The corners of `target` (the place a part of the buffer is shown
    // upright in) at which that part's own top left, top right and bottom
    // left corner are drawn: where the buffer's x and y axes run on screen
    std::array<QPointF, 3> bufferAxes(const QRectF &target) const
    {
        const QPointF targetCorners[4] = {target.topLeft(), target.topRight(),
                                          target.bottomLeft(), target.bottomRight()};
        static const QPointF corners[4] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        std::array<QPointF, 3> result;
        for (int stored = 0; stored < 3; stored++) {
            for (int shown = 0; shown < 4; shown++) {
                if (toBuffer(corners[shown]) == corners[stored])
                    result[stored] = targetCorners[shown];
            }
        }
        return result;
    }
};

} // namespace qtmir

#endif // QTMIR_BUFFERTRANSFORM_H
