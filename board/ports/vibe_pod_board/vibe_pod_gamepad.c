#include "vibe_pod_gamepad.h"
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#if CONFIG_BT_NIMBLE_ENABLED || CONFIG_BT_HID_HOST_ENABLED
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { SCAN_REQUEST = 1, PAIR_REQUEST = 2 };
static portMUX_TYPE request_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t ready_worker;
static uint32_t startup_requests;

static void post_request(uint32_t bits)
{
    portENTER_CRITICAL(&request_lock);
    TaskHandle_t receiver = ready_worker;
    if (!receiver) startup_requests |= bits;
    portEXIT_CRITICAL(&request_lock);
    if (receiver) xTaskNotify(receiver, bits, eSetBits);
}

// After successful initialization the worker lives until the application exits.
// An init failure can delete its task without a UI event notifying a stale handle.
static void accept_requests(void)
{
    TaskHandle_t receiver = xTaskGetCurrentTaskHandle();
    portENTER_CRITICAL(&request_lock);
    ready_worker = receiver;
    uint32_t bits = startup_requests;
    startup_requests = 0;
    portEXIT_CRITICAL(&request_lock);
    if (bits) xTaskNotify(receiver, bits, eSetBits);
}
#endif

#if CONFIG_BT_NIMBLE_ENABLED
#include "esp_hid_gap.h"
#include "esp_hidh.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"

typedef struct { uint8_t address[6], type; } peer_t;
static peer_t candidate, target, saved;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static vibe_pod_pad_state_t state;
static TaskHandle_t worker;

static void remember(peer_t peer) {
    nvs_handle_t store;
    if (nvs_open("vp_gamepad", NVS_READWRITE, &store) == ESP_OK) {
        if (nvs_set_blob(store, "peer", &peer, sizeof(peer)) == ESP_OK) nvs_commit(store);
        nvs_close(store);
    }
}

void vp_pad_reset_decoder(void);
uint8_t vp_pad_decode(const uint8_t *, uint16_t, uint8_t, const uint8_t *, size_t, uint8_t);

static void event(void *ctx, esp_event_base_t base, int32_t id, void *payload) {
    esp_hidh_event_data_t *p=payload;
    if(id==ESP_HIDH_OPEN_EVENT) {
        portENTER_CRITICAL(&lock);
        if (p->open.status != ESP_OK) {
            state.connecting=false; state.failed=true;
            portEXIT_CRITICAL(&lock);
            return;
        }
        const peer_t peer = target;
        const bool changed = !state.has_saved || memcmp(&saved, &peer, sizeof(peer)) != 0;
        saved = peer;
        state.has_saved=true; state.has_candidate=false; state.scanning=false; state.scan_finished=false;
        state.connected=true; state.connecting=false; state.failed=false; state.input_reports=0;
        if (!state.candidate[0]) snprintf(state.candidate,sizeof(state.candidate),"BLE gamepad");
        portEXIT_CRITICAL(&lock);
        vp_pad_reset_decoder();
        if (changed) remember(peer);
    } else if(id==ESP_HIDH_CLOSE_EVENT) {
        portENTER_CRITICAL(&lock); state.connected=false; state.connecting=false; state.actions=0; portEXIT_CRITICAL(&lock);
    } else if(id==ESP_HIDH_INPUT_EVENT) {
        portENTER_CRITICAL(&lock); state.input_reports++; portEXIT_CRITICAL(&lock);
        esp_hid_raw_report_map_t *maps=NULL; size_t n=0;
        if(esp_hidh_dev_report_maps_get(p->input.dev,&n,&maps)==ESP_OK && p->input.map_index<n) {
            uint8_t actions=vp_pad_decode(maps[p->input.map_index].data,maps[p->input.map_index].len,p->input.report_id,p->input.data,p->input.length,state.actions);
            portENTER_CRITICAL(&lock); state.actions=actions; portEXIT_CRITICAL(&lock);
        }
    }
}
static void host(void *p) { nimble_port_run(); nimble_port_freertos_deinit(); }
void ble_store_config_init(void);
static void run(void *p) {
    nvs_handle_t store;
    if(nvs_flash_init()!=ESP_OK || esp_hid_gap_init(HID_HOST_MODE)!=ESP_OK) goto done;
    esp_hidh_config_t config={.callback=event,.event_stack_size=4096};
    if(esp_hidh_init(&config)!=ESP_OK) goto done;
    ble_store_config_init();
    ble_hs_cfg.store_status_cb=ble_store_util_status_rr;
    nimble_port_freertos_init(host);
    if(nvs_open("vp_gamepad",NVS_READONLY,&store)==ESP_OK) {
        peer_t peer;
        size_t size=sizeof(peer);
        if (nvs_get_blob(store,"peer",&peer,&size)==ESP_OK && size==sizeof(peer) && peer.type<=3) {
            portENTER_CRITICAL(&lock); saved=peer; state.has_saved=true; portEXIT_CRITICAL(&lock);
        }
        nvs_close(store);
    }
    uint32_t pending=0;
    accept_requests();
    for(;;) {
        while (!ble_hs_synced()) vTaskDelay(pdMS_TO_TICKS(100));
        uint32_t request=0;
        xTaskNotifyWait(0,UINT32_MAX,&request,pdMS_TO_TICKS(4000));
        pending |= request;
        vibe_pod_pad_state_t snapshot = vibe_pod_pad_state();
        if(snapshot.connected) { pending=0; continue; }
        if(snapshot.connecting) continue;
        if(pending & SCAN_REQUEST) {
            pending=0;
            portENTER_CRITICAL(&lock); state.scanning=true; state.failed=false; state.has_candidate=false; state.scan_finished=false; state.candidate[0]=0; portEXIT_CRITICAL(&lock);
            esp_hid_scan_result_t *list=NULL; size_t n=0;
            esp_err_t scan_status=esp_hid_scan(4,&n,&list);
            for(esp_hid_scan_result_t *r=list;r;r=r->next) {
                if(r->transport!=ESP_HID_TRANSPORT_BLE || (r->ble.appearance!=0x3c4 && r->ble.appearance!=0x3c3)) continue;
                memcpy(candidate.address,r->bda,6); candidate.type=r->ble.addr_type;
                char name[48]={0}; snprintf(name,sizeof(name),"%s",r->name?r->name:"BLE gamepad");
                portENTER_CRITICAL(&lock); state.has_candidate=true; memcpy(state.candidate,name,sizeof(name)); portEXIT_CRITICAL(&lock);
                break;
            }
            esp_hid_scan_results_free(list);
            portENTER_CRITICAL(&lock); state.scanning=false; state.scan_finished=true; state.failed=(scan_status!=ESP_OK); portEXIT_CRITICAL(&lock);
            continue;
        }
        if(snapshot.has_candidate && !(pending & PAIR_REQUEST)) continue;
        pending=0;
        if(snapshot.has_candidate || snapshot.has_saved) {
            portENTER_CRITICAL(&lock);
            target=snapshot.has_candidate ? candidate : saved;
            state.connecting=true; state.failed=false;
            portEXIT_CRITICAL(&lock);
            if (!esp_hidh_dev_open(target.address,ESP_HID_TRANSPORT_BLE,target.type)) {
                portENTER_CRITICAL(&lock); state.connecting=false; state.failed=true; portEXIT_CRITICAL(&lock);
            }
        }
    }
done:
    portENTER_CRITICAL(&lock); state.failed=true; state.scanning=false; worker=NULL; portEXIT_CRITICAL(&lock);
    vTaskDelete(NULL);
}
void vibe_pod_pad_start(void) { if(!worker) xTaskCreate(run,"vp_pad",6144,NULL,3,&worker); }
void vibe_pod_pad_resume(void) {
    nvs_handle_t store;
    if (nvs_open("vp_gamepad", NVS_READONLY, &store) != ESP_OK) return;
    peer_t peer;
    size_t size = sizeof(peer);
    esp_err_t err = nvs_get_blob(store, "peer", &peer, &size);
    nvs_close(store);
    if (err == ESP_OK && size == sizeof(peer) && peer.type <= 3) vibe_pod_pad_start();
}
void vibe_pod_pad_scan(void) {
    vibe_pod_pad_start();
    portENTER_CRITICAL(&lock);
    bool request = worker && !state.connected && !state.scanning;
    if (request) { state.scanning=true; state.scan_finished=false; }
    if (!worker) state.failed=true;
    portEXIT_CRITICAL(&lock);
    if (request) post_request(SCAN_REQUEST);
}
void vibe_pod_pad_connect(void) { if(worker) post_request(PAIR_REQUEST); }
vibe_pod_pad_state_t vibe_pod_pad_state(void) {
    portENTER_CRITICAL(&lock); vibe_pod_pad_state_t snapshot=state; portEXIT_CRITICAL(&lock); return snapshot;
}
#elif CONFIG_BT_HID_HOST_ENABLED
#include "vibe_pod_joycon.inc"
#else
void vibe_pod_pad_start(void) {}
void vibe_pod_pad_resume(void) {}
void vibe_pod_pad_scan(void) {}
void vibe_pod_pad_connect(void) {}
vibe_pod_pad_state_t vibe_pod_pad_state(void) { return (vibe_pod_pad_state_t){0}; }
#endif
