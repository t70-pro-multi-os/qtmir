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

#ifndef QTMIR_CLIENTBUFFERPASSTHROUGH_H
#define QTMIR_CLIENTBUFFERPASSTHROUGH_H

#include <mir/version.h>

#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 20, 0) && __has_include(<mir/graphics/client_buffer_passthrough.h>)
#define QTMIR_CLIENT_BUFFER_PASSTHROUGH 1
#include <mir/graphics/client_buffer_passthrough.h>
#else
#define QTMIR_CLIENT_BUFFER_PASSTHROUGH 0
#endif

// Mir with ClientBufferPassthroughSink::Placement, and the sink's can_place()
// and place_below() (mir2 patch 4012).
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH && defined(MIR_GRAPHICS_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT)
#define QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT 1
#else
#define QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT 0
#endif

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH

#include <QHash>
#include <QMutex>
#include <QRect>
#include <QRectF>

#include <atomic>
#include <memory>
#include <vector>

class QWindow;

namespace qtmir
{

/*
 * Client buffers the shell does not draw but leaves a transparent hole for,
 * to be shown below the shell's frame by what the frame goes to (Mir's
 * ClientBufferPassthroughSink): protected video, which the GPU may not read.
 * Nested in lomiri-system-compositor that is the host compositor, on
 * subsurfaces below Lomiri's surface; with Mir on the display hardware
 * itself (KMS) it is a plane below the shell's plane.
 *
 * Each frame, the scene graph offers the buffers its rendered holes show,
 * and the window takes them just before its swap. Which buffers: Mir says,
 * per buffer (ClientBufferPassthrough::can_pass_through()); nested, that is
 * off unless Mir's client_buffer_passthrough_enabled() (the system
 * compositor's overlay switch,
 * /var/lib/lomiri-system-compositor/hwc2-device-composition).
 */
class ClientBufferPassthrough
{
public:
    using Element = mir::graphics::ClientBufferPassthroughSink::Element;

    /* Where a buffer goes, in the window: all the sink hears but the buffer. */
    struct Placement
    {
        /* The box the image fills; window pixels */
        QRect position;
        /* The part of the buffer shown, in buffer pixels; empty: all of it */
        QRectF source;
        /* That part flipped left to right, */
        bool mirrored{false};
        /* then turned clockwise by 0, 90, 180 or 270 degrees */
        int rotation{0};

        /* The whole buffer, upright: what every sink can show */
        bool plain() const { return source.isEmpty() && !mirrored && rotation == 0; }
    };

    /* Mir's switch for the nested case: then the host hears every frame. */
    static bool enabled();
    static ClientBufferPassthrough &instance();

    /* Render thread, during the window's frame: the buffer a hole shows, and
     * where. A hole is rendered, and so offers, once by each renderer that
     * draws it (the window's, and that of every effect source or layer it is
     * in), and again when the window is rendered once more before its swap
     * (a grab): the hole is named, and its last offer is the one that
     * counts. Two holes that show the same buffer are two. */
    void offer(QWindow *window, void const *hole, std::shared_ptr<mir::graphics::Buffer> const &buffer,
               Placement const &placement);
    /* Render thread: the hole shows no buffer after all (it is drawn black,
     * or is gone); what it offered since the last take() is not shown. */
    void withdraw(QWindow *window, void const *hole);
    /* Render thread, just before the window's swap: this frame's, and forget
     * them; placements[i] goes with elements[i]. False when the sink need
     * not hear: none now, and none in the frame before (which it has to stop
     * showing). */
    bool take(QWindow *window, std::vector<Element> *elements, std::vector<Placement> *placements);
    /* The window went away. */
    void forget(QWindow *window);

    /* Whether the window's sink shows other than plain placements (its
     * can_place()); the window says so before its swaps. */
    void setCanPlace(QWindow *window, bool canPlace);
    bool canPlace(QWindow *window);

private:
    struct Offers
    {
        // holes[i] offered elements[i] at placements[i]
        std::vector<void const*> holes;
        std::vector<Element> elements;
        std::vector<Placement> placements;
        bool shownBefore{false};
        bool canPlace{false};
    };

    QMutex m_mutex;
    QHash<QWindow*, Offers> m_offers;
    // No window has offered anything yet: nothing to look up
    std::atomic<bool> m_used{false};
};

/* Gives a frame's buffers to the sink, placements[i] with elements[i]: all
 * plain, through pass_below(), as ever; otherwise through place_below(), if
 * the sink can_place() (mir2 patch 4012). False when they are not shown:
 * the sink refused, or cannot place (it is then told to show none), or
 * there is no sink. */
bool passBelow(mir::graphics::ClientBufferPassthroughSink *sink,
               std::vector<ClientBufferPassthrough::Element> const &elements,
               std::vector<ClientBufferPassthrough::Placement> const &placements);

/* Protected client content (a secure video decoder's output): the GPU may
 * not read it, so it is never sampled. */
bool isProtected(std::shared_ptr<mir::graphics::Buffer> const &buffer);
/* Whether the buffer is protected client content that can be passed through. */
bool canPassThrough(std::shared_ptr<mir::graphics::Buffer> const &buffer);
/* Shown, or deliberately not, without sampling it: its client may draw on. */
void passThroughConsumed(std::shared_ptr<mir::graphics::Buffer> const &buffer);

} // namespace qtmir

#endif // QTMIR_CLIENT_BUFFER_PASSTHROUGH

#endif // QTMIR_CLIENTBUFFERPASSTHROUGH_H
