/*
 * Copyright (C) 2026 UBports Foundation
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

#ifndef QTMIR_INPUTMETHODAUTHORIZER_H
#define QTMIR_INPUTMETHODAUTHORIZER_H

#include <sys/types.h>

namespace qtmir {

bool isTrustedInputMethod(pid_t pid);

// An input method for hardware keyboards (fcitx5), allowed input-method-v2 with
// its keyboard grab and a virtual keyboard to forward the keys it does not handle,
// but not the on-screen keyboard's input-method-v1 and input panel.
bool isTrustedKeyboardInputMethod(pid_t pid);

// Either input method may type through a virtual keyboard: fcitx5 forwards the
// keys it does not handle, maliit types into windows without a text field when
// its keyboard is shown on request.
bool isTrustedVirtualKeyboard(pid_t pid);

} // namespace qtmir

#endif // QTMIR_INPUTMETHODAUTHORIZER_H
