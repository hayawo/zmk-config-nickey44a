/* SPDX-License-Identifier: MIT */
/*
 * BLE report pacer.
 *
 * ZMK sends one mouse report per input sync. Over BLE the host takes at most
 * about one report per connection interval; when the pad syncs faster (the
 * TPS43 reports every ~13 ms, some hosts use a 15 ms interval), ZMK's mouse
 * report queue fills up, every further report waits 100 ms for a free slot,
 * and the cursor lags behind the finger until the motion stops.
 *
 * While the output is BLE, this processor lets at most one sync through per
 * connection interval (+ margin). Syncs in between are cleared, so the input
 * listener keeps adding the deltas into the next report: no motion is lost,
 * and the queue never backs up. A pending remainder is flushed by a delayed
 * zero-value sync on the pad device.
 */
#define DT_DRV_COMPAT zmk_input_processor_ble_pacer
#include <zephyr/device.h>
#include <zephyr/kernel.h>

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#include <zephyr/bluetooth/conn.h>
#include <zephyr/input/input.h>
#include <drivers/input_processor.h>
#include <zmk/endpoints.h>
#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1, "ble-pacer supports a single instance");

struct ble_pacer_config {
    const struct device *input_dev;
    int32_t margin_us;
};

struct ble_pacer_data {
    struct k_work_delayable flush_work;
    struct k_spinlock lock;
    int64_t last_sync_us;
    bool pending;
};

static struct ble_pacer_data ble_pacer_data_0;
static const struct ble_pacer_config ble_pacer_config_0 = {
    .input_dev = DEVICE_DT_GET(DT_INST_PHANDLE(0, input_device)),
    .margin_us = DT_INST_PROP(0, margin_us),
};

/* Connection interval to the host, in 1.25 ms units (0 = not connected). */
static atomic_t host_interval;
static struct bt_conn *host_conn;

static void track_conn(struct bt_conn *conn, const char *what) {
    struct bt_conn_info info;

    if (bt_conn_get_info(conn, &info) < 0 || info.role != BT_CONN_ROLE_PERIPHERAL) {
        return; /* split link to the left half, not the host */
    }
    host_conn = conn;
    atomic_set(&host_interval, info.le.interval);
    LOG_INF("BLE to-host %s: interval %u.%02u ms latency %u timeout %u ms", what,
            info.le.interval * 125 / 100, info.le.interval * 125 % 100, info.le.latency,
            info.le.timeout * 10);
}

static void connected(struct bt_conn *conn, uint8_t err) {
    if (!err) {
        track_conn(conn, "connected");
    }
}

static void disconnected(struct bt_conn *conn, uint8_t reason) {
    if (conn == host_conn) {
        host_conn = NULL;
        atomic_set(&host_interval, 0);
    }
}

static void le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
                             uint16_t timeout) {
    track_conn(conn, "params updated");
}

BT_CONN_CB_DEFINE(ble_pacer_conn_cb) = {
    .connected = connected,
    .disconnected = disconnected,
    .le_param_updated = le_param_updated,
};

static int64_t now_us(void) { return k_ticks_to_us_floor64(k_uptime_ticks()); }

/* Minimum time between reports, or 0 when no pacing is needed. */
static int64_t pace_us(const struct ble_pacer_config *cfg) {
    if (zmk_endpoints_selected().transport != ZMK_TRANSPORT_BLE) {
        return 0;
    }
    atomic_val_t interval = atomic_get(&host_interval);
    return interval ? interval * 1250 + cfg->margin_us : 0;
}

static void flush_work_handler(struct k_work *work) {
    struct ble_pacer_data *data = &ble_pacer_data_0;
    k_spinlock_key_t key = k_spin_lock(&data->lock);
    bool pending = data->pending;
    k_spin_unlock(&data->lock, key);

    if (pending) {
        /* Runs through the listener again; this sync passes and sends the sum. */
        input_report_rel(ble_pacer_config_0.input_dev, INPUT_REL_X, 0, true, K_NO_WAIT);
    }
}

static int handle_event(const struct device *dev, struct input_event *event, uint32_t param1,
                        uint32_t param2, struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);
    struct ble_pacer_data *data = dev->data;
    const struct ble_pacer_config *cfg = dev->config;

    if (!event->sync) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    int64_t pace = pace_us(cfg);
    int64_t now = now_us();
    int64_t wait = 0;
    k_spinlock_key_t key = k_spin_lock(&data->lock);
    if (pace > 0 && event->type == INPUT_EV_REL && now - data->last_sync_us < pace) {
        /* Too soon: keep accumulating in the listener. Buttons always sync. */
        event->sync = false;
        data->pending = true;
        wait = data->last_sync_us + pace - now;
    } else {
        data->last_sync_us = now;
        data->pending = false;
    }
    k_spin_unlock(&data->lock, key);

    if (wait > 0) {
        k_work_schedule(&data->flush_work, K_USEC(wait));
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static int ble_pacer_init(const struct device *dev) {
    struct ble_pacer_data *data = dev->data;

    k_work_init_delayable(&data->flush_work, flush_work_handler);
    return 0;
}

static const struct zmk_input_processor_driver_api api = {.handle_event = handle_event};

DEVICE_DT_INST_DEFINE(0, ble_pacer_init, NULL, &ble_pacer_data_0, &ble_pacer_config_0,
                      POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &api);

#endif
