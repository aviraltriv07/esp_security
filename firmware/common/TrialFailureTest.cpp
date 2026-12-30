#include "TrialFailureTest.h"

#include "FirmwareHealth.h"

#include <SmingCore.h>

namespace TrialFailureTest
{
bool restartPendingTrial(bool healthReady, char imageLabel)
{
#if defined(HEALTH_TEST_RESTART_DURING_TRIAL)
    if(!healthReady || !FirmwareHealth::isPending()) {
        return false;
    }
    Serial << F("TRIAL FAILURE TEST: intentional restart in pending firmware image ") << imageLabel
           << F("; rBoot will count failed boots.") << endl;
    Serial.flush();
    delay(100);
    System.restart();
    return true;
#else
    (void)healthReady;
    (void)imageLabel;
    return false;
#endif
}
} // namespace TrialFailureTest
