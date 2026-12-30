#pragma once

#include <stdint.h>

namespace TrialFailureTest
{
// Test-only hook. Returns true when it deliberately restarts a pending trial.
bool restartPendingTrial(bool healthReady, char imageLabel);
} // namespace TrialFailureTest
