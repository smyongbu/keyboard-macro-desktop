// QuickInput 2026-11-26, GPL-3.0. Adapted 2026-12-08 from
// https://github.com/ChiyukiGana/Quickinput/blob/0fa64459e2e8455947d35f43fc42b0ea4970dec3/source/src/tools/input.h
// Extracted the keyboard branch of Input::State. The caller supplies its own
// event tag and checks the result of SendInput.
#pragma once
#include <windows.h>

namespace quickinput {
inline INPUT KeyboardState(BYTE vk, bool press, ULONG_PTR info) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    const auto scan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    input.ki = KEYBDINPUT{vk, scan, press ? 0u : KEYEVENTF_KEYUP, 0, info};
    return input;
}
}
