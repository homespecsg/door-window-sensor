// Zigbee side: a sleepy end device with one endpoint, IAS Zone (contact switch) + Power Configuration (battery).
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool zb_running(void);                           // stack task exists
bool zb_joined(void);                            // on a Zigbee network (only meaningful while running)
void zb_start(void);
void zb_stop(void);
void zb_report_contact(bool closed);
void zb_report_battery(uint32_t total_mv, uint32_t pct, bool low);
void zb_factory_reset(void);                     // leaves the network, erases the Zigbee data and restarts
