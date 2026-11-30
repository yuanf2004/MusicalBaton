#ifndef BATON_BATTERY_H
#define BATON_BATTERY_H

#include <stdint.h>

int battery_read_millivolts(int32_t *result);
int battery_charger_status(void);
void battery_poll(void);

#endif
