#include "vibe_pod_power.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { STANDBY_MS = 120000 };
typedef enum { TRANSITION_KEY_OFF, TRANSITION_IDLE_OFF, TRANSITION_RESTART } transition_t;

static portMUX_TYPE power_lock = portMUX_INITIALIZER_UNLOCKED;
static vibe_pod_power_state_t state;
static esp_err_t last_error;
static unsigned activities;
static unsigned background_owners;
static bool screen_requested = true;
static bool screen_applied = true;
static TickType_t standby_since;
static vibe_pod_power_prepare_t prepare_handler;
static void *prepare_context;

esp_err_t vibe_pod_power_set_prepare(vibe_pod_power_prepare_t prepare, void *context)
{
    if (!prepare) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&power_lock);
    const bool running = state == VIBE_POD_POWER_RUNNING;
    if (running) {
        prepare_handler = prepare;
        prepare_context = context;
    }
    portEXIT_CRITICAL(&power_lock);
    return running ? ESP_OK : ESP_ERR_INVALID_STATE;
}

vibe_pod_power_state_t vibe_pod_power_state(esp_err_t *error)
{
    portENTER_CRITICAL(&power_lock);
    const vibe_pod_power_state_t value = state;
    if (error) *error = last_error;
    portEXIT_CRITICAL(&power_lock);
    return value;
}

bool vibe_pod_power_shutdown_pending(void)
{
    return vibe_pod_power_state(NULL) != VIBE_POD_POWER_RUNNING;
}

esp_err_t vibe_pod_power_activity_begin(void)
{
    portENTER_CRITICAL(&power_lock);
    const bool running = state == VIBE_POD_POWER_RUNNING;
    if (running) ++activities;
    portEXIT_CRITICAL(&power_lock);
    return running ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void vibe_pod_power_activity_end(void)
{
    portENTER_CRITICAL(&power_lock);
    if (activities) --activities;
    portEXIT_CRITICAL(&power_lock);
}

esp_err_t vibe_pod_power_wait_idle(uint32_t timeout_ms)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        portENTER_CRITICAL(&power_lock);
        const bool idle = activities == 0;
        const bool requested = state == VIBE_POD_POWER_PREPARING;
        portEXIT_CRITICAL(&power_lock);
        if (!requested) return ESP_ERR_INVALID_STATE;
        if (idle) return ESP_OK;
        if (xTaskGetTickCount() - start >= timeout) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
}

bool vibe_pod_power_screen_on_requested(void)
{
    portENTER_CRITICAL(&power_lock);
    const bool on = screen_requested;
    portEXIT_CRITICAL(&power_lock);
    return on;
}

void vibe_pod_power_screen_toggle(void)
{
    portENTER_CRITICAL(&power_lock);
    if (state == VIBE_POD_POWER_RUNNING) {
        screen_requested = !screen_requested;
        standby_since = xTaskGetTickCount();
    }
    portEXIT_CRITICAL(&power_lock);
}

void vibe_pod_power_screen_applied(bool on)
{
    portENTER_CRITICAL(&power_lock);
    if (screen_applied != on) standby_since = xTaskGetTickCount();
    screen_applied = on;
    portEXIT_CRITICAL(&power_lock);
}

esp_err_t vibe_pod_power_background_begin(void)
{
    portENTER_CRITICAL(&power_lock);
    const bool running = state == VIBE_POD_POWER_RUNNING;
    if (running) ++background_owners;
    portEXIT_CRITICAL(&power_lock);
    return running ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void vibe_pod_power_background_end(void)
{
    portENTER_CRITICAL(&power_lock);
    if (background_owners && --background_owners == 0 && !screen_applied)
        standby_since = xTaskGetTickCount();
    portEXIT_CRITICAL(&power_lock);
}

void vibe_pod_power_note_playback(void)
{
    portENTER_CRITICAL(&power_lock);
    if (!screen_applied) standby_since = xTaskGetTickCount();
    portEXIT_CRITICAL(&power_lock);
}

static bool standby_due_locked(void)
{
    return state == VIBE_POD_POWER_RUNNING && prepare_handler && !screen_requested &&
           !screen_applied && !activities && !background_owners &&
           (TickType_t)(xTaskGetTickCount() - standby_since) >= pdMS_TO_TICKS(STANDBY_MS);
}

bool vibe_pod_power_standby_due(void)
{
    portENTER_CRITICAL(&power_lock);
    const bool due = standby_due_locked();
    portEXIT_CRITICAL(&power_lock);
    return due;
}

static esp_err_t prepare_power_transition(transition_t transition)
{
    portENTER_CRITICAL(&power_lock);
    const bool retry = transition == TRANSITION_RESTART && state == VIBE_POD_POWER_FAILED;
    if (transition == TRANSITION_IDLE_OFF && !standby_due_locked()) {
        portEXIT_CRITICAL(&power_lock);
        return ESP_ERR_NOT_FINISHED;
    }
    if ((state != VIBE_POD_POWER_RUNNING && !retry) || !prepare_handler) {
        if (!prepare_handler && state == VIBE_POD_POWER_RUNNING) {
            state = VIBE_POD_POWER_FAILED;
            last_error = ESP_ERR_NOT_SUPPORTED;
            screen_requested = true;
        }
        portEXIT_CRITICAL(&power_lock);
        return ESP_ERR_INVALID_STATE;
    }
    state = VIBE_POD_POWER_PREPARING;
    vibe_pod_power_prepare_t handler = prepare_handler;
    void *context = prepare_context;
    portEXIT_CRITICAL(&power_lock);

    const esp_err_t err = handler(context);
    portENTER_CRITICAL(&power_lock);
    last_error = err;
    state = err == ESP_OK ? VIBE_POD_POWER_READY :
            err == ESP_ERR_NOT_FINISHED && !retry ? VIBE_POD_POWER_RUNNING : VIBE_POD_POWER_FAILED;
    if (state == VIBE_POD_POWER_FAILED) screen_requested = true;
    portEXIT_CRITICAL(&power_lock);
    return err;
}

esp_err_t vibe_pod_power_prepare_shutdown(void)
{
    return prepare_power_transition(TRANSITION_KEY_OFF);
}

esp_err_t vibe_pod_power_prepare_standby(void)
{
    return prepare_power_transition(TRANSITION_IDLE_OFF);
}

esp_err_t vibe_pod_power_prepare_restart(void)
{
    return prepare_power_transition(TRANSITION_RESTART);
}

void vibe_pod_power_shutdown_failed(esp_err_t error)
{
    portENTER_CRITICAL(&power_lock);
    last_error = error;
    state = VIBE_POD_POWER_FAILED;
    screen_requested = true;
    portEXIT_CRITICAL(&power_lock);
}
