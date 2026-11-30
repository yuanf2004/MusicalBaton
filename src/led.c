#include "led.h"

#include <errno.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define FADE_UPDATE_INTERVAL K_MSEC(60)
#define FADE_STEPS 25U
#define TRANSITION_FLASH_INTERVAL K_MSEC(100)
#define TRANSITION_FLASH_PHASES 6U
#define BLE_LED_NODE DT_ALIAS(ble_led)

BUILD_ASSERT(DT_NODE_HAS_STATUS(BLE_LED_NODE, okay),
	     "The board overlay must define the ble-led alias");

static const struct pwm_dt_spec bluetooth_led =
	PWM_DT_SPEC_GET(BLE_LED_NODE);

/* RGB aliases exist on the custom PCB but are optional for development. */
#if DT_NODE_HAS_STATUS(DT_ALIAS(rgb_red_led), okay) && \
	DT_NODE_HAS_STATUS(DT_ALIAS(rgb_green_led), okay) && \
	DT_NODE_HAS_STATUS(DT_ALIAS(rgb_blue_led), okay)
#define HAS_BATTERY_RGB 1
static const struct gpio_dt_spec rgb_red_led =
	GPIO_DT_SPEC_GET(DT_ALIAS(rgb_red_led), gpios);
static const struct pwm_dt_spec rgb_green_led = PWM_DT_SPEC_GET(DT_ALIAS(rgb_green_led));
static const struct gpio_dt_spec rgb_blue_led =
	GPIO_DT_SPEC_GET(DT_ALIAS(rgb_blue_led), gpios);
#else
#define HAS_BATTERY_RGB 0
#endif

static enum led_bluetooth_state bluetooth_state;
static uint8_t fade_step;
static bool fade_up;
static bool initialized;
static bool transition_flashing;
static bool calibration_flashing;
static uint8_t transition_phase;
static K_MUTEX_DEFINE(led_mutex);

static void bluetooth_led_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(bluetooth_led_work,
			       bluetooth_led_handler);

static void set_bluetooth_brightness(uint8_t step)
{
	uint32_t pulse_width;
	int ret;

	if (step > FADE_STEPS) {
		step = FADE_STEPS;
	}

	pulse_width = (bluetooth_led.period * step) / FADE_STEPS;
	ret = pwm_set_pulse_dt(&bluetooth_led, pulse_width);
	if (ret < 0) {
		printk("Failed to update Bluetooth LED: %d\n", ret);
	}
}

#if HAS_BATTERY_RGB
static void set_gpio(const struct gpio_dt_spec *led, bool on)
{
	int ret = gpio_pin_set_dt(led, on ? 1 : 0);

	if (ret < 0) {
		printk("Failed to update battery LED: %d\n", ret);
	}
}

static int configure_gpio_led(const struct gpio_dt_spec *led)
{
	if (!gpio_is_ready_dt(led)) {
		return -ENODEV;
	}

	return gpio_pin_configure_dt(led, GPIO_OUTPUT_INACTIVE);
}
#endif

/* Caller holds led_mutex. Apply the latest requested steady LED behavior. */
static void apply_bluetooth_state(void)
{
	switch (bluetooth_state) {
	case LED_BLUETOOTH_ADVERTISING:
		fade_step = 0U;
		fade_up = true;
		set_bluetooth_brightness(0U);
		k_work_reschedule(&bluetooth_led_work, FADE_UPDATE_INTERVAL);
		break;
	case LED_BLUETOOTH_CONNECTED:
		set_bluetooth_brightness(FADE_STEPS);
		break;
	case LED_BLUETOOTH_OFF:
	default:
		set_bluetooth_brightness(0U);
		break;
	}
}

static void bluetooth_led_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	k_mutex_lock(&led_mutex, K_FOREVER);

	if (initialized && transition_flashing) {
		transition_phase++;
		if (calibration_flashing && transition_phase <= TRANSITION_FLASH_PHASES) {
			set_bluetooth_brightness(transition_phase % 2U ? FADE_STEPS : 0U);
			k_work_reschedule(&bluetooth_led_work, K_MSEC(160));
		} else if (transition_phase < TRANSITION_FLASH_PHASES) {
			set_bluetooth_brightness((transition_phase % 2U) ?
						0U : FADE_STEPS);
			k_work_reschedule(&bluetooth_led_work,
					  TRANSITION_FLASH_INTERVAL);
		} else {
			transition_flashing = false;
			calibration_flashing = false;
			apply_bluetooth_state();
		}
	} else if (initialized &&
		   bluetooth_state == LED_BLUETOOTH_ADVERTISING) {
		set_bluetooth_brightness(fade_step);

		if (fade_up) {
			if (fade_step >= FADE_STEPS) {
				fade_up = false;
				fade_step--;
			} else {
				fade_step++;
			}
		} else if (fade_step == 0U) {
			fade_up = true;
			fade_step++;
		} else {
			fade_step--;
		}

		k_work_reschedule(&bluetooth_led_work,
				  FADE_UPDATE_INTERVAL);
	}

	k_mutex_unlock(&led_mutex);
}

int led_init(void)
{
	int ret;

	if (!pwm_is_ready_dt(&bluetooth_led)) {
		printk("Bluetooth LED PWM is not ready\n");
		return -ENODEV;
	}

	ret = pwm_set_pulse_dt(&bluetooth_led, 0U);
	if (ret < 0) {
		printk("Bluetooth LED initialization failed: %d\n", ret);
		return ret;
	}

#if HAS_BATTERY_RGB
	ret = configure_gpio_led(&rgb_red_led);
	if (ret < 0) {
		return ret;
	}
	ret = pwm_is_ready_dt(&rgb_green_led) ? pwm_set_pulse_dt(&rgb_green_led, 0) : -ENODEV;
	if (ret < 0) {
		return ret;
	}
	ret = configure_gpio_led(&rgb_blue_led);
	if (ret < 0) {
		return ret;
	}
#endif

	bluetooth_state = LED_BLUETOOTH_OFF;
	fade_step = 0U;
	fade_up = true;
	initialized = true;
	return 0;
}

void led_set_bluetooth_state(enum led_bluetooth_state state)
{
	if (!initialized) {
		return;
	}

	k_mutex_lock(&led_mutex, K_FOREVER);
	if (state == bluetooth_state) {
		k_mutex_unlock(&led_mutex);
		return;
	}

	bool connection_changed = (state == LED_BLUETOOTH_CONNECTED) !=
				  (bluetooth_state == LED_BLUETOOTH_CONNECTED);

	bluetooth_state = state;
	if (connection_changed) {
		calibration_flashing = false;
		/* Start with ON, then alternate every 100 ms for three flashes.
		 * A new connection/disconnection restarts the transition.
		 */
		k_work_cancel_delayable(&bluetooth_led_work);
		transition_flashing = true;
		transition_phase = 0U;
		set_bluetooth_brightness(FADE_STEPS);
		k_work_reschedule(&bluetooth_led_work, TRANSITION_FLASH_INTERVAL);
	} else if (!transition_flashing) {
		k_work_cancel_delayable(&bluetooth_led_work);
		apply_bluetooth_state();
	}
	/* During a disconnect flash, OFF/ADVERTISING changes only update the
	 * final destination, so an advertising restart cannot cut flashes short.
	 */

	k_mutex_unlock(&led_mutex);
}

#if HAS_BATTERY_RGB
static enum led_battery_state battery_state, result_color;
static unsigned int result_phases;

static void apply_battery_color(enum led_battery_state state)
{
	bool red = false;
	uint8_t green = 0;

	if (!initialized) {
		return;
	}

	switch (state) {
	case LED_BATTERY_GOOD:
		green = FADE_STEPS;
		break;
	case LED_BATTERY_LOW:
		red = true;
		green = FADE_STEPS;
		break;
	case LED_BATTERY_CRITICAL:
		red = true;
		break;
	case LED_BATTERY_CHARGING:
		/* A complete fade in and out takes three seconds at 60 ms per step. */
		{
			uint8_t phase = (k_uptime_get() / 60) % (2 * FADE_STEPS);
			green = phase <= FADE_STEPS ? phase : 2 * FADE_STEPS - phase;
		}
		break;
	case LED_BATTERY_CALIBRATED:
	case LED_BATTERY_OFF:
	default:
		break;
	}

	set_gpio(&rgb_red_led, red);
	int err = pwm_set_pulse_dt(&rgb_green_led, rgb_green_led.period * green / FADE_STEPS);
	if (err) { printk("Failed to update battery green PWM: %d\n", err); }
	set_gpio(&rgb_blue_led, state == LED_BATTERY_CALIBRATED);
}

static void battery_led_tick(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(battery_led_work, battery_led_tick);

static void battery_led_tick(struct k_work *work)
{
	ARG_UNUSED(work);
	k_mutex_lock(&led_mutex, K_FOREVER);
	if (result_phases) {
		result_phases--;
		apply_battery_color(result_phases == 0 ? battery_state :
				    (result_phases % 2 ? LED_BATTERY_OFF : result_color));
	} else if (battery_state == LED_BATTERY_CHARGING) {
		apply_battery_color(battery_state);
	}
	if (result_phases) {
		k_work_reschedule(&battery_led_work, K_MSEC(160));
	} else if (battery_state == LED_BATTERY_CHARGING) {
		k_work_reschedule(&battery_led_work, FADE_UPDATE_INTERVAL);
	}
	k_mutex_unlock(&led_mutex);
}
#endif

#if HAS_BATTERY_RGB
static void flash_rgb(enum led_battery_state color)
{
	result_color = color;
	result_phases = 7;
	apply_battery_color(LED_BATTERY_OFF);
	k_work_reschedule(&battery_led_work, K_MSEC(160));
}
#endif

void led_flash_calibration(void)
{
	k_mutex_lock(&led_mutex, K_FOREVER);
	transition_flashing = true;
	/* Start with an off gap so the first pulse is visible when connected. */
	transition_phase = 0;
	set_bluetooth_brightness(0);
	k_work_reschedule(&bluetooth_led_work, K_MSEC(160));
	calibration_flashing = true;
#if HAS_BATTERY_RGB
	flash_rgb(LED_BATTERY_CALIBRATED);
#endif
	k_mutex_unlock(&led_mutex);
}

void led_flash_hardware_result(bool passed)
{
#if HAS_BATTERY_RGB
	k_mutex_lock(&led_mutex, K_FOREVER);
	flash_rgb(passed ? LED_BATTERY_GOOD : LED_BATTERY_CRITICAL);
	k_mutex_unlock(&led_mutex);
#else
	ARG_UNUSED(passed);
#endif
}

void led_set_battery_state(enum led_battery_state state)
{
#if HAS_BATTERY_RGB
	k_mutex_lock(&led_mutex, K_FOREVER);
	if (battery_state != state) {
		battery_state = state;
		if (!result_phases) {
			apply_battery_color(state);
			if (state == LED_BATTERY_CHARGING) {
				k_work_reschedule(&battery_led_work, FADE_UPDATE_INTERVAL);
			}
		}
	}
	k_mutex_unlock(&led_mutex);
#else
	ARG_UNUSED(state);
#endif
}

void led_set_battery_level(uint8_t percentage, bool charging)
{
	if (charging) {
		led_set_battery_state(LED_BATTERY_CHARGING);
	} else if (percentage < 30U) {
		led_set_battery_state(LED_BATTERY_CRITICAL);
	} else if (percentage < 70U) {
		led_set_battery_state(LED_BATTERY_LOW);
	} else {
		led_set_battery_state(LED_BATTERY_GOOD);
	}
}
