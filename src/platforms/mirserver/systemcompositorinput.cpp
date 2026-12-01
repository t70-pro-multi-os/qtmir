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

// A port of lomiri-system-compositor's MirInputConfiguration
// (src/mir_input_configuration.cpp, the T70's fork at 5603ce2) to Mir 2.

#include "systemcompositorinput.h"

#include <mir/flags.h>
#include <mir/input/device.h>
#include <mir/input/device_capability.h>

namespace mi = mir::input;

namespace
{
double clampedBias(double speed)
{
    // The settings' speed is 0..1; Mir's acceleration bias is -1..1.
    double clamped = speed;
    if (clamped < 0.0)
        clamped = 0.0;
    if (clamped > 1.0)
        clamped = 1.0;
    return clamped * 2.0 - 1.0;
}
}

qtmir::SystemCompositorInput::SystemCompositorInput()
    : m_twoFingerScroll{m_touchpadConfig.scroll_mode() == mir_touchpad_scroll_mode_two_finger_scroll}
    , m_edgeScroll{m_touchpadConfig.scroll_mode() == mir_touchpad_scroll_mode_edge_scroll}
{
}

void qtmir::SystemCompositorInput::device_added(std::shared_ptr<mi::Device> const& device)
{
    std::lock_guard<std::mutex> lock{m_mutex};

    if (contains(device->capabilities(), mi::DeviceCapability::touchpad))
    {
        m_touchpads.insert(device);
        configureTouchpad(*device);
    }
    else if (contains(device->capabilities(), mi::DeviceCapability::pointer))
    {
        m_mice.insert(device);
        configureMouse(*device);
    }
}

void qtmir::SystemCompositorInput::device_changed(std::shared_ptr<mi::Device> const&)
{
}

void qtmir::SystemCompositorInput::device_removed(std::shared_ptr<mi::Device> const& device)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpads.erase(device);
    m_mice.erase(device);
}

void qtmir::SystemCompositorInput::changes_complete()
{
}

// A device with the pointer capability need not have pointer settings: Mir's
// own virtual pointer (miral's "basic-window-manager", there in every Mir 2.28
// server) has none, and Device::apply_pointer_configuration throws for it
// ("Cannot apply a pointer configuration"). The observer runs in Mir's main
// loop, where that exception ends the server, so only devices that report
// the settings get them, as in miral's InputDeviceConfig.
void qtmir::SystemCompositorInput::configureMouse(mi::Device& device)
{
    if (device.pointer_configuration().is_set())
        device.apply_pointer_configuration(m_mousePointerConfig);
}

void qtmir::SystemCompositorInput::configureTouchpad(mi::Device& device)
{
    if (device.pointer_configuration().is_set())
        device.apply_pointer_configuration(m_touchpadPointerConfig);
    if (device.touchpad_configuration().is_set())
        device.apply_touchpad_configuration(m_touchpadConfig);
}

void qtmir::SystemCompositorInput::updateMice()
{
    for (auto const& mouse : m_mice)
        configureMouse(*mouse);
}

void qtmir::SystemCompositorInput::updateTouchpads()
{
    for (auto const& touchpad : m_touchpads)
        configureTouchpad(*touchpad);
}

void qtmir::SystemCompositorInput::applyMouseScrollScale()
{
    double const scale = m_mouseNaturalScroll ? -m_mouseScrollSpeed : m_mouseScrollSpeed;
    m_mousePointerConfig.horizontal_scroll_scale(scale);
    m_mousePointerConfig.vertical_scroll_scale(scale);
}

void qtmir::SystemCompositorInput::applyTouchpadScrollScale()
{
    double const scale = m_touchpadNaturalScroll ? -m_touchpadScrollSpeed : m_touchpadScrollSpeed;
    m_touchpadPointerConfig.horizontal_scroll_scale(scale);
    m_touchpadPointerConfig.vertical_scroll_scale(scale);
}

void qtmir::SystemCompositorInput::applyTouchpadScrollMode()
{
    // libinput scrolls one way at a time; two fingers wins when both are on,
    // as the System Settings default (two-finger scrolling) expects.
    if (m_twoFingerScroll)
        m_touchpadConfig.scroll_mode(mir_touchpad_scroll_mode_two_finger_scroll);
    else if (m_edgeScroll)
        m_touchpadConfig.scroll_mode(mir_touchpad_scroll_mode_edge_scroll);
    else
        m_touchpadConfig.scroll_mode(mir_touchpad_scroll_mode_none);
}

void qtmir::SystemCompositorInput::setMousePrimaryButton(int32_t button)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_mousePointerConfig.handedness(button == 0 ? mir_pointer_handedness_right : mir_pointer_handedness_left);
    updateMice();
}

void qtmir::SystemCompositorInput::setMouseCursorSpeed(double speed)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_mousePointerConfig.cursor_acceleration_bias(clampedBias(speed));
    updateMice();
}

void qtmir::SystemCompositorInput::setMouseScrollSpeed(double speed)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_mouseScrollSpeed = speed;
    applyMouseScrollScale();
    updateMice();
}

void qtmir::SystemCompositorInput::setMouseNaturalScroll(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_mouseNaturalScroll = enable;
    applyMouseScrollScale();
    updateMice();
}

void qtmir::SystemCompositorInput::setMouseAcceleration(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_mousePointerConfig.acceleration(enable ? mir_pointer_acceleration_adaptive : mir_pointer_acceleration_none);
    updateMice();
}

void qtmir::SystemCompositorInput::setTouchpadPrimaryButton(int32_t button)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadPointerConfig.handedness(button == 0 ? mir_pointer_handedness_right : mir_pointer_handedness_left);
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadCursorSpeed(double speed)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadPointerConfig.cursor_acceleration_bias(clampedBias(speed));
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadScrollSpeed(double speed)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadScrollSpeed = speed;
    applyTouchpadScrollScale();
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadNaturalScroll(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadNaturalScroll = enable;
    applyTouchpadScrollScale();
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadTwoFingerScroll(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_twoFingerScroll = enable;
    applyTouchpadScrollMode();
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadEdgeScroll(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_edgeScroll = enable;
    applyTouchpadScrollMode();
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadTapToClick(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadConfig.tap_to_click(enable);
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadDisableWhileTyping(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadConfig.disable_while_typing(enable);
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadDisableWithMouse(bool enable)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadConfig.disable_with_external_mouse(enable);
    updateTouchpads();
}

void qtmir::SystemCompositorInput::setTouchpadSecondaryClick(int32_t method)
{
    std::lock_guard<std::mutex> lock{m_mutex};
    m_touchpadConfig.click_mode(method == 1 ? mir_touchpad_click_mode_area_to_click : mir_touchpad_click_mode_finger_count);
    updateTouchpads();
}
