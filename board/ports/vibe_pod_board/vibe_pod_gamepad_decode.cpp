#include "HIDJoystick.h"
#include <cstring>
#include "vibe_pod_gamepad_reports.h"

// esp_hidh delivers the Report ID separately; HIDJoystick expects it in-band.
static std::unique_ptr<HIDJoystick> joystick;
static const uint8_t *cached_map;

extern "C" void vp_pad_reset_decoder(void) {
    joystick.reset();
    cached_map = nullptr;
}

extern "C" uint8_t vp_pad_decode(const uint8_t *map, uint16_t size, uint8_t report,
                                 const uint8_t *bytes, size_t length, uint8_t previous) {
    if (!map || !bytes || !size || size > 4096 || !length || length > 512) return previous;
    if (cached_map != map) {
        auto descriptor = std::make_shared<HIDReportDescriptor>(map, size);
        joystick.reset(new HIDJoystick(descriptor));
        cached_map = map;
    }
    uint8_t buffer[518] = {report};
    memcpy(buffer + (report != 0), bytes, length);
    HIDJoystickData pad;
    if (!joystick->parse_data(buffer, length + (report != 0), &pad)) return previous;
    uint8_t actions = vp_pad_hat_actions(static_cast<unsigned>(pad.hat_switch));
    if (pad.x < -16000) actions |= VP_PAD_LEFT;
    if (pad.x > 16000) actions |= VP_PAD_RIGHT;
    if (pad.y < -16000) actions |= VP_PAD_UP;
    if (pad.y > 16000) actions |= VP_PAD_DOWN;
    if (pad.buttons[1]) actions |= VP_PAD_PRIMARY;
    if (pad.buttons[9]) actions |= VP_PAD_PAUSE;
    if (pad.buttons[10]) actions |= VP_PAD_START;
    return actions;
}
