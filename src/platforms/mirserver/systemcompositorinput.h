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

#ifndef QTMIR_SYSTEMCOMPOSITORINPUT_H
#define QTMIR_SYSTEMCOMPOSITORINPUT_H

#include <mir/input/input_device_observer.h>
#include <mir/input/mir_pointer_config.h>
#include <mir/input/mir_touchpad_config.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace mir { namespace input { class Device; } }

namespace qtmir
{

/*
 * The pointer and touchpad settings lomiri-system-compositor applies for
 * com.lomiri.SystemCompositor.Input (its MirInputConfiguration), for when
 * Lomiri's own Mir server drives the input devices. Mice are pointer devices
 * that are not touchpads; every setting is kept and applied again to devices
 * added later.
 *
 * Thread safety: the setters are called on the D-Bus thread, the observer
 * methods on Mir's input thread; one mutex covers the settings and the device
 * sets. Mir's Device::apply_*_configuration only queue the change on the
 * input thread.
 */
class SystemCompositorInput : public mir::input::InputDeviceObserver
{
public:
    SystemCompositorInput();

    void setMousePrimaryButton(int32_t button);
    void setMouseCursorSpeed(double speed);
    void setMouseScrollSpeed(double speed);
    void setMouseNaturalScroll(bool enable);
    void setMouseAcceleration(bool enable);
    void setTouchpadPrimaryButton(int32_t button);
    void setTouchpadCursorSpeed(double speed);
    void setTouchpadScrollSpeed(double speed);
    void setTouchpadNaturalScroll(bool enable);
    void setTouchpadTwoFingerScroll(bool enable);
    void setTouchpadEdgeScroll(bool enable);
    void setTouchpadTapToClick(bool enable);
    void setTouchpadDisableWhileTyping(bool enable);
    void setTouchpadDisableWithMouse(bool enable);
    // 0: click with two fingers for the secondary button (finger count),
    // 1: click in the bottom-right corner (button areas)
    void setTouchpadSecondaryClick(int32_t method);

    // mir::input::InputDeviceObserver
    void device_added(std::shared_ptr<mir::input::Device> const& device) override;
    void device_changed(std::shared_ptr<mir::input::Device> const& device) override;
    void device_removed(std::shared_ptr<mir::input::Device> const& device) override;
    void changes_complete() override;

private:
    void configureMouse(mir::input::Device& device);
    void configureTouchpad(mir::input::Device& device);
    void updateMice();
    void updateTouchpads();
    void applyMouseScrollScale();
    void applyTouchpadScrollScale();
    void applyTouchpadScrollMode();

    std::mutex m_mutex;
    std::unordered_set<std::shared_ptr<mir::input::Device>> m_mice;
    std::unordered_set<std::shared_ptr<mir::input::Device>> m_touchpads;
    MirPointerConfig m_mousePointerConfig;
    MirPointerConfig m_touchpadPointerConfig;
    MirTouchpadConfig m_touchpadConfig;
    // Reverse ("natural") scrolling is the scroll scale with its sign
    // flipped: Mir multiplies each wheel or finger scroll by the scale.
    double m_mouseScrollSpeed{1.0};
    double m_touchpadScrollSpeed{1.0};
    bool m_mouseNaturalScroll{false};
    bool m_touchpadNaturalScroll{false};
    // lomiri-system-compositor (Mir 1) kept these as bits of one scroll mode
    // mask; Mir 2 takes one mode, so they are kept apart and combined into it.
    bool m_twoFingerScroll;
    bool m_edgeScroll;
};

} // namespace qtmir

#endif // QTMIR_SYSTEMCOMPOSITORINPUT_H
