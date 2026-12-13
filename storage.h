#pragma once

#include "config.h"

// Initialize NVS storage, load user config, and allocate a wear-leveled sequence block
void initStorage(AppConfig& cfg);

// Persist updated configuration values to NVS
void saveStorageConfig(const AppConfig& cfg);

// Allocate the next 24-bit BLE Mesh sequence number (persists every SEQ_BLOCK_SIZE)
uint32_t nextSequence();

// Allocate the next transaction ID in range 0x80..0xFF
uint8_t nextTransaction();
