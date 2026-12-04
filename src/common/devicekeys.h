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

#ifndef QTMIR_DEVICEKEYS_H
#define QTMIR_DEVICEKEYS_H

#include <mir/version.h>

namespace qtmir {

/*
 * Whether Mir gives each key from an input device to the focused client
 * itself. With Mir 2 before 2.32, WindowManagementPolicy::handle_keyboard_event()
 * leaves such a key to Mir's seat (it returns false) and Qt gets a copy, so
 * MirSurface hands its client only the keys that the shell makes, which have
 * no timestamp; Mir patch 3004 (mir2-packaging) passes those on and drops a
 * key with an input device that comes back the same way. The three go
 * together: were handle_keyboard_event() to return true, keys from devices
 * would reach clients only through MirSurface, and MirSurface's filter and
 * the patch's device check would both drop them. With Mir 1, and from Mir
 * 2.32 on, where miroil::dispatch_input_event() delivers the keys that
 * MirSurface hands back, handle_keyboard_event() returns true and Qt delivers
 * every key, through MirSurface.
 */
constexpr bool mirDeliversDeviceKeys()
{
#if MIR_SERVER_VERSION >= MIR_VERSION_NUMBER(2, 0, 0) && MIR_SERVER_VERSION < MIR_VERSION_NUMBER(2, 32, 0)
    return true;
#else
    return false;
#endif
}

/*
 * Whether a key that reaches a MirSurface through Qt goes on to its client:
 * every key while Qt delivers the keys; while Mir gives the keys from devices
 * to the focused client itself (mirDeliversDeviceKeys()), only the keys that
 * the shell makes. Those have a Qt timestamp of 0; QtEventFeeder gives every
 * key from a device a non-zero one.
 */
constexpr bool keyGoesToClient(bool mirDeliversDeviceKeys, unsigned long long qtTimestamp)
{
    return !mirDeliversDeviceKeys || qtTimestamp == 0;
}

} // namespace qtmir

#endif // QTMIR_DEVICEKEYS_H
