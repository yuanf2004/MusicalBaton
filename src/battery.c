#include <zephyr/kernel.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/sys/atomic.h>
#include "battery.h"
#include "led.h"

#if DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
static const struct adc_dt_spec sense = ADC_DT_SPEC_GET(DT_PATH(zephyr_user));
static atomic_t level = ATOMIC_INIT(-1);
static ssize_t read_level(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                         void *buf, uint16_t len, uint16_t offset)
{
    int value = atomic_get(&level);
    if (value < 0) { return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY); }
    uint8_t percentage = value;
    return bt_gatt_attr_read(conn, attr, buf, len, offset, &percentage, 1);
}
/* PCB-specific charging signal: 0 inactive, 1 active, 255 unavailable. */
static const struct bt_uuid_128 charger_uuid = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0x12345678, 0x1234, 0x5678, 0x1234, 0x56789abcdef8));
static atomic_t charger_state = ATOMIC_INIT(UINT8_MAX);

static ssize_t read_charger(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                            void *buf, uint16_t len, uint16_t offset)
{
    uint8_t value = atomic_get(&charger_state);
    return bt_gatt_attr_read(conn, attr, buf, len, offset, &value, sizeof(value));
}

/* Read-only standard Battery Service; the app refreshes every 15 seconds. */
BT_GATT_SERVICE_DEFINE(battery_service,
    BT_GATT_PRIMARY_SERVICE(BT_UUID_BAS),
    BT_GATT_CHARACTERISTIC(BT_UUID_BAS_BATTERY_LEVEL, BT_GATT_CHRC_READ,
                           BT_GATT_PERM_READ, read_level, NULL, NULL),
    BT_GATT_CHARACTERISTIC(&charger_uuid.uuid, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ, read_charger, NULL, NULL),
    BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE));

/* Approximate resting single-cell LiPo curve, NOT a calibrated fuel gauge.
 * Charging and load change voltage; validate against the assembled battery. */
static int estimate(int mv)
{
    static const int voltage[] = {3000, 3500, 3650, 3700, 3750, 3800,
                                  3850, 3900, 4000, 4100, 4200};
    if (mv <= voltage[0]) { return 0; }
    for (int i = 1; i < ARRAY_SIZE(voltage); ++i) {
        if (mv < voltage[i]) {
            return (i - 1) * 10 + (mv - voltage[i - 1]) * 10 /
                   (voltage[i] - voltage[i - 1]);
        }
    }
    return 100;
}
int battery_read_millivolts(int32_t *result)
{
    static bool configured;
    int err = 0;
    if (!configured) {
        if (!adc_is_ready_dt(&sense)) { err = -ENODEV; }
        else { err = adc_channel_setup_dt(&sense); }
        configured = err == 0;
    }
    int16_t raw = 0;
    struct adc_sequence sequence = { .buffer = &raw, .buffer_size = sizeof(raw) };
    if (!err) { err = adc_sequence_init_dt(&sense, &sequence); }
    if (!err) { err = adc_read_dt(&sense, &sequence); }
    int32_t mv = raw;
    if (!err) { err = adc_raw_to_millivolts_dt(&sense, &mv); }
    mv *= 2; /* Equal 1 Mohm resistors: ADC reads half the battery voltage. */
    if (!err) { *result = mv; }
    return err;
}

int battery_charger_status(void)
{
    static const struct gpio_dt_spec charger =
        GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), charge_status_gpios);
    static bool configured;
    if (!configured) {
        if (!gpio_is_ready_dt(&charger)) { return -ENODEV; }
        int err = gpio_pin_configure_dt(&charger, GPIO_INPUT);
        if (err) { return err; }
        configured = true;
    }
    return gpio_pin_get_dt(&charger);
}

void battery_poll(void)
{
    static int64_t next_status, next_voltage;
    static int filtered;
    int64_t now = k_uptime_get();
    if (now < next_status) { return; }
    next_status = now + 1000;
    if (now >= next_voltage) {
        next_voltage = now + 10000;
        int32_t mv;
        int err = battery_read_millivolts(&mv);
        if (err || mv < 2500 || mv > 4350) {
            filtered = 0;
            atomic_set(&level, -1);
        } else {
            filtered = filtered ? (filtered * 3 + mv) / 4 : mv;
            atomic_set(&level, estimate(filtered));
        }
    }
    int percentage = atomic_get(&level);
    int status = battery_charger_status();
    uint8_t value = status < 0 ? UINT8_MAX : (uint8_t)status;
    if (atomic_set(&charger_state, value) != value) {
        bt_gatt_notify_uuid(NULL, &charger_uuid.uuid, battery_service.attrs, &value, sizeof(value));
    }
    bool charging = value == 1;
    if (percentage < 0 && !charging) {
        led_set_battery_state(LED_BATTERY_OFF);
    } else {
        led_set_battery_level(MAX(0, percentage), charging);
    }
}
#else
/* DK has no battery divider; do not advertise a fictitious battery level. */
int battery_read_millivolts(int32_t *result) { ARG_UNUSED(result); return -ENOTSUP; }
int battery_charger_status(void) { return -ENOTSUP; }
void battery_poll(void) {}
#endif
