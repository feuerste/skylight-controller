#pragma once

#include "config.h"

// Initialize BLE stack and start passive background sniffer for remote state sync
void initMesh(LampState* state);

// High-level Philips Skylight commands
void sendToggle();
void sendDim(bool up);
void sendScene(uint8_t scene_num);
void sendPairingBurst();
