// NVS 内存替身的故障注入和观察接口，单线程测试使用。
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

void fake_nvs_fail_init(bool cfg, esp_err_t error);
void fake_nvs_fail_write(bool cfg, esp_err_t error);
void fake_nvs_fail_key_write(const char *key);
void fake_nvs_fail_key_commit(const char *key);
void fake_nvs_corrupt_key_read(const char *key);
void fake_nvs_fail_key_read(const char *key, esp_err_t error);
void fake_nvs_fail_read_all(esp_err_t error);
void fake_nvs_fail_delete(void);
void fake_nvs_snapshot(void);
void fake_nvs_restore(void);
void fake_nvs_power_loss_arm(unsigned cut_after);
void fake_nvs_power_loss_disarm(void);
bool fake_nvs_power_loss_tripped(void);
unsigned fake_nvs_mutations(void);
void fake_nvs_reset_mutations(void);
unsigned fake_nvs_erases(bool cfg);
unsigned fake_nvs_writes(void);
unsigned fake_nvs_warnings(void);
unsigned fake_nvs_errors(void);
unsigned fake_nvs_eeprom_loss_logs(void);

#ifdef __cplusplus
}
#endif
