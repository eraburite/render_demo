#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include <vulkan/vulkan.hpp>

// Owns the debug utils messenger and exposes the validation layer/extension
// configuration shared by instance and device creation.
class GraphicsDebugger {
public:
    GraphicsDebugger();
    ~GraphicsDebugger();

    bool checkValidationLayerSupport() const;
    void setupDebugMessenger(const std::shared_ptr<vk::Instance> &instance);

    std::vector<const char *> getRequiredLayerNames() const;
    std::vector<const char *> getRequiredExtensions() const;
    VkValidationFeaturesEXT &getValidationFeatures();

    // Machine-readable validation counts for the test harness (DESIGN.md 33 /
    // test framework P3).  The debug callback increments these atomically as
    // messages arrive; the counters are process-wide because one instance owns
    // one debug messenger at a time.
    static void resetValidationCounts();
    static uint32_t validationErrorCount();
    static uint32_t validationWarningCount();

private:
    bool checkValidationFeatureSupport(const char *layerName) const;

private:
    std::shared_ptr<VkDebugUtilsMessengerEXT> m_debugMessenger;
    VkValidationFeaturesEXT m_validationFeatures{};
    VkDebugUtilsMessengerCreateInfoEXT m_debugCreateInfo{};
};
