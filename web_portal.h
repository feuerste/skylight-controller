#pragma once

#include "config.h"

// Connect to Wi-Fi (with SoftAP fallback) and start Web Dashboard, REST API, and OTA
void initWebPortal(AppConfig* cfg, LampState* state);

// Service incoming HTTP requests and ArduinoOTA updates
void handleWebPortal();
