#pragma once

#include "config.h"

// Initialize BLE stack and start passive background sniffer for remote state sync
void initMesh(LampState* state);

// Periodic BLE maintenance (clears scan result cache to prevent heap growth)
void updateMesh();

// High-level Philips Skylight commands
void sendToggle();
void sendDim(bool up);
void sendScene(uint8_t scene_num);
void sendPairingBurst();
