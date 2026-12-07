#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "vibe_pod_actions.h"

enum {
    VP_PAD_LEFT = 1u << VIBE_POD_ACTION_LEFT,
    VP_PAD_RIGHT = 1u << VIBE_POD_ACTION_RIGHT,
    VP_PAD_PRIMARY = 1u << VIBE_POD_ACTION_PRIMARY,
    VP_PAD_PAUSE = 1u << VIBE_POD_ACTION_PAUSE,
    VP_PAD_START = 1u << VIBE_POD_ACTION_START,
    VP_PAD_DOWN = 1u << VIBE_POD_ACTION_DOWN,
    VP_PAD_UP = 1u << VIBE_POD_ACTION_UP,
};
typedef struct {
    bool connected, scanning, connecting, failed;
    uint32_t input_reports;
    uint8_t actions;
    char candidate[48];
    bool has_saved, has_candidate, scan_finished;
} vibe_pod_pad_state_t;
#ifdef __cplusplus
extern "C" {
#endif
void vibe_pod_pad_start(void);
void vibe_pod_pad_resume(void);
void vibe_pod_pad_scan(void);
void vibe_pod_pad_connect(void);
vibe_pod_pad_state_t vibe_pod_pad_state(void);
#ifdef __cplusplus
}
#endif
