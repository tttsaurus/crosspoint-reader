#pragma once

// X4 Classic's first deployment is a one-owner tailnet with a small peer map.
// These mirror the upstream Kconfig defaults/choices without replacing the
// firmware's generated sdkconfig.h.
#define CONFIG_ML_MAX_PEERS 4
#define CONFIG_ML_NVS_MAX_PEERS 16
#define CONFIG_ML_H2_BUFFER_SIZE_KB 64
#define CONFIG_ML_JSON_BUFFER_SIZE_KB 64
#define CONFIG_ML_DERP_REGION 9
#define CONFIG_ML_DERP_VERIFY_CERT 1
#define CONFIG_ML_DEVICE_NAME "crosspoint"
#define CONFIG_ML_PRIORITY_PEER_IP ""
#define CONFIG_ML_PACKET_FILTER_ENFORCE 1
#define CONFIG_ML_FILTER_MAX_ENTRIES 1024
#define CONFIG_ML_UDP_RX_TASK_PRIO 7
#define CONFIG_ML_STOP_TIMEOUT_MS 5000

// CONFIG_ML_ENABLE_CONFIG_HTTPD, CONFIG_ML_ENABLE_CELLULAR,
// CONFIG_ML_SUBNET_ROUTER, CONFIG_ML_OTA_ROLLBACK, and zero-copy WG are
// intentionally undefined: this product uses none of those features.

#if !defined(CONFIG_MBEDTLS_CERTIFICATE_BUNDLE) || !CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#error "MicroLink DERP requires the ESP-IDF certificate bundle"
#endif
