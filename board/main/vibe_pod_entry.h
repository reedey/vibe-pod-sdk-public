#pragma once

#include <stdbool.h>

bool vibe_pod_entry_pending(void);
/* Called by the display owner when the static entry page finishes transfer. */
void vibe_pod_entry_frame_presented(void);
