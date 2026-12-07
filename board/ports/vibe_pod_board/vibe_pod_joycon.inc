// Joy-Con compatibility profile. Discovery and HID transport use ESP-IDF.
#define LOG_LOCAL_LEVEL ESP_LOG_INFO
#include "esp_hid_gap.h"
#include "esp_hidh.h"
#include "nvs_flash.h"

#define PAD_TAG "vp_gamepad"

typedef struct {
    uint8_t address[6], transport, address_type;
    char name[48];
} pad_peer_t;

static portMUX_TYPE pad_lock = portMUX_INITIALIZER_UNLOCKED;
static vibe_pod_pad_state_t pad;
static pad_peer_t candidate, saved, target;
static TaskHandle_t scanner;
static esp_hidh_dev_t *active;
static TickType_t connect_started;

#if CONFIG_BT_BLE_ENABLED
void vp_pad_reset_decoder(void);
uint8_t vp_pad_decode(const uint8_t *, uint16_t, uint8_t, const uint8_t *, size_t, uint8_t);
#endif

#include "vibe_pod_gamepad_reports.h"

static bool peer_valid(const pad_peer_t *peer)
{
    return peer->name[0] && memchr(peer->name, 0, sizeof(peer->name)) &&
           (peer->transport == ESP_HID_TRANSPORT_BT || peer->transport == ESP_HID_TRANSPORT_BLE);
}

static bool read_peer(pad_peer_t *peer)
{
    nvs_handle_t store;
    pad_peer_t previous = {0};
    if (nvs_open("vp_gamepad", NVS_READONLY, &store) != ESP_OK) return false;
    size_t len = sizeof(previous);
    esp_err_t err = nvs_get_blob(store, "paired_v2", &previous, &len);
#if CONFIG_BT_BLE_ENABLED
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // NimBLE stores the Bluetooth address LSB first; Bluedroid uses MSB first.
        struct { uint8_t address[6], type; } legacy;
        size_t size = sizeof(legacy);
        err = nvs_get_blob(store, "peer", &legacy, &size);
        if (err == ESP_OK && size == sizeof(legacy) && legacy.type <= 3) {
            for (size_t i = 0; i < 6; ++i) previous.address[i] = legacy.address[5-i];
            previous.transport = ESP_HID_TRANSPORT_BLE;
            previous.address_type = legacy.type;
            snprintf(previous.name, sizeof(previous.name), "BLE gamepad");
            len = sizeof(previous);
        }
    }
#endif
    nvs_close(store);
    if (err != ESP_OK || len != sizeof(previous) || !peer_valid(&previous)) return false;
    *peer = previous;
    return true;
}

static void save_peer(const pad_peer_t *peer)
{
    nvs_handle_t store;
    esp_err_t err = nvs_open("vp_gamepad", NVS_READWRITE, &store);
    if (err == ESP_OK) {
        err = nvs_set_blob(store, "paired_v2", peer, sizeof(*peer));
        if (err == ESP_OK) err = nvs_commit(store);
        nvs_close(store);
    }
    if (err != ESP_OK) ESP_LOGW(PAD_TAG, "Could not save controller: %s", esp_err_to_name(err));
}

static void pad_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    esp_hidh_event_data_t *p = data;
    if (event == ESP_HIDH_OPEN_EVENT) {
        esp_hidh_dev_t *dev = p->open.dev;
        const uint8_t *address = dev ? esp_hidh_dev_bda_get(dev) : NULL;
        portENTER_CRITICAL(&pad_lock);
        pad_peer_t expected = target;
        portEXIT_CRITICAL(&pad_lock);
        const bool ok = p->open.status == ESP_OK;
        if (ok && (!address || !expected.name[0] || memcmp(address, expected.address, 6) ||
                   expected.transport != esp_hidh_dev_transport_get(dev))) {
            if (dev) esp_hidh_dev_close(dev);
            return;
        }
        portENTER_CRITICAL(&pad_lock);
        const bool newly_paired = ok && memcmp(&saved, &expected, sizeof(saved)) != 0;
        if (ok) {
            active = dev;
            pad.scanning = false;
            pad.scan_finished = false;
            saved = expected;
            candidate = (pad_peer_t){0};
            memcpy(pad.candidate, expected.name, sizeof(pad.candidate));
            pad.input_reports = 0;
        }
        pad.connected = ok;
        pad.connecting = false;
        pad.actions = 0;
        pad.failed = !ok;
        portEXIT_CRITICAL(&pad_lock);
#if CONFIG_BT_BLE_ENABLED
        if (ok) vp_pad_reset_decoder();
#endif
        if (newly_paired) save_peer(&expected);
        ESP_LOGI(PAD_TAG, "HID open status=%d transport=%u", p->open.status, expected.transport);
    } else if (event == ESP_HIDH_CLOSE_EVENT) {
        portENTER_CRITICAL(&pad_lock);
        if (active == p->close.dev) {
            active = NULL;
            pad.connected = false;
            pad.connecting = false;
            pad.actions = 0;
        }
        portEXIT_CRITICAL(&pad_lock);
    } else if (event == ESP_HIDH_INPUT_EVENT && active && active == p->input.dev) {
        const uint8_t id = p->input.report_id;
        const vibe_pod_pad_state_t previous = vibe_pod_pad_state();
        uint8_t actions = previous.actions;
        bool decoded = false;
        if (esp_hidh_dev_transport_get(active) == ESP_HID_TRANSPORT_BT) {
            const bool left = strcmp(previous.candidate, "Joy-Con (L)") == 0;
            decoded = joycon_actions(left, id, p->input.data, p->input.length, &actions);
        }
#if CONFIG_BT_BLE_ENABLED
        else {
            esp_hid_raw_report_map_t *maps = NULL;
            size_t count = 0;
            if (esp_hidh_dev_report_maps_get(active, &count, &maps) == ESP_OK &&
                p->input.map_index < count) {
                const esp_hid_raw_report_map_t *map = &maps[p->input.map_index];
                actions = vp_pad_decode(map->data, map->len, id, p->input.data, p->input.length, previous.actions);
                decoded = true;
            }
        }
#endif
        portENTER_CRITICAL(&pad_lock);
        pad.input_reports++;
        if (decoded) pad.actions = actions;
        portEXIT_CRITICAL(&pad_lock);
        if (!previous.input_reports || previous.actions != actions) {
            ESP_LOGI(PAD_TAG, "input report=0x%02x len=%u decoded=%d actions=%u",
                     id, (unsigned)p->input.length, decoded, actions);
        }
    }
}

static void scan_peers(void)
{
    portENTER_CRITICAL(&pad_lock);
    pad.scanning = true;
    pad.scan_finished = false;
    pad.failed = false;
    candidate = (pad_peer_t){0};
    pad.candidate[0] = 0;
    portEXIT_CRITICAL(&pad_lock);
    esp_hid_scan_result_t *list = NULL;
    size_t count = 0;
    esp_err_t result = esp_hid_scan(4, &count, &list);
    pad_peer_t choice = {0};
    int best_priority = 0;
    int best_rssi = -128;
    for (esp_hid_scan_result_t *r = list; r; r = r->next) {
        const bool classic = r->transport == ESP_HID_TRANSPORT_BT && r->name;
        const bool left = classic && strcmp(r->name, "Joy-Con (L)") == 0;
        const bool right = classic && strcmp(r->name, "Joy-Con (R)") == 0;
        bool ble_pad = r->transport == ESP_HID_TRANSPORT_BLE &&
                       (r->usage == ESP_HID_USAGE_GAMEPAD || r->usage == ESP_HID_USAGE_JOYSTICK);
        int priority = left ? 3 : right ? 2 : ble_pad ? 1 : 0;
        if (!priority || priority < best_priority || (priority == best_priority && r->rssi <= best_rssi)) continue;
        best_priority = priority;
        best_rssi = r->rssi;
        memcpy(choice.address, r->bda, sizeof(choice.address));
        choice.transport = r->transport;
        choice.address_type = ble_pad ? r->ble.addr_type : 0;
        snprintf(choice.name, sizeof(choice.name), "%s", r->name ? r->name : "BLE gamepad");

    }
    esp_hid_scan_results_free(list);
    portENTER_CRITICAL(&pad_lock);
    if (!pad.connected) {
        candidate = choice;
        memcpy(pad.candidate, choice.name, sizeof(pad.candidate));
    }
    pad.scanning = false;
    pad.scan_finished = true;
    pad.failed = result != ESP_OK;
    portEXIT_CRITICAL(&pad_lock);
    ESP_LOGI(PAD_TAG, "scan status=%d candidate=%s", (int)result,
             !choice.name[0] ? "none" : choice.transport == ESP_HID_TRANSPORT_BT ? choice.name : "BLE gamepad");
}

static void connect_peer(pad_peer_t peer)
{
    if (!peer_valid(&peer)) return;
    portENTER_CRITICAL(&pad_lock);
    target = peer;
    connect_started = xTaskGetTickCount();
    pad.connecting = true;
    pad.failed = false;
    memcpy(pad.candidate, peer.name, sizeof(pad.candidate));
    portEXIT_CRITICAL(&pad_lock);
    if (!esp_hidh_dev_open(peer.address, peer.transport, peer.address_type)) {
        portENTER_CRITICAL(&pad_lock);
        pad.connecting = false;
        pad.failed = true;
        portEXIT_CRITICAL(&pad_lock);
    }
}

static void run_pad(void *arg)
{
    esp_log_level_set(PAD_TAG, ESP_LOG_INFO);
    esp_err_t err = nvs_flash_init();
    pad_peer_t peer;
    if (err == ESP_OK && read_peer(&peer)) {
        portENTER_CRITICAL(&pad_lock);
        target = saved = peer;
        portEXIT_CRITICAL(&pad_lock);
    }
    if (err == ESP_OK) err = esp_hid_gap_init(HID_HOST_MODE);
#if CONFIG_BT_BLE_ENABLED
    if (err == ESP_OK) err = esp_ble_gattc_register_callback(esp_hidh_gattc_event_handler);
#endif
    const esp_hidh_config_t config = {.callback = pad_event, .event_stack_size = 6144};
    if (err == ESP_OK) err = esp_hidh_init(&config);
    ESP_LOGI(PAD_TAG, "HID host mode=%d status=%d", HID_HOST_MODE, (int)err);
    uint32_t pending = 0;
    if (err == ESP_OK) accept_requests();
    while (err == ESP_OK) {
        uint32_t request = 0;
        xTaskNotifyWait(0, UINT32_MAX, &request, pdMS_TO_TICKS(6000));
        pending |= request;
        vibe_pod_pad_state_t state = vibe_pod_pad_state();
        if (state.connected) {
            pending = 0;
            continue;
        }
        if (state.connecting) {
            if (xTaskGetTickCount() - connect_started >= pdMS_TO_TICKS(18000)) {
                portENTER_CRITICAL(&pad_lock);
                if (pad.connecting) {
                    pad.connecting = false;
                    pad.failed = true;
                }
                portEXIT_CRITICAL(&pad_lock);
            }
            continue;
        }
        if (pending & SCAN_REQUEST) {
            pending = 0;
            scan_peers();
            continue;
        }
        portENTER_CRITICAL(&pad_lock);
        pad_peer_t peer = (pending & PAIR_REQUEST) && candidate.name[0] ? candidate : saved;
        const bool awaiting_choice = candidate.name[0] != 0 && !(pending & PAIR_REQUEST);
        portEXIT_CRITICAL(&pad_lock);
        pending = 0;
        if (!awaiting_choice) connect_peer(peer);
    }
    portENTER_CRITICAL(&pad_lock);
    pad.failed = true;
    pad.scanning = false;
    scanner = NULL;
    portEXIT_CRITICAL(&pad_lock);
    vTaskDelete(NULL);
}

vibe_pod_pad_state_t vibe_pod_pad_state(void)
{
    portENTER_CRITICAL(&pad_lock);
    vibe_pod_pad_state_t snapshot = pad;
    snapshot.has_saved = saved.name[0] != 0;
    snapshot.has_candidate = candidate.name[0] != 0;
    portEXIT_CRITICAL(&pad_lock);
    return snapshot;
}

void vibe_pod_pad_start(void)
{
    if (!scanner) xTaskCreate(run_pad, "vp_gamepad", 6144, NULL, 3, &scanner);
}

void vibe_pod_pad_resume(void)
{
    // An existing bond enables background reconnect. An unpaired game can scan on demand.
    pad_peer_t peer;
    if (read_peer(&peer)) vibe_pod_pad_start();
}

void vibe_pod_pad_scan(void)
{
    vibe_pod_pad_start();
    portENTER_CRITICAL(&pad_lock);
    bool request = scanner && !pad.connected && !pad.scanning;
    if (request) {
        pad.scanning = true;
        pad.scan_finished = false;
    }
    if (!scanner) pad.failed = true;
    portEXIT_CRITICAL(&pad_lock);
    if (request) post_request(SCAN_REQUEST);
}

void vibe_pod_pad_connect(void)
{
    if (scanner) post_request(PAIR_REQUEST);
}
