#include "hardware_check.h"
#include "led.h"
#include "sensor.h"
#include <errno.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/devicetree.h>
#include "battery.h"
#include <zephyr/sys/printk.h>

#define USER_NODE DT_PATH(zephyr_user)

#if DT_PROP_HAS_NAME(USER_NODE, io_channels, battery)
static int check_battery(void)
{
	int32_t mv;
	int err = battery_read_millivolts(&mv);
	if (err) { return err; }
	printk("Hardware check: battery sense %d mV\n", (int)mv);
	return mv >= 2500 && mv <= 4350 ? 0 : -ERANGE;
}
#endif

void run_hardware_check(int bluetooth_init_status)
{
	int imu = sensor_check_hardware();
	bool bluetooth_ok = bluetooth_init_status == 0 && bt_is_ready();
	bool passed = imu == 0 && bluetooth_ok;
	printk("Hardware check: IMU %d, Bluetooth ready %d\n", imu, bluetooth_ok);
#if DT_PROP_HAS_NAME(USER_NODE, io_channels, battery)
	int battery = check_battery();
	printk("Hardware check: battery result %d\n", battery);
	passed = passed && battery == 0;
#else
	printk("Hardware check: battery sense not fitted\n");
#endif
#if DT_NODE_HAS_PROP(USER_NODE, charge_status_gpios)
	int status = battery_charger_status();
	printk("Hardware check: charger status %d (1 charging, 0 inactive)\n", status);
	passed = passed && status >= 0;
#endif
	printk("Hardware check: %s\n", passed ? "PASS" : "FAIL");
	led_flash_hardware_result(passed);
}
