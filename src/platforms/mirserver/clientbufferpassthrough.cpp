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

#include "clientbufferpassthrough.h"

#if QTMIR_CLIENT_BUFFER_PASSTHROUGH

#include <mir/graphics/buffer.h>

#include <QMutexLocker>

namespace mg = mir::graphics;

bool qtmir::ClientBufferPassthrough::enabled()
{
    static bool const on = mg::client_buffer_passthrough_enabled();
    return on;
}

qtmir::ClientBufferPassthrough &qtmir::ClientBufferPassthrough::instance()
{
    static ClientBufferPassthrough registry;
    return registry;
}

void qtmir::ClientBufferPassthrough::offer(
    QWindow *window, std::shared_ptr<mg::Buffer> const &buffer, QRect const &position)
{
    QMutexLocker lock(&m_mutex);
    m_offers[window].push_back(Element{
        buffer,
        mir::geometry::Rectangle{{position.x(), position.y()}, {position.width(), position.height()}}});
}

std::vector<qtmir::ClientBufferPassthrough::Element> qtmir::ClientBufferPassthrough::take(QWindow *window)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_offers.find(window);
    if (it == m_offers.end())
        return {};
    std::vector<Element> elements;
    elements.swap(*it);
    return elements;
}

void qtmir::ClientBufferPassthrough::forget(QWindow *window)
{
    QMutexLocker lock(&m_mutex);
    m_offers.remove(window);
}

bool qtmir::canPassThrough(std::shared_ptr<mg::Buffer> const &buffer)
{
    if (!buffer || !ClientBufferPassthrough::enabled())
        return false;
    auto const passthrough = dynamic_cast<mg::ClientBufferPassthrough*>(buffer->native_buffer_base());
    /* Only what the shell cannot draw: protected content. */
    return passthrough && passthrough->can_pass_through() && passthrough->is_protected();
}

#endif // QTMIR_CLIENT_BUFFER_PASSTHROUGH
