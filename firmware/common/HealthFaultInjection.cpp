// Compile only for isolated rollback test images by defining one HEALTH_TEST_* macro.
// Never define these macros in production builds.
#include <stdint.h>

#if defined(HEALTH_TEST_CRASH_PRE_INIT)
namespace
{
struct EarlyCrash {
    EarlyCrash()
    {
        *reinterpret_cast<volatile uint32_t*>(0) = 0xDEAD;
    }
};
EarlyCrash earlyCrash;
} // namespace
#elif defined(HEALTH_TEST_HANG_PRE_INIT)
namespace
{
struct EarlyHang {
    EarlyHang()
    {
        for(;;) {
        }
    }
};
EarlyHang earlyHang;
} // namespace
#endif
