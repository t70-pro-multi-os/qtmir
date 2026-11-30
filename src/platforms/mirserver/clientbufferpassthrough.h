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

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH

#include <QHash>
#include <QMutex>
#include <QRect>

#include <memory>
#include <vector>

class QWindow;

namespace qtmir
{

/*
 * Client buffers the shell does not draw but leaves a transparent hole for,
 * to be shown by the host compositor below the shell's frame (Mir's
 * ClientBufferPassthroughSink): protected video, which the GPU may not read.
 *
 * Each frame, the scene graph offers the buffers its rendered holes show,
 * and the window takes them just before its swap. Off unless Mir's
 * client_buffer_passthrough_enabled() (the system compositor's overlay
 * switch, /var/lib/lomiri-system-compositor/hwc2-device-composition).
 */
class ClientBufferPassthrough
{
public:
    using Element = mir::graphics::ClientBufferPassthroughSink::Element;

    static bool enabled();
    static ClientBufferPassthrough &instance();

    /* Render thread, during the window's frame. position: window pixels. */
    void offer(QWindow *window, std::shared_ptr<mir::graphics::Buffer> const &buffer, QRect const &position);
    /* Render thread, just before the window's swap: this frame's, and forget them. */
    std::vector<Element> take(QWindow *window);
    /* The window went away. */
    void forget(QWindow *window);

private:
    QMutex m_mutex;
    QHash<QWindow*, std::vector<Element>> m_offers;
};

/* Whether the buffer is protected client content that can be passed through. */
bool canPassThrough(std::shared_ptr<mir::graphics::Buffer> const &buffer);

} // namespace qtmir

#endif // QTMIR_CLIENT_BUFFER_PASSTHROUGH

#endif // QTMIR_CLIENTBUFFERPASSTHROUGH_H
