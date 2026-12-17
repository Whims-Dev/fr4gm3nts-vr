#include "device_provider.h"

#include <openvr_driver.h>

#include <cstring>

namespace {
fvr::DeviceProvider g_provider;
}

// SteamVR's entry point into every driver DLL.
extern "C" __declspec(dllexport) void* HmdDriverFactory(const char* interfaceName, int* returnCode)
{
    if (std::strcmp(interfaceName, vr::IServerTrackedDeviceProvider_Version) == 0)
        return static_cast<vr::IServerTrackedDeviceProvider*>(&g_provider);

    if (returnCode)
        *returnCode = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
