#pragma once

#include <stddef.h>
#include "vibe_pod_gamepad.h"

// HID hats run clockwise from north (0) to northwest (7). Other values are idle.
static inline uint8_t vp_pad_hat_actions(unsigned hat)
{
    static const uint8_t directions[] = {
        VP_PAD_UP, VP_PAD_UP | VP_PAD_RIGHT, VP_PAD_RIGHT, VP_PAD_RIGHT | VP_PAD_DOWN,
        VP_PAD_DOWN, VP_PAD_DOWN | VP_PAD_LEFT, VP_PAD_LEFT, VP_PAD_LEFT | VP_PAD_UP,
    };
    return hat < sizeof(directions) ? directions[hat] : 0;
}

/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
// Adapted for Vibe Pod from SDL HIDAPI Switch HandleMini[Simple]ControllerStateL/R (sideways).
static inline bool joycon_actions(bool left, uint8_t id, const uint8_t *data, size_t len, uint8_t *result)
{
    const uint8_t start_button = left ? 0x01 : 0x02;
    uint8_t actions = 0;
    if (id == 0x3f && len >= 3) {
        actions = vp_pad_hat_actions(data[2]);
        if (data[0] & 1) actions |= VP_PAD_PRIMARY;
        if (data[1] & start_button) actions |= VP_PAD_START;
    } else if ((id == 0x30 || id == 0x31) && len >= 11) {
        // Each half rotates the vertical stick axis in the opposite direction.
        const uint8_t *stick = data + (left ? 5 : 8);
        unsigned x = (stick[1] >> 4) | ((unsigned)stick[2] << 4);
        unsigned y = stick[0] | ((unsigned)(stick[1] & 0x0f) << 8);
        if (left) {
            x = 4095 - x;
            y = 4095 - y;
        }
        if (x > 2560) actions |= VP_PAD_RIGHT;
        if (x < 1536) actions |= VP_PAD_LEFT;
        if (y < 1536) actions |= VP_PAD_UP;
        if (y > 2560) actions |= VP_PAD_DOWN;
        if (data[left ? 4 : 2] & 0x08) actions |= VP_PAD_PRIMARY;
        if (data[3] & start_button) actions |= VP_PAD_START;
    } else {
        return false;
    }
    *result = actions;
    return true;
}
