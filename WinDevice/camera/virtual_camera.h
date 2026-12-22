#pragma once

#include <memory>

namespace ghostmedia::win {

// Offers the GhostMedia camera to this user's applications for as long as it exists.
// Install-Camera.ps1 must have registered the camera source. Create and destroy it on the
// same thread. Throws if Windows refuses.
class VirtualCamera {
public:
    VirtualCamera();
    ~VirtualCamera();
    VirtualCamera(const VirtualCamera &) = delete;
    VirtualCamera &operator=(const VirtualCamera &) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
