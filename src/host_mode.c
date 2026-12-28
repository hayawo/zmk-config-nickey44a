/*
 * Host mode: while the keyboard sends to a chosen Bluetooth profile (by default BT_SEL 1 and 3,
 * the iPad and the iPhone), keep the keymap layer named CONFIG_MKB_HOST_MODE_LAYER_NAME active.
 * Over USB, or on any other profile, the layer is turned off.
 */

#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/keymap.h>

LOG_MODULE_REGISTER(mkb_host_mode, CONFIG_ZMK_LOG_LEVEL);

static int find_layer(void) {
    for (zmk_keymap_layer_index_t i = 0; i < ZMK_KEYMAP_LAYERS_LEN; i++) {
        zmk_keymap_layer_id_t id = zmk_keymap_layer_index_to_id(i);
        const char *name = zmk_keymap_layer_name(id);
        if (name && strcmp(name, CONFIG_MKB_HOST_MODE_LAYER_NAME) == 0) {
            return id;
        }
    }
    return -1;
}

static void update_host_mode(struct k_work *work) {
    int layer = find_layer();
    if (layer < 0) {
        LOG_WRN("No layer named %s", CONFIG_MKB_HOST_MODE_LAYER_NAME);
        return;
    }

    struct zmk_endpoint_instance ep = zmk_endpoints_selected();
    bool on = ep.transport == ZMK_TRANSPORT_BLE && ep.ble.profile_index >= 0 &&
              ep.ble.profile_index < 32 &&
              (CONFIG_MKB_HOST_MODE_PROFILES & BIT(ep.ble.profile_index));

    if (on != zmk_keymap_layer_active(layer)) {
        LOG_INF("Host mode %s (profile %d)", on ? "on" : "off", ep.ble.profile_index);
        if (on) {
            zmk_keymap_layer_activate(layer);
        } else {
            zmk_keymap_layer_deactivate(layer);
        }
    }
}

static K_WORK_DELAYABLE_DEFINE(host_mode_work, update_host_mode);

static int host_mode_listener(const zmk_event_t *eh) {
    k_work_reschedule(&host_mode_work, K_NO_WAIT);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(mkb_host_mode, host_mode_listener);
ZMK_SUBSCRIPTION(mkb_host_mode, zmk_endpoint_changed);

static int host_mode_init(void) {
    // The endpoint is restored from settings after boot; check again once that has happened.
    k_work_schedule(&host_mode_work, K_SECONDS(3));
    return 0;
}

SYS_INIT(host_mode_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
