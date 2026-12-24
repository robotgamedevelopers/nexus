#include "app/engine/window_comfort.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace nexus::app::engine {

WindowComfort system_window_comfort() {
    WindowComfort said;
#if defined(_WIN32)
    BOOL animation = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animation, 0)) said.reduced_motion = animation == FALSE;
    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power)) said.saving_power = power.ACLineStatus == 0 || power.SystemStatusFlag == 1;
#endif
    return said;
}

}  // namespace nexus::app::engine
