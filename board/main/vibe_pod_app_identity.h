#pragma once

#include <stdint.h>

#define VIBE_POD_APP_IDENTITY_NAMESPACE "vp_identity"
#define VIBE_POD_APP_IDENTITY_KEY "current"

enum {
    VIBE_POD_APP_IDENTITY_SCHEMA = 1,
    VIBE_POD_APP_ID_CAPACITY = 33,
    VIBE_POD_APP_TITLE_CAPACITY = 63,
};

/* NVS layout shared with the application runtime. Only trust the label when
 * elf_sha256 matches the verified application in the boot slot. */
typedef struct {
    uint32_t schema;
    uint8_t elf_sha256[32];
    char app_id[VIBE_POD_APP_ID_CAPACITY];
    char title[VIBE_POD_APP_TITLE_CAPACITY];
} vibe_pod_app_identity_t;
