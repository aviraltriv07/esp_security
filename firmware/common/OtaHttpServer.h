#pragma once

#include <stdint.h>

namespace OtaHttpServer
{
// Initializes Wi-Fi station mode (from gitignored wifi_config.local.h),
// registers automatic reconnection handlers, and starts the HTTP OTA server.
void begin(char slotLabel, uint32_t ledIntervalMs);
bool isReady();
} // namespace OtaHttpServer
