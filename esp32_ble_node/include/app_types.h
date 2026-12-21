#ifndef APP_TYPES_H
#define APP_TYPES_H

#include <stdint.h>

/* Operating modes synchronized with stm32_host/Core/Inc/protocol.h */
enum AppMode : uint8_t {
    MODE_IDLE           = 0,
    MODE_PASSIVE_AUDIT  = 1,
    MODE_GATT_SEC_CHECK = 2
};

#endif /* APP_TYPES_H */
