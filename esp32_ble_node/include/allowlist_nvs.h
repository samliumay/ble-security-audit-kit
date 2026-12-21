#ifndef ALLOWLIST_NVS_H
#define ALLOWLIST_NVS_H

#include <stdbool.h>
#include <stdint.h>
#include "lab_config.h"

bool    allowlist_is_valid_mac(const char *mac);
void    allowlist_load(void);
uint8_t allowlist_count(void);
int     allowlist_find_index(const char *mac);
bool    allowlist_add(const char *mac, bool persist);
bool    allowlist_remove(uint8_t index);
void    allowlist_print(void);

#endif /* ALLOWLIST_NVS_H */
