#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t captice_portal_start(void);
void captice_portal_configure_dhcp(void);

#ifdef __cplusplus
}
#endif
