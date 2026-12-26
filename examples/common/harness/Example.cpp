#include "Example.h"

#include "AppHost.h"
#include "DumpService.h"
#include "typedefs.h"

namespace examples {

DeviceRequirement Example::deviceRequirement() const
{
    return {};
}

std::shared_ptr<Camera> Example::camera() const
{
    return nullptr;
}

std::vector<DumpRequest> Example::captureRequests(AppHost &host, const FrameContext &frame)
{
    return {DumpService::swapChainTarget(host, frame.imageIndex)};
}

} // namespace examples
