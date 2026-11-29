// Tanmatsu handheld (Nicolai Electronics / Konsool) — ESP32-C6 radio coprocessor.
// The SX1262 LoRa modem is wired to the C6 (not the P4 app processor) on SPI2.
// Pins from nicolai-electronics/tanmatsu-radio main/tanmatsu/tanmatsu_hardware.h (MIT).
// RF switch on DIO2 + 1.8 V TCXO on DIO3 per nicolai-electronics/tanmatsu-lora driver.
#define I2C_SDA 6 // I2C pins for this board
#define I2C_SCL 7

#define USE_SX1262
#define LORA_SCK 0
#define LORA_MISO 3
#define LORA_MOSI 2
#define LORA_CS 1
#define LORA_RESET 10
#define SX126X_CS LORA_CS
#define SX126X_DIO1 4
#define SX126X_BUSY 5
#define SX126X_RESET LORA_RESET
#define SX126X_DIO2_AS_RF_SWITCH
#define SX126X_DIO3_TCXO_VOLTAGE 1.8

#define SERIAL_PRINT_PORT 1
