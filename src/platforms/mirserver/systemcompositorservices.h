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

#ifndef QTMIR_SYSTEMCOMPOSITORSERVICES_H
#define QTMIR_SYSTEMCOMPOSITORSERVICES_H

#include <memory>

namespace mir { class Server; }

namespace qtmir
{

/*
 * What lomiri-system-compositor does for the session besides compositing,
 * done by Lomiri's own Mir server when that server drives the display
 * hardware (no system compositor under it):
 *  - com.lomiri.SystemCompositor.Display: TurnOn/TurnOff switch the outputs'
 *    power mode through Mir's base display configuration (Mir stops the
 *    compositor, applies it, starts it again; qtmir renders only to outputs
 *    that are on, and Mir's KMS platforms switch the connector's DPMS), and
 *    ActiveOutputs counts the outputs that are on;
 *  - com.lomiri.SystemCompositor.PowerButton / .UserActivity: Press/Release
 *    of KEY_POWER and the user activity signals, from an input event filter
 *    that lets every event through, rate-limited as
 *    lomiri-system-compositor's ScreenEventHandler (one of each kind per
 *    500 ms); repowerd times the long press itself and sends LongPress;
 *  - com.lomiri.SystemCompositor.Input: the pointer and touchpad settings.
 *
 * Several Mir servers can run on one seat, each in a session and on a VT of
 * its own (a display manager's greeter and the users' sessions, without a
 * system compositor under them); only the one in the active session has the
 * display and the input devices. The bus names follow it: taken when Mir
 * starts or resumes, also from another instance that still has them, and
 * released when Mir pauses or stops (systemcompositordbus.h).
 *
 * Whether to provide them: QTMIR_SYSTEM_COMPOSITOR_SERVICES=1 always,
 * =0 never; unset (or "auto") when one of Mir's display platforms drives a
 * DRM device (gbm-kms, atomic-kms, eglstream-kms), not when Lomiri is nested
 * (Mir's wayland or x11 platform) under lomiri-system-compositor, which
 * then owns these names.
 *
 * A Mir server option for miral::MirRunner::run_with, Mir 2 only.
 */
class SystemCompositorServices
{
public:
    SystemCompositorServices();
    ~SystemCompositorServices();

    void operator()(mir::Server &server);

private:
    struct Self;
    std::shared_ptr<Self> self;
};

} // namespace qtmir

#endif // QTMIR_SYSTEMCOMPOSITORSERVICES_H
