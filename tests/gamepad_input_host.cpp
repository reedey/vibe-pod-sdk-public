#include <cassert>
#include "vibe_pod_gamepad_reports.h"

extern "C" uint8_t vp_pad_decode(const uint8_t *, uint16_t, uint8_t, const uint8_t *, size_t, uint8_t);

static_assert(VIBE_POD_ACTION_LEFT == 0 && VIBE_POD_ACTION_RIGHT == 1 && VIBE_POD_ACTION_PRIMARY == 2 &&
              VIBE_POD_ACTION_PAUSE == 3 && VIBE_POD_ACTION_START == 4 &&
              VIBE_POD_ACTION_DOWN == 5 && VIBE_POD_ACTION_UP == 6, "app input ABI");

static void check_full_report(bool left, uint8_t id, unsigned raw_x, unsigned raw_y, uint8_t expected)
{
    uint8_t report[11] = {};
    uint8_t *stick = report + (left ? 5 : 8);
    stick[0] = raw_x & 255;
    stick[1] = ((raw_x >> 8) & 15) | ((raw_y & 15) << 4);
    stick[2] = raw_y >> 4;
    uint8_t actions = 0;
    assert(joycon_actions(left, id, report, sizeof(report), &actions) && actions == expected);
}

int main()
{
    const uint8_t directions[] = {
        VP_PAD_UP, VP_PAD_UP | VP_PAD_RIGHT, VP_PAD_RIGHT, VP_PAD_DOWN | VP_PAD_RIGHT,
        VP_PAD_DOWN, VP_PAD_DOWN | VP_PAD_LEFT, VP_PAD_LEFT, VP_PAD_UP | VP_PAD_LEFT, 0,
    };
    for (int side = 0; side < 2; ++side) {
        const bool left = side == 0;
        for (uint8_t hat = 0; hat < sizeof(directions); ++hat) {
            uint8_t report[] = {1, static_cast<uint8_t>(left ? 1 : 2), hat};
            uint8_t actions = 0;
            assert(joycon_actions(left, 0x3f, report, sizeof(report), &actions));
            assert(actions == (directions[hat] | VP_PAD_PRIMARY | VP_PAD_START));
        }
        for (uint8_t id = 0x30; id <= 0x31; ++id) {
            check_full_report(left, id, 2048, 2048, 0);
            check_full_report(left, id, 3400, 2048, left ? VP_PAD_UP : VP_PAD_DOWN);
            check_full_report(left, id, 600, 2048, left ? VP_PAD_DOWN : VP_PAD_UP);
            check_full_report(left, id, 3400, 600,
                              left ? VP_PAD_UP | VP_PAD_RIGHT : VP_PAD_DOWN | VP_PAD_LEFT);
        }
    }
    const uint8_t small[] = {0, 0};
    uint8_t actions = VP_PAD_PRIMARY;
    assert(!joycon_actions(true, 0x3f, small, sizeof(small), &actions) && actions == VP_PAD_PRIMARY);

    // Standard BLE descriptor with unsigned 8-bit X/Y axes and eight buttons.
    const uint8_t descriptor[] = {
        0x05,1, 0x09,5, 0xa1,1, 0x85,1, 0x09,0x30, 0x09,0x31, 0x15,0, 0x26,255,0,
        0x75,8, 0x95,2, 0x81,2, 0x05,9, 0x19,1, 0x29,8, 0x15,0, 0x25,1,
        0x75,1, 0x95,8, 0x81,2, 0xc0,
    };
    auto ble = [&](uint8_t x, uint8_t y, uint8_t buttons) {
        const uint8_t bytes[] = {x, y, buttons};
        return vp_pad_decode(descriptor, sizeof(descriptor), 1, bytes, sizeof(bytes), 0);
    };
    assert(ble(128, 128, 0) == 0);
    assert(ble(255, 0, 1) == (VP_PAD_RIGHT | VP_PAD_UP | VP_PAD_PRIMARY));
    assert(ble(0, 255, 0) == (VP_PAD_LEFT | VP_PAD_DOWN));
}
