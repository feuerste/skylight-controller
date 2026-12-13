#pragma once

#include "config.h"

// Initialize physical switch GPIOs with internal pull-ups
void initSwitches();

// Poll and evaluate wall switches (non-blocking) according to configured mode
void updateSwitches(const AppConfig& cfg, const LampState& state);
