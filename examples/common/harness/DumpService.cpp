#include "DumpService.h"

#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "AppHost.h"
#include "Example.h"
#include "RenderManager.h"
#include "SwapChain.h"
#include "VerifyContext.h"

namespace examples {

DumpService::DumpService(AppHost &host, const RunOptions &options, std::string exampleName, VerifyContext &verify) :
    m_host(&host), m_options(options), m_exampleName(std::move(exampleName)), m_verify(&verify),
    m_golden(options, m_exampleName)
{
}

DumpService::~DumpService() = default;

DumpRequest DumpService::swapChainTarget(AppHost &host, uint32_t imageIndex)
{
    RenderManager &mgr = host.manager();
    const std::vector<vk::Image> &images = mgr.getSwapChain()->getImages();
    if (imageIndex >= images.size()) {
        throw std::runtime_error("swapchain image index out of range: " + std::to_string(imageIndex));
    }
    DumpRequest request;
    request.label = "frame";
    request.image = images[imageIndex];
    request.format = *mgr.getSwapChain()->getImageFormat();
    request.extent = *mgr.getSwapChain()->getExtent2D();
    request.layout = vk::ImageLayout::ePresentSrcKHR;
    request.encoding = DumpEncoding::eColor;
    return request;
}

void DumpService::captureAfterSubmit(Example &example, const FrameContext &frame, bool dumpDue, bool goldenDue)
{
    if (!dumpDue && !goldenDue) {
        return;
    }
    const std::vector<DumpRequest> requests = example.captureRequests(*m_host, frame);
    if (requests.empty()) {
        return;
    }

    if (dumpDue) {
        const std::vector<DumpResult> results =
            DumpImages(m_host->readback(), requests, m_options.dumpDir, m_nextDumpIndex);
        m_nextDumpIndex += static_cast<uint32_t>(requests.size());
        m_written += static_cast<uint32_t>(results.size());
        m_host->noteDumpsWritten(static_cast<uint32_t>(results.size()));

        std::cout << std::fixed << std::setprecision(3);
        for (const DumpResult &result : results) {
            std::cout << "[dump] " << result.path.string() << "  " << result.extent.width << "x" << result.extent.height
                      << "  alpha-coverage=" << result.alphaCoverage << "  mean=(" << result.meanColor.r << ", "
                      << result.meanColor.g << ", " << result.meanColor.b << ")";
            if (result.meanNormalLength > 0.0f) {
                std::cout << "  |n|=" << result.meanNormalLength;
            }
            std::cout << "\n";
        }
        // Example-specific post-processing of the dump (e.g. csm prints the
        // per-cascade coverage from the shadow-layer PPM bytes).
        example.afterDump(results);
    }

    if (goldenDue) {
        const std::vector<DumpResult> results = DumpImages(m_host->readback(), requests, m_golden.stagingDir(), 0);
        for (size_t i = 0; i < results.size() && i < requests.size(); ++i) {
            m_golden.evaluate(requests[i].label, results[i].path, *m_verify);
        }
    }
}

} // namespace examples
