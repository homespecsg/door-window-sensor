// Pin map of board dws_main v1.0 (pcb/tools/design_main.py). Pins are fixed by the PCB, not tunables.
#pragma once
#define PIN_BAT_EN    0    // high = regulator VIN_SW switch on (total-voltage divider powered)
#define PIN_BAT_ADC   1    // ADC1_CH0, total voltage through R4 / R5
#define PIN_MID_ADC   2    // ADC1_CH1, mid-point through R6 / R7
#define PIN_LED       4    // high = on
#define PIN_MID_EN    5    // driven low only while measuring the mid-point, otherwise floating
#define PIN_BTN       9    // low = pressed (also BOOT)
#define PIN_HALL      10   // DRV5032FA: low = magnet near = closed
#define PIN_PROTO_SW  11   // slide switch SW1 to GND: read once at start, selects Matter or Zigbee
#define ADC_CH_BAT    ADC_CHANNEL_0
#define ADC_CH_MID    ADC_CHANNEL_1
