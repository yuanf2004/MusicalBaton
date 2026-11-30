#ifndef MUSICAL_BATON_LED_H
#define MUSICAL_BATON_LED_H

#include <stdbool.h>
#include <stdint.h>

enum led_bluetooth_state {
	LED_BLUETOOTH_OFF,
	LED_BLUETOOTH_ADVERTISING,
	LED_BLUETOOTH_CONNECTED,
};

enum led_battery_state {
	LED_BATTERY_OFF,
	LED_BATTERY_GOOD,
	LED_BATTERY_LOW,
	LED_BATTERY_CRITICAL,
	LED_BATTERY_CHARGING,
	LED_BATTERY_CALIBRATED,
};

int led_init(void);
void led_flash_calibration(void);
void led_flash_hardware_result(bool passed);
/* Entering/leaving CONNECTED flashes three times before the requested state.
 * Timed work handles the animation; repeated states do not restart it.
 */
void led_set_bluetooth_state(enum led_bluetooth_state state);
void led_set_battery_state(enum led_battery_state state);

/* Normal battery display: green at 70%+, yellow at 30-69%, red below 30%. */
void led_set_battery_level(uint8_t percentage, bool charging);

#endif
