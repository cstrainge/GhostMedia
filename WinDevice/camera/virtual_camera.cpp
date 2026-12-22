#include "virtual_camera.h"

#include "camera_id.h"

#define NOMINMAX
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include <cstdio>
#include <stdexcept>

namespace ghostmedia::win {
namespace {
void require(HRESULT result) {
    if (result == REGDB_E_CLASSNOTREG) {
        throw std::runtime_error("the camera is not installed on this PC");
    }
    if (FAILED(result)) {
        char text[64];
        std::snprintf(text, sizeof(text), "Windows refused the camera: 0x%08lx", static_cast<unsigned long>(result));
        throw std::runtime_error(text);
    }
}
}

struct VirtualCamera::Impl {
    Impl() : com(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))), started(MFStartup(MF_VERSION, MFSTARTUP_LITE)) {}
    ~Impl() {
        if (camera != nullptr) {
            (void)camera->Remove();
            (void)camera->Shutdown();
            camera.Reset();
        }
        if (SUCCEEDED(started)) {
            MFShutdown();
        }
        if (com) {
            CoUninitialize();
        }
    }
    const bool com;
    const HRESULT started;
    Microsoft::WRL::ComPtr<IMFVirtualCamera> camera;
};

VirtualCamera::VirtualCamera() : impl_(std::make_unique<Impl>()) {
    require(impl_->started);
    require(MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                  MFVirtualCameraAccess_CurrentUser, kCameraName, kCameraSourceIdText, nullptr, 0u,
                                  &impl_->camera));
    require(impl_->camera->Start(nullptr));
}

VirtualCamera::~VirtualCamera() = default;

}
