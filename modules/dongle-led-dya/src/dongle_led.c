/*
 * Dongle status LED.
 *
 * The receiver is keyless, so without a display or serial console there is no
 * way to tell "firmware not running" from "firmware running but never found the
 * halves". This module encodes the state on led0:
 *
 *   3 quick blinks at boot   -> firmware runs (bootloader/partition OK)
 *   slow 1 Hz blink          -> scanning, 0 peripherals connected
 *   double blink every ~1.5s -> 1 peripheral connected
 *   solid on                 -> 2 peripherals connected
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/bluetooth/conn.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(dongle_led, CONFIG_ZMK_LOG_LEVEL);

#define BOOT_BLINKS 3

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
static struct k_work_delayable led_work;

static uint8_t boot_left = BOOT_BLINKS * 2;
static uint32_t phase;

static int conn_count_cb(struct bt_conn *conn, void *data) {
    int *count = data;
    (*count)++;
    return 0;
}

static int le_conn_count(void) {
#if IS_ENABLED(CONFIG_BT)
    int count = 0;
    bt_conn_foreach(BT_CONN_TYPE_LE, conn_count_cb, &count);
    return count;
#else
    return 0;
#endif
}

static void led_set(bool on) { gpio_pin_set_dt(&led, on ? 1 : 0); }

static void led_work_cb(struct k_work *work) {
    if (boot_left > 0) {
        boot_left--;
        led_set((boot_left % 2) == 0);
        k_work_reschedule(&led_work, K_MSEC(120));
        return;
    }

    const int conns = le_conn_count();

    if (conns >= 2) {
        led_set(true);
        k_work_reschedule(&led_work, K_MSEC(200));
        return;
    }

    if (conns == 1) {
        /* two 120 ms pulses every 1.5 s so it is distinct from the 1 Hz blink */
        const uint32_t step = phase++ % 6;
        led_set(step == 0 || step == 2);
        k_work_reschedule(&led_work, K_MSEC(250));
        return;
    }

    led_set((phase++ % 2) == 0);
    k_work_reschedule(&led_work, K_MSEC(500));
}

static int dongle_led_init(void) {
    if (!device_is_ready(led.port)) {
        LOG_WRN("led0 not ready");
        return 0;
    }

    gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
    k_work_init_delayable(&led_work, led_work_cb);
    k_work_reschedule(&led_work, K_MSEC(120));

    LOG_INF("dongle status LED enabled");
    return 0;
}

SYS_INIT(dongle_led_init, APPLICATION, 90);
