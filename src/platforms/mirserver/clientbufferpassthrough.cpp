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
    QWindow *window, void const *hole, std::shared_ptr<mg::Buffer> const &buffer, Placement const &placement)
{
    auto const &position = placement.position;
    Element element{
        buffer,
        mir::geometry::Rectangle{{position.x(), position.y()}, {position.width(), position.height()}}};

    QMutexLocker lock(&m_mutex);
    auto &offers = m_offers[window];
    m_used.store(true, std::memory_order_relaxed);
    for (size_t i = 0; i < offers.holes.size(); ++i) {
        if (offers.holes[i] == hole) {
            // Rendered again before the swap: as it is now
            offers.elements[i] = std::move(element);
            offers.placements[i] = placement;
            return;
        }
    }
    offers.holes.push_back(hole);
    offers.elements.push_back(std::move(element));
    offers.placements.push_back(placement);
}

void qtmir::ClientBufferPassthrough::withdraw(QWindow *window, void const *hole)
{
    if (!m_used.load(std::memory_order_relaxed))
        return;

    QMutexLocker lock(&m_mutex);
    auto it = m_offers.find(window);
    if (it == m_offers.end())
        return;
    for (size_t i = 0; i < it->holes.size(); ++i) {
        if (it->holes[i] == hole) {
            it->holes.erase(it->holes.begin() + i);
            it->elements.erase(it->elements.begin() + i);
            it->placements.erase(it->placements.begin() + i);
            return;
        }
    }
}

bool qtmir::ClientBufferPassthrough::take(
    QWindow *window, std::vector<Element> *elements, std::vector<Placement> *placements)
{
    elements->clear();
    placements->clear();
    if (!m_used.load(std::memory_order_relaxed))
        return false;

    QMutexLocker lock(&m_mutex);
    auto it = m_offers.find(window);
    if (it == m_offers.end())
        return false;
    bool const shownBefore = it->shownBefore;
    elements->swap(it->elements);
    placements->swap(it->placements);
    it->holes.clear();
    it->shownBefore = !elements->empty();
    return shownBefore || !elements->empty();
}

void qtmir::ClientBufferPassthrough::forget(QWindow *window)
{
    QMutexLocker lock(&m_mutex);
    m_offers.remove(window);
}

void qtmir::ClientBufferPassthrough::setCanPlace(QWindow *window, bool canPlace)
{
    QMutexLocker lock(&m_mutex);
    m_offers[window].canPlace = canPlace;
}

bool qtmir::ClientBufferPassthrough::canPlace(QWindow *window)
{
    QMutexLocker lock(&m_mutex);
    auto const it = m_offers.constFind(window);
    return it != m_offers.constEnd() && it->canPlace;
}

bool qtmir::passBelow(mg::ClientBufferPassthroughSink *sink,
                      std::vector<ClientBufferPassthrough::Element> const &elements,
                      std::vector<ClientBufferPassthrough::Placement> const &placements)
{
    if (!sink)
        return false;

    bool plain = true;
    for (auto const &placement : placements)
        plain = plain && placement.plain();
    if (plain) {
        // What every sink was given before there were placements
        return sink->pass_below(elements);
    }
#if QTMIR_CLIENT_BUFFER_PASSTHROUGH_PLACEMENT
    if (placements.size() == elements.size() && sink->can_place()) {
        std::vector<mg::ClientBufferPassthroughSink::Placement> sinkPlacements;
        sinkPlacements.reserve(placements.size());
        for (auto const &placement : placements) {
            mg::ClientBufferPassthroughSink::Placement p;
            if (!placement.source.isEmpty()) {
                auto const &source = placement.source;
                p.source = mir::geometry::RectangleD{{source.x(), source.y()}, {source.width(), source.height()}};
            }
            p.mirrored = placement.mirrored;
            p.rotation = placement.rotation;
            sinkPlacements.push_back(p);
        }
        return sink->place_below(elements, sinkPlacements);
    }
#endif
    // Nothing of this frame's can be shown there: not the ones before either
    sink->pass_below({});
    return false;
}

namespace
{
mg::ClientBufferPassthrough *passthroughOf(std::shared_ptr<mg::Buffer> const &buffer)
{
    return buffer ? dynamic_cast<mg::ClientBufferPassthrough*>(buffer->native_buffer_base()) : nullptr;
}
}

bool qtmir::isProtected(std::shared_ptr<mg::Buffer> const &buffer)
{
    auto const passthrough = passthroughOf(buffer);
    return passthrough && passthrough->is_protected();
}

bool qtmir::canPassThrough(std::shared_ptr<mg::Buffer> const &buffer)
{
    /* Mir decides per buffer whether it can be handed on (nested: only with
     * client_buffer_passthrough_enabled()). Only what the shell cannot draw:
     * protected content. */
    auto const passthrough = passthroughOf(buffer);
    return passthrough && passthrough->can_pass_through() && passthrough->is_protected();
}

void qtmir::passThroughConsumed(std::shared_ptr<mg::Buffer> const &buffer)
{
    if (auto const passthrough = passthroughOf(buffer))
        passthrough->consumed();
}

#endif // QTMIR_CLIENT_BUFFER_PASSTHROUGH
