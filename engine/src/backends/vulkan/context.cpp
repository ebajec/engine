#include "ev2/core.h"

#include "def_vulkan.h"
#include "context.h"
#include "pipeline.h"

#include "utils/asset_table.h"
#include "utils/pool.h"
#include "utils/platform.h"
#include "ev2/utils/ansi_colors.h"

#include "upload_pool2.h"

#include <cstdarg>
#include <csignal>
#include <format>
#include <algorithm>
#include <sstream>
#include <set>
#include <optional>

//------------------------------------------------------------------------------

namespace ev2 {

VkInstance g_vk_instance = VK_NULL_HANDLE;
VkDebugUtilsMessengerEXT g_vk_messenger = VK_NULL_HANDLE;
bool g_enable_reloading = true;

struct VulkanGlobals g_vk;
//------------------------------------------------------------------------------

struct QueueFamilyIndices {
    std::optional<uint32_t> graphicsFamily;
    std::optional<uint32_t> computeFamily;
    std::optional<uint32_t> transferFamily;
    std::optional<uint32_t> presentFamily;

    bool isComplete() {
        return 
			graphicsFamily.has_value() && presentFamily.has_value();
    }
};

struct SwapChainSupportDetails {
    VkSurfaceCapabilitiesKHR capabilities;
    std::vector<VkSurfaceFormatKHR> formats;
    std::vector<VkPresentModeKHR> presentModes;
};

const char * g_register_string(const char *s)
{
	static std::unordered_set<std::string> g_strings;

	std::string key(s);

	auto [it, inserted] = g_strings.emplace(key);
	return it->c_str();
}

static VkResult CreateDebugUtilsMessengerEXT(
    VkInstance instance,
    const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDebugUtilsMessengerEXT* pDebugMessenger)
{
    auto func = (PFN_vkCreateDebugUtilsMessengerEXT)
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
    if (func != nullptr) {
        return func(instance, pCreateInfo, pAllocator, pDebugMessenger);
    } else {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wswitch-enum"
#pragma clang diagnostic ignored "-Wunused-function"

static void DestroyDebugUtilsMessengerEXT(
    VkInstance instance,
    VkDebugUtilsMessengerEXT debugMessenger,
    const VkAllocationCallbacks* pAllocator)
{
    auto func = (PFN_vkDestroyDebugUtilsMessengerEXT)
        vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
    if (func != nullptr) {
        func(instance, debugMessenger, pAllocator);
    }
}

//------------------------------------------------------------------------------

static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
    VkDebugUtilsMessageTypeFlagsEXT messageType,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* pUserData)
{
	switch (messageSeverity) {
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT:
		break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT:
    	log_info(ANSI_PINK(validation layer:) " %s", pCallbackData->pMessage);
		break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT:
    	log_warn(ANSI_PINK(validation layer:) " %s", pCallbackData->pMessage);
		break;
    case VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT:
    	log_error_nofileinfo(ANSI_PINK(validation layer:) " %s", pCallbackData->pMessage);
		break;
	default:
		break;
	}
    return VK_FALSE;
}

#pragma clang diagnostic push

//------------------------------------------------------------------------------
// Vulkan initialization helpers

static bool checkValidationLayerSupport(const ev2::VulkanInitOptions &opts)
{
    uint32_t layerCount;
    vkEnumerateInstanceLayerProperties(&layerCount,nullptr);

    std::vector<VkLayerProperties> availableLayers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount,availableLayers.data());

    for (size_t i = 0; i < opts.validationLayerCount; ++i) {
		const char *layerName = opts.validationLayers[i];
        bool layerFound = false;

        for (const auto& layerProperites : availableLayers) {
            if (!strcmp(layerName,layerProperites.layerName)) {
                layerFound = true;
                break;
            }
        }

        if (!layerFound) 
            return false;
    }

    return true;
}   

static std::vector<const char*> getRequiredExtensions(
	const ev2::VulkanInitOptions &opts)
{
    std::vector<const char*> extensions; 
	extensions.reserve(1 + opts.instanceExtensionCount);

	for (size_t i = 0; i < opts.instanceExtensionCount; ++i) {
		extensions.push_back(opts.instanceExtensions[i]);
	}

    if (opts.enableValidationLayers) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    #ifdef __APPLE__
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    extensions.push_back("VK_KHR_portability_enumeration");
    extensions.push_back("VK_KHR_get_physical_device_properties2");
    // VK_MVK_macos_surface
    #endif

    return extensions;
}

static void populateDebugMessengerCreateInfo(
	VkDebugUtilsMessengerCreateInfoEXT& createInfo)
{
} 

struct QueueFamilyScorer
{
	struct ScoredIndex {
		int score;
		std::optional<uint32_t> queue_family_index;

		void update(int new_score, uint32_t new_queue) {
			if (new_score > score) {
				queue_family_index = new_queue;
				score = new_score;
			}
		}
	};

	ScoredIndex graphics_family;
	ScoredIndex compute_family;
	ScoredIndex transfer_family;
	ScoredIndex present_family;
};

static int score_for_graphics(VkPhysicalDevice device, const VkQueueFamilyProperties &queue_family)
{
	if (!(queue_family.queueFlags & VK_QUEUE_GRAPHICS_BIT))
		return -1;
	return 1;
}

static int score_for_transfer(VkPhysicalDevice device, const VkQueueFamilyProperties &queue_family)
{
	if (!(queue_family.queueFlags & VK_QUEUE_TRANSFER_BIT))
		return -1;
	return 1;
}

static int score_for_compute(VkPhysicalDevice device, const VkQueueFamilyProperties &queue_family)
{
	if (!(queue_family.queueFlags & VK_QUEUE_COMPUTE_BIT))
		return -1;
	return 1;
}

static int score_for_present(VkPhysicalDevice device, 
							 const VkQueueFamilyProperties &queue_family)
{
	return 1;
}

static QueueFamilyIndices findQueueFamilies(VkPhysicalDevice device, 
											VkSurfaceKHR surface) 
{
    uint32_t queue_family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queue_family_count, nullptr);

    std::vector<VkQueueFamilyProperties> queue_families(queue_family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(device,
											 &queue_family_count, queue_families.data());

	QueueFamilyScorer scorer {};

    for (uint32_t i = 0; i < queue_family_count; ++i) {
		const VkQueueFamilyProperties &queue_family = queue_families[i];

		VkBool32 present_support = false;
		vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &present_support);

		int graphics_score = score_for_graphics(device, queue_family);
		scorer.graphics_family.update(graphics_score, i);

		int compute_score = score_for_compute(device, queue_family);
		scorer.compute_family.update(compute_score, i);

		int transfer_score = score_for_transfer(device, queue_family);
		scorer.transfer_family.update(transfer_score, i);

		if (present_support) {
			int present_score = score_for_present(device, queue_family);
			scorer.present_family.update(present_score, i);
		}
    }

    QueueFamilyIndices indices = {
		.graphicsFamily = scorer.graphics_family.queue_family_index,
		.computeFamily = scorer.compute_family.queue_family_index,
		.transferFamily = scorer.transfer_family.queue_family_index,
		.presentFamily = scorer.present_family.queue_family_index,
	};
    
    return indices;
}

static SwapChainSupportDetails querySwapChainSupport(
	VkPhysicalDevice device, VkSurfaceKHR surface) 
{
    SwapChainSupportDetails details;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device, surface, &details.capabilities);

    // surface formats
    uint32_t formatCount;
    vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, nullptr);

    if (formatCount != 0) {
        details.formats.resize(formatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, 
											 &formatCount, details.formats.data());
    }

    // present modes
    uint32_t presentModeCount;
    vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, 
											  &presentModeCount, nullptr);

    if (presentModeCount != 0) {
        details.presentModes.resize(presentModeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, 
												  &presentModeCount, 
												  details.presentModes.data());
    }

    return details;
}

static std::vector<std::string> getEnabledDeviceExtensions(VkPhysicalDevice device, const VulkanOptions &opts)
{
    uint32_t extensionCount;
    vkEnumerateDeviceExtensionProperties(device,nullptr,&extensionCount,nullptr);
    std::vector<VkExtensionProperties> availableExtensions(extensionCount);

    vkEnumerateDeviceExtensionProperties(device,nullptr, 
										 &extensionCount, availableExtensions.data());

    std::set<std::string> optionalExtensions(
		opts.optionalExtensions.begin(), opts.optionalExtensions.end());

	std::vector<std::string> enabled_extensions;
	for (const std::string &s : opts.requiredExtensions)
		enabled_extensions.push_back(s);

    for (const auto& extension : availableExtensions) {
		if (optionalExtensions.erase(extension.extensionName) > 0) {
			enabled_extensions.push_back(extension.extensionName);
		}
	}

	if (!optionalExtensions.empty()) {
		std::stringstream msg;
		msg << "The following optional device extensions are not supported:\n";

		for (const std::string &s : optionalExtensions) {
			msg << "\t" << s << "\n";
		}

		std::string msg_str = msg.str();
		log_info("%s", msg_str.c_str());
	}

	return enabled_extensions;
}

static bool checkRequiredDeviceExtensionSupport(VkPhysicalDevice device, 
								 const VulkanOptions &opts) 
{
    uint32_t extensionCount;
    vkEnumerateDeviceExtensionProperties(device,nullptr,&extensionCount,nullptr);
    std::vector<VkExtensionProperties> availableExtensions(extensionCount);

    vkEnumerateDeviceExtensionProperties(device,nullptr, 
										 &extensionCount, availableExtensions.data());
    std::set<std::string> requiredExtensions(
		opts.requiredExtensions.begin(), opts.requiredExtensions.end());

    for (const auto& extension : availableExtensions) {
        requiredExtensions.erase(extension.extensionName);
    }

    return requiredExtensions.empty();
}

static bool isDeviceSuitable(VkSurfaceKHR surface, VkPhysicalDevice device, 
							 const VulkanOptions &opts)
{
    QueueFamilyIndices indices = findQueueFamilies(device, surface);
    bool extensionsSupported = checkRequiredDeviceExtensionSupport(device, opts);

    bool swapChainAdequate = false;
    if (extensionsSupported) {
        SwapChainSupportDetails swapChainSupport = 
			querySwapChainSupport(device, surface);
        swapChainAdequate = 
			!swapChainSupport.formats.empty() && 
			!swapChainSupport.presentModes.empty();
    }

    return indices.isComplete() && extensionsSupported && swapChainAdequate;
}

static VkSurfaceFormatKHR chooseSwapSurfaceFormat(
	const std::vector<VkSurfaceFormatKHR>& availableFormats)
{
    for (const auto& availableFormat : availableFormats) {
        if (availableFormat.format == VK_FORMAT_B8G8R8A8_SRGB && 
			availableFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return availableFormat;
        }
    }
    return availableFormats[0];
}

static VkPresentModeKHR chooseSwapPresentMode(
	const std::vector<VkPresentModeKHR>& availablePresentModes)
{
    for (const auto& availablePresentMode : availablePresentModes) {
        if (availablePresentMode == VK_PRESENT_MODE_MAILBOX_KHR) {
            return availablePresentMode;
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}


static VkExtent2D chooseSwapExtent(uint32_t w, uint32_t h, 
							const VkSurfaceCapabilitiesKHR& capabilities)
{
    if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        return capabilities.currentExtent;
    } else {
        VkExtent2D actualExtent = {w, h};

        actualExtent.width = std::clamp(actualExtent.width, 
										capabilities.minImageExtent.width, 
										capabilities.maxImageExtent.width);
        actualExtent.height = std::clamp(actualExtent.height, 
										 capabilities.minImageExtent.height, 
										 capabilities.maxImageExtent.height);

        return actualExtent;
    }
}

static void create_queue_family(
	ev2::GfxContext * ctx,
	uint32_t index,
	const VkQueueFamilyProperties &props)
{
	QueueFamily *family = &ctx->queue_families[index];

	if (family->queues)
		return;

	family->queue_count = props.queueCount;
	family->queues.reset(new QueueSubmitter[props.queueCount]{});
	family->index = index;

	for (uint32_t i = 0; i < props.queueCount; ++i) {
    	vkGetDeviceQueue(ctx->device, index, i, &family->queues[i].queue);
	}
}


static void destroy_swap_chain_targets(ev2::GfxContext *ctx)
{
	if (ctx->depth_buffer.is_valid())
		destroy_image(ctx, ctx->depth_buffer);

	for (ev2::RenderTarget *target : ctx->swap_chain.targets)
		if (target)
			ev2::destroy_render_target_internal(ctx, target);

	ctx->swap_chain.targets.clear();
}

static ev2::Result create_swap_chain_targets(ev2::GfxContext *ctx)
{

	const SwapChain &swap_chain = ctx->swap_chain;

	uint32_t image_count = (uint32_t)swap_chain.image_views.size();
	const uint32_t w = swap_chain.extent.width;
	const uint32_t h = swap_chain.extent.height;

	ev2::Result result = ev2::SUCCESS;

	VkResult vk_result = create_depth_stencil_image(
		ctx, w,h, &ctx->depth_buffer, &ctx->depth_buffer_view);
	if (vk_result != VK_SUCCESS)
		return set_error(ev2::EBAD_SWAPCHAIN, "Failed to create depth buffer");

	ctx->swap_chain.targets.resize(image_count, nullptr);

	for (uint32_t i = 0; i < image_count; ++i) {
		ev2::RenderTarget *target = ev2::create_render_target_internal(ctx,
			w, h, 
			swap_chain.image_views[i],
			ctx->depth_buffer_view 
	  	);

		// This should never fail, just assigning stuff
		if (!target) {
			result = set_error(ev2::EBAD_SWAPCHAIN, "Failed to create swapchain render targets");
			break;
		}

		ctx->swap_chain.targets[i] = target;
	}

	if (result != ev2::SUCCESS)
		destroy_swap_chain_targets(ctx);

	return result;
}

//------------------------------------------------------------------------------
// Vulkan initialization

static ev2::Result create_physical_device(ev2::GfxContext *ctx, 
										const VulkanOptions &opts)
{
	uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(g_vk_instance, &deviceCount, nullptr);

    if (!deviceCount) {
        log_error("failed to find GPUs with vulkan support");
		return ev2::EINIT_FAILED;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(g_vk_instance, &deviceCount, devices.data());

    for (uint32_t i = 0; i < devices.size(); ++i) {
		VkPhysicalDevice device = devices[i];
        if (isDeviceSuitable(ctx->surface, device, opts)) {
            ctx->physicalDevice = device;
			ctx->physical_device_index = i;
            break;
        }
    }

    if (ctx->physicalDevice == VK_NULL_HANDLE) {
        log_error("failed to find a suitable GPU!");
		return ev2::EINIT_FAILED;
    }

	VkPhysicalDeviceProperties properties;
	vkGetPhysicalDeviceProperties(ctx->physicalDevice, &properties);

	ctx->caps.limits = properties.limits;

	std::stringstream msg;

	msg << "Physical device: \n"
		<< "\t'" << properties.deviceName << "'" << "\n"
		<< "\tAPI Version: " << properties.apiVersion << "\n"
		<< "\tDriver Version: " << properties.driverVersion
	;

	log_info("%s", msg.str().c_str());

	return ev2::SUCCESS;
}

// Every device feature as (struct member, feature, required).
// Unsupported optional features are disabled with a warning; unsupported
// required features fail device creation.
#define EV2_DEVICE_FEATURES(X) \
	X(features2.features, shaderInt64,                               false) \
	X(features12, shaderInt8,                                        false) \
	X(features12, descriptorBindingSampledImageUpdateAfterBind,      true)  \
	X(features12, descriptorBindingUpdateUnusedWhilePending,         true)  \
	X(features12, descriptorBindingPartiallyBound,                   true)  \
	X(features12, descriptorBindingVariableDescriptorCount,          true)  \
	X(features12, runtimeDescriptorArray,                            true)  \
	X(features12, timelineSemaphore,                                 true)  \
	X(features12, bufferDeviceAddress,                               true)  \
	X(features12, bufferDeviceAddressCaptureReplay,                  false) \
	X(features12, shaderSampledImageArrayNonUniformIndexing,         false) \
	X(features13, shaderDemoteToHelperInvocation,                    false) \
	X(features13, synchronization2,                                  true) \
	X(features13, dynamicRendering,                                  true) \
	X(atomicFloat, shaderSharedFloat32AtomicAdd,                     false) \
	X(atomicFloat2, shaderSharedFloat32AtomicMinMax,                 false) \
	X(shaderDrawParameters, shaderDrawParameters,                    true) \
	X(unusedAttachments, dynamicRenderingUnusedAttachments,          false)

struct DeviceFeatureChain
{
	VkPhysicalDeviceFeatures2 features2;
	VkPhysicalDeviceVulkan12Features features12;
	VkPhysicalDeviceVulkan13Features features13;
	VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomicFloat;
	VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT atomicFloat2;
	VkPhysicalDeviceShaderDrawParametersFeatures shaderDrawParameters;
	VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT unusedAttachments;

	// Self-referential; initialize in place.
	DeviceFeatureChain()
	{
		features2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
			.pNext = &features12,
		};
		features12 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
			.pNext = &features13,
		};
		features13 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
			.pNext = &atomicFloat,
		};
		atomicFloat = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
			.pNext = &atomicFloat2,
		};
		atomicFloat2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT,
			.pNext = &shaderDrawParameters
		};
		shaderDrawParameters = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
			.pNext = &unusedAttachments
		};
		unusedAttachments = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT
		};
	}
	DeviceFeatureChain(const DeviceFeatureChain&) = delete;
	DeviceFeatureChain& operator=(const DeviceFeatureChain&) = delete;
};

// Fills `enabled` with every requested feature the device supports.
static ev2::Result select_device_features(VkPhysicalDevice device,
										  DeviceFeatureChain &enabled)
{
	DeviceFeatureChain supported;
	vkGetPhysicalDeviceFeatures2(device, &supported.features2);

	ev2::Result result = ev2::SUCCESS;

#define EV2_SELECT_FEATURE(s, name, required)                                  \
	if (supported.s.name) {                                                    \
		enabled.s.name = VK_TRUE;                                              \
	} else if (required) {                                                     \
		log_error("Required device feature '" #name "' is not supported");     \
		result = ev2::EINIT_FAILED;                                            \
	} else {                                                                   \
		log_warn("Device feature '" #name "' was requested but is not "        \
				 "supported, disabling");                                      \
	}

	EV2_DEVICE_FEATURES(EV2_SELECT_FEATURE)
#undef EV2_SELECT_FEATURE

	return result;
}

static ev2::Result create_logical_device(ev2::GfxContext *ctx,
									   const VulkanOptions &opts)
{
	QueueFamilyIndices indices = findQueueFamilies(ctx->physicalDevice, 
												ctx->surface);

    std::set<uint32_t> uniqueQueueFamilies = {
		indices.graphicsFamily.value(), 
		indices.presentFamily.value()
	};

	if (indices.computeFamily.has_value())
		uniqueQueueFamilies.insert(*indices.computeFamily);
	if (indices.transferFamily.has_value())
		uniqueQueueFamilies.insert(*indices.transferFamily);

	uint32_t family_count;
	std::vector<VkQueueFamilyProperties> queue_props;

	vkGetPhysicalDeviceQueueFamilyProperties(ctx->physicalDevice, 
										  &family_count, nullptr);
	queue_props.resize(family_count);
	vkGetPhysicalDeviceQueueFamilyProperties(ctx->physicalDevice, 
										  &family_count, queue_props.data());

    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;

	uint32_t max_queue_count = 0;
	for (const VkQueueFamilyProperties &props : queue_props)
		max_queue_count = std::max(max_queue_count, props.queueCount);
	std::vector<float> queue_priorities(max_queue_count, 1.0f);

    for (uint32_t queueFamily : uniqueQueueFamilies) {
        VkDeviceQueueCreateInfo queueCreateInfo = {
			.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.queueFamilyIndex = queueFamily,
			.queueCount = queue_props[queueFamily].queueCount,
			.pQueuePriorities = queue_priorities.data(),
		};

        queueCreateInfos.push_back(queueCreateInfo);
    }
    
    // device features
	DeviceFeatureChain features;
	if (select_device_features(ctx->physicalDevice, features) != ev2::SUCCESS)
		return set_error(EINIT_FAILED, "Required device features are unsupported");

	// extensions
	std::vector<std::string> enabled_extensions = getEnabledDeviceExtensions(ctx->physicalDevice, opts);
	{
		std::vector<const char *> tmp_enabled_extensions;
		for (const std::string &s : enabled_extensions)
			tmp_enabled_extensions.push_back(s.c_str());

		// Features are passed through VkPhysicalDeviceFeatures2, so
		// pEnabledFeatures must stay null.
		VkDeviceCreateInfo createInfo = {
			.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
			.pNext = &features.features2,
			.queueCreateInfoCount = (uint32_t)queueCreateInfos.size(),
			.pQueueCreateInfos = queueCreateInfos.data(),
			.enabledExtensionCount = (uint32_t)tmp_enabled_extensions.size(),
			.ppEnabledExtensionNames = tmp_enabled_extensions.data(),
		};

		VkResult result = vkCreateDevice(ctx->physicalDevice, 
									  &createInfo, nullptr, &ctx->device); 
		if (result != VK_SUCCESS) {
			return check_vk_result(result, "vkCreateDevice failed!");
		}
	}

    vkGetDeviceQueue(ctx->device, indices.presentFamily.value(), 0,
					 &ctx->present_queue);

	ctx->queue_families.resize(family_count);

	//-----------------------------------------------------------------------------
	// Always initialize the graphics queue family
	
	uint32_t graphics_index = *indices.graphicsFamily;
	create_queue_family(ctx, *indices.graphicsFamily, 
					   queue_props[*indices.graphicsFamily]);
	ctx->graphics_family = &ctx->queue_families[graphics_index];
	ctx->graphics_queue = &ctx->graphics_family->queues[0];

	//-----------------------------------------------------------------------------
	// Initialize dedicated compute and/or transfer if available
	
	if (indices.transferFamily.has_value()) {
		uint32_t transfer_index = *indices.transferFamily;
		create_queue_family(ctx, *indices.transferFamily, 
						   queue_props[*indices.transferFamily]);
		ctx->transfer_family = &ctx->queue_families[transfer_index];
	} else {
		ctx->transfer_family = ctx->graphics_family;
	}

	if (indices.computeFamily.has_value()) {
		uint32_t compute_index = *indices.computeFamily;
		create_queue_family(ctx, *indices.computeFamily, 
						   queue_props[*indices.computeFamily]);
		ctx->compute_family = &ctx->queue_families[compute_index];
	} else {
		ctx->compute_family = ctx->graphics_family;
	}

	return ev2::SUCCESS;
}

static VkResult create_swap_chain_views(ev2::GfxContext *ctx)
{
	ctx->swap_chain.image_views.resize(ctx->swap_chain.images.size());

    for (size_t i = 0; i < ctx->swap_chain.images.size(); ++i) {
        VkImageViewCreateInfo createInfo = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
			.image = ctx->swap_chain.images[i],
			.viewType = VK_IMAGE_VIEW_TYPE_2D,
			.format = ctx->swap_chain.image_format,
			.components = {
				.r = VK_COMPONENT_SWIZZLE_IDENTITY,
				.g = VK_COMPONENT_SWIZZLE_IDENTITY,
				.b = VK_COMPONENT_SWIZZLE_IDENTITY,
				.a = VK_COMPONENT_SWIZZLE_IDENTITY,
			},
			.subresourceRange = {
				.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1,
			}
		};

		VkResult res = vkCreateImageView(ctx->device, 
								   &createInfo, nullptr, 
								   &ctx->swap_chain.image_views[i]);
        if (res != VK_SUCCESS) {
            log_error("failed to create swap chain image views!");
			return res;
        }
    }

	return VK_SUCCESS;
}

static ev2::Result create_swap_chain(ev2::GfxContext *ctx, uint32_t w, uint32_t h)
{
	SwapChainSupportDetails swapChainSupport = querySwapChainSupport(
		ctx->physicalDevice, ctx->surface);

    VkSurfaceFormatKHR surfaceFormat = chooseSwapSurfaceFormat(swapChainSupport.formats);
    VkPresentModeKHR presentMode = chooseSwapPresentMode(swapChainSupport.presentModes);
    VkExtent2D extent = chooseSwapExtent(w, h, swapChainSupport.capabilities);

    uint32_t imageCount = swapChainSupport.capabilities.minImageCount;
    uint32_t maxImageCount = swapChainSupport.capabilities.maxImageCount;

    if (maxImageCount) 
		imageCount = (imageCount + 1) > maxImageCount ? maxImageCount : (imageCount + 1);

    VkSwapchainCreateInfoKHR createInfo = {
		.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
		.surface = ctx->surface,
		.minImageCount = imageCount,
		.imageFormat = surfaceFormat.format,
		.imageColorSpace = surfaceFormat.colorSpace,
		.imageExtent = extent,
		.imageArrayLayers = 1,
		.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
	};

    QueueFamilyIndices indices = findQueueFamilies(ctx->physicalDevice, 
												   ctx->surface);
    uint32_t queueFamilyIndices[] = {
		indices.graphicsFamily.value(), 
		indices.presentFamily.value()
	};

    if (indices.graphicsFamily != indices.presentFamily) {
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = 2;
        createInfo.pQueueFamilyIndices = queueFamilyIndices;
		log_info("Separate graphics (%d) and present (%d) queue families detected",
		   indices.graphicsFamily.value(), indices.presentFamily.value());
    } else {
        createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        createInfo.queueFamilyIndexCount = 0; // Optional
        createInfo.pQueueFamilyIndices = nullptr; // Optional
    }

    createInfo.preTransform = swapChainSupport.capabilities.currentTransform;
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = ctx->swap_chain.swapchain;

	VkResult result = VK_SUCCESS;

	result = vkCreateSwapchainKHR(ctx->device, &createInfo, nullptr, 
							   &ctx->swap_chain.swapchain); 

    if (result) {
        return set_error(ev2::ERESIZE_FAILED, "vkCreateSwapchainKHR failed!");
    }

    result = vkGetSwapchainImagesKHR(ctx->device, 
									 ctx->swap_chain.swapchain, &imageCount, nullptr);
    if (result)
		return set_error(ev2::ERESIZE_FAILED, "vkGetSwapchainImagesKHR failed!");

    ctx->swap_chain.images.resize(imageCount);
    
	result = vkGetSwapchainImagesKHR(ctx->device, ctx->swap_chain.swapchain, &imageCount, 
							ctx->swap_chain.images.data());
	if (result)
		return set_error(ev2::ERESIZE_FAILED, "vkGetSwapchainImagesKHR failed!");

	ctx->swap_chain.semaphores.resize(imageCount);

	for (uint32_t i = 0; i < imageCount; ++i) {
		VkSemaphoreCreateInfo create_info {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		};	
		result = vkCreateSemaphore(
			ctx->device, &create_info, nullptr, &ctx->swap_chain.semaphores[i]);

		if (result)
			return set_error(ev2::ERESIZE_FAILED, "Failed to create swapchain image semaphores");
	}

    ctx->swap_chain.image_format = surfaceFormat.format;
    ctx->swap_chain.extent = extent;

	result = create_swap_chain_views(ctx);

	if (result)
		return set_error(ev2::ERESIZE_FAILED, "Failed to create swap chain image views");
	
	ctx->swap_chain.image_ids.resize(imageCount);
	for (uint32_t i = 0; i < imageCount; ++i) {
		ctx->swap_chain.image_ids[i] = ctx->emplace_image(Image{
			.image = ctx->swap_chain.images[i],
			.allocation = VK_NULL_HANDLE,
			.aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT,
			.format = ctx->swap_chain.image_format,
			.w = extent.width, 
			.h = extent.height,
			.d = 1,
			.levels = 1,
		});
	}

	return ev2::SUCCESS;
}

static void destroy_swap_chain(GfxContext *ctx, SwapChain &swap_chain)
{
	destroy_swap_chain_targets(ctx);

    for (size_t i = 0; i < swap_chain.image_views.size(); i++) {
		ctx->image_pool->deallocate(to_pool_id(swap_chain.image_ids[i]));
	}

    for (size_t i = 0; i < swap_chain.image_views.size(); i++) {
        vkDestroyImageView(ctx->device, swap_chain.image_views[i], nullptr);
    }

	if (swap_chain.swapchain) {
    	vkDestroySwapchainKHR(ctx->device, swap_chain.swapchain, nullptr);
		swap_chain.swapchain = VK_NULL_HANDLE;
	}

	for (size_t i = 0; i < swap_chain.semaphores.size(); ++i) {
		vkDestroySemaphore(ctx->device, swap_chain.semaphores[i], nullptr);
	}

	swap_chain.images.clear();
	swap_chain.image_views.clear();
	swap_chain.image_ids.clear();
}

static ev2::Result create_allocator(ev2::GfxContext *ctx)
{
	VmaAllocatorCreateInfo create_info = {
		.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT,
		.physicalDevice = ctx->physicalDevice,
		.device = ctx->device,
		.preferredLargeHeapBlockSize = 0,
		.pAllocationCallbacks = nullptr,
		.pDeviceMemoryCallbacks = nullptr,
		.pHeapSizeLimit = 0,
		.pVulkanFunctions = 0,
		.instance = g_vk_instance,
		.vulkanApiVersion = VK_API_VERSION,
		.pTypeExternalMemoryHandleTypes = nullptr, 
	};

	VkResult res = vmaCreateAllocator(&create_info, &ctx->allocator);

	if (res != VK_SUCCESS) {
		log_error("Failed to create Vulkan memory allocator");
		return ev2::EINIT_FAILED;
	}
	return ev2::SUCCESS;
}

static ev2::Result create_static_descriptor_pool(ev2::GfxContext *ctx, VkDescriptorPool *pool)
{
	VkDescriptorPoolSize pool_sizes[] = {
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = 64,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
			.descriptorCount = 64,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = 128,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 64,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 64,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_SAMPLER,
			.descriptorCount = 32,
		},
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
			.descriptorCount = 16,
		},
	};

	VkDescriptorPoolCreateInfo create_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.flags = 
			VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
		.maxSets = 64,
		.poolSizeCount = sizeof(pool_sizes)/sizeof(pool_sizes[0]),
		.pPoolSizes = pool_sizes,
	};
	VkResult result = vkCreateDescriptorPool(ctx->device, &create_info, 
						nullptr, pool);

	if (result != VK_SUCCESS)
		return ev2::EINIT_FAILED;
	return ev2::SUCCESS;
}

static ev2::Result create_bindless_descriptors(ev2::GfxContext *ctx)
{
	const uint32_t descriptor_count = EV2_MAX_BINDLESS_DESCRIPTORS; 

	VkDescriptorPoolSize pool_sizes[] = {
		VkDescriptorPoolSize{
			.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = descriptor_count,
		},
	};

	VkDescriptorPoolCreateInfo create_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.flags = 
			VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
		.maxSets = 1,
		.poolSizeCount = sizeof(pool_sizes)/sizeof(pool_sizes[0]),
		.pPoolSizes = pool_sizes,
	};

	ev2::Result result = SUCCESS;

	VkResult vk_result = vkCreateDescriptorPool(ctx->device, &create_info, 
						nullptr, &ctx->bindless_descriptor_pool);

	result = check_vk_result(vk_result, "Failed to create bindless descriptor pool");
	if (result)
		return result;

	VkDescriptorSetVariableDescriptorCountAllocateInfo var_alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO,
		.descriptorSetCount = 1,
		.pDescriptorCounts = &descriptor_count
	};

	VkDescriptorSetAllocateInfo alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.pNext = &var_alloc_info,
		.descriptorPool = ctx->bindless_descriptor_pool,
		.descriptorSetCount = 1,
		.pSetLayouts = &ctx->base_descriptor_set_layouts[EV2_BASE_SET_BINDLESS],
	};

	vk_result = vkAllocateDescriptorSets(ctx->device, &alloc_info, &ctx->bindless_set);

	result = check_vk_result(vk_result, "Failed to create bindless descriptor set");

	if (result)
		return result;

	return ev2::SUCCESS;

}

static ev2::Result create_frame_descriptor_sets(ev2::GfxContext *ctx, FrameContext *frame)
{

	VkDescriptorSetLayout layouts[2] = {
		ctx->get_base_descriptor_set_layout(EV2_BASE_SET_PER_FRAME), 
		ctx->get_base_descriptor_set_layout(EV2_BASE_SET_PER_PASS) 
	};

	VkDescriptorSetAllocateInfo alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = ctx->static_descriptor_pool,
		.descriptorSetCount = sizeof(layouts)/sizeof(layouts[0]),
		.pSetLayouts = layouts 
	};

	VkResult vk_result = 
		vkAllocateDescriptorSets(ctx->device, &alloc_info, &frame->frame_set);

	if (vk_result != VK_SUCCESS)
		return ev2::EINIT_FAILED;

	ev2::Buffer *ubo = ctx->get_buffer(frame->ubo);

	VkDescriptorBufferInfo ubo_info = {
		.buffer = ubo->buffer,
		.offset = 0,
		.range = ubo->size
	};

	VkWriteDescriptorSet writes[] = {
		VkWriteDescriptorSet{
			.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet = frame->frame_set,
			.dstBinding = EV2_FRAME_INFO_BINDING,
			.dstArrayElement = 0,
			.descriptorCount = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.pBufferInfo = &ubo_info,
		}
	};

	vkUpdateDescriptorSets(
		ctx->device, 
		sizeof(writes)/sizeof(writes[0]), writes, 
		0, nullptr
	);

	return ev2::SUCCESS;
}

static ev2::Result create_frame_context(ev2::GfxContext *ctx,
									   FrameContext *frame)
{
	VkResult vk_result = VK_SUCCESS;

	frame->ctx = ctx;
	frame->ubo = ev2::create_buffer(ctx, sizeof(GPUFramedata), 
									ev2::BUFFER_USAGE_UNIFORM_BUFFER_BIT | 
									ev2::BUFFER_USAGE_TRANSFER_DST_BIT);

	uint32_t pool_count = 1;
	frame->commands.resize(pool_count);

	for (uint32_t i = 0; i < pool_count; ++i) {
		vk_result = frame->commands[i].init(
			ctx->device, 
			ctx->graphics_family->index);

		if (vk_result != VK_SUCCESS) {
			return set_error(ev2::EINIT_FAILED, "Failed to create frame command pools");
		}
	}

	uint64_t ubo_offset_alignment = 
		ctx->caps.limits.minUniformBufferOffsetAlignment;

	frame->gpu_pass_info = GPUPool<ev2::PassInfoGPU>(
		(size_t)ubo_offset_alignment,
		ev2::BUFFER_USAGE_TRANSFER_DST_BIT |
		ev2::BUFFER_USAGE_UNIFORM_BUFFER_BIT
	);


	ev2::Result result = create_static_descriptor_pool(ctx, &frame->descriptor_pool);

	if (result != ev2::SUCCESS)
		return result;

	{
		VkSemaphoreCreateInfo create_info = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		};
		vk_result = vkCreateSemaphore(
			ctx->device, 
			&create_info, 
			nullptr, 
			&frame->image_available_sempahore
		);

		if (vk_result != VK_SUCCESS)
			return ev2::EINIT_FAILED;
	}

	result = create_frame_descriptor_sets(ctx, frame);

	if (result != ev2::SUCCESS)
		return ev2::EINIT_FAILED;

	return ev2::SUCCESS;
}

static ev2::Result create_device_resources(ev2::GfxContext *ctx)
{
	ev2::Result result = ev2::SUCCESS;

	//-----------------------------------------------------------------------------
	// important things
	
	assert(ctx->swap_chain.images.size());
	
	ctx->max_frames_in_flight = 
		std::min(
			std::max((uint32_t)ctx->swap_chain.images.size(),2U),
			(uint32_t)EV2_MAX_FRAMES_IN_FLIGHT
		);
	ctx->caps.max_workers = std::max(
		std::min(std::thread::hardware_concurrency() - 1, 2U), 
		1U
	);

	ctx->worker_pool.reset(new ThreadPool(ctx->caps.max_workers, "gfx_worker"));

	struct timespec ts_now = platform::monotonic_clock_time();

	ctx->last_frame_ts = ts_now;
	ctx->start_time_ns = (uint64_t)(ts_now.tv_sec) * 1000000000 + (uint64_t)(ts_now.tv_nsec); 

	ctx->last_frame_ts = platform::monotonic_clock_time();

	result = create_static_descriptor_pool(ctx, &ctx->static_descriptor_pool);

	if (result)
		return result;

	VkResult vk_result = VK_SUCCESS; 
	{
		VkSemaphoreTypeCreateInfo timeline_info = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
			.pNext = NULL,
			.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
			.initialValue = 0,
		};

		VkSemaphoreCreateInfo create_info = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
			.pNext = &timeline_info
		};

		vk_result = vkCreateSemaphore(
			ctx->device, &create_info, nullptr, &ctx->frame_semaphore);

		result = check_vk_result(vk_result, "vkCreateSemaphore");

		if (result)
			return result;
	}

	ctx->base_descriptor_set_layouts[EV2_BASE_SET_PER_FRAME] = 
		ev2::generate_per_frame_descriptor_set_layout(ctx);
	ctx->base_descriptor_set_layouts[EV2_BASE_SET_PER_PASS] = 
		ev2::generate_per_pass_descriptor_set_layout(ctx);
	ctx->base_descriptor_set_layouts[EV2_BASE_SET_BINDLESS] = 
		ev2::generate_bindless_descriptor_set_layout(ctx);

	for (uint32_t i = 0; i < EV2_BASE_SET_COUNT; ++i) {
		if (ctx->base_descriptor_set_layouts[i] == VK_NULL_HANDLE)
			return ev2::EINIT_FAILED;
	}
	result = create_bindless_descriptors(ctx);

	if (result)
		return result;

	VkPushConstantRange base_push_constant_range = {
		.stageFlags = 
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
		.offset = 0,
		.size = ctx->caps.limits.maxPushConstantsSize
	};

	for (uint32_t i = 0; i < EV2_BASE_SET_COUNT; ++i) {
		VkPipelineLayoutCreateInfo create_info = {
			.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
			.flags = 0,
			.setLayoutCount = 1 + i, 
			.pSetLayouts = ctx->base_descriptor_set_layouts,
			.pushConstantRangeCount = 1,
			.pPushConstantRanges = &base_push_constant_range,
		};

		vk_result = vkCreatePipelineLayout(
			ctx->device, 
			&create_info, 
			nullptr, 
			&ctx->base_pipeline_layouts[i]);

		result = check_vk_result(vk_result, "vkCreatePipelineLayout");
		
		if (result) {
			return result;
		}
	}

	// Per-frame updated uniforms
	uint64_t offset_alignment = 
		ctx->caps.limits.minStorageBufferOffsetAlignment;

	ctx->transforms_gpu = GPUPool<glm::mat4>(
		(size_t)offset_alignment,
		ev2::BUFFER_USAGE_TRANSFER_DST_BIT | 
		ev2::BUFFER_USAGE_STORAGE_BUFFER_BIT
	);
	ctx->mesh_info = GPUPool<MeshInfoGPU>(
		(size_t)offset_alignment,
		ev2::BUFFER_USAGE_TRANSFER_DST_BIT | 
		ev2::BUFFER_USAGE_STORAGE_BUFFER_BIT
	);
	ctx->material_info = GPUPool<MaterialGPU>(
		(size_t)offset_alignment,
		ev2::BUFFER_USAGE_TRANSFER_DST_BIT | 
		ev2::BUFFER_USAGE_STORAGE_BUFFER_BIT
	);

	// Defaults for GPU resources, at index 0 (the null handle's slot)
	ctx->transforms_gpu.add(glm::mat4(1.f));

	// White, sampling the default texture (bindless slot 0)
	ctx->material_info.place(0, MaterialGPU{
		.base_color_factor = {1, 1, 1, 1},
		.base_color_tex = 0
	});

	// mesh_info[0] (default cube) is written by create_default_mesh below,
	// once an upload pool exists
	
	glm::mat4 proj_def = glm::mat4(1.f);
	glm::mat4 view_def = glm::mat4(1.f);

	ev2::View viewdata = ev2::view_data_from_matrices(
		glm::value_ptr(proj_def), glm::value_ptr(view_def));

	ctx->default_view = ctx->emplace_view(std::move(viewdata));

	for (uint32_t i = 0; i < ctx->max_frames_in_flight; ++i) {
		result = create_frame_context(ctx, &ctx->frames[i]);

		if (result)
			return result;
	}

	// Assets
	ctx->assets.reset(AssetTable::create(ctx));

	// Upload pools
	size_t upload_capacity = (1 << 9) * (1 << 20);
	size_t upload_alignment = 512;

	ctx->upload_pools.emplace_back(
		ev2::UploadPool2::create(
			ctx,
			ctx->graphics_family,
			DEFAULT_UPLOAD_CHUNK_SIZE
		)
	);

	// Needs the bindless set and an upload pool
	result = ev2::create_default_texture(ctx);
	if (result != ev2::SUCCESS)
		return result;

	result = ev2::create_default_mesh(ctx);
	if (result != ev2::SUCCESS)
		return result;

	return ev2::SUCCESS;
}


VkDescriptorSetLayout GfxContext::get_base_descriptor_set_layout(uint32_t set)
{
	return set < EV2_BASE_SET_COUNT ? base_descriptor_set_layouts[set] : VK_NULL_HANDLE;
}

VkPipelineLayout GfxContext::get_base_pipeline_layout(uint32_t set)
{
	return set < EV2_BASE_SET_COUNT ? base_pipeline_layouts[set] : VK_NULL_HANDLE;
}

void GfxContext::assert_outside_frame()
{
	bool outside = is_outside_frame();

	if (!outside) {
		log_error("Inside of frame!"); 
		abort();
	}
}

void GfxContext::assert_inside_frame()
{
	bool inside = is_inside_frame();

	if (!inside) {
		log_error("Outside of frame!"); 
		abort();
	}
}

ev2::Result GfxContext::reset_swap_chain()
{
	vkDeviceWaitIdle(this->device);

	destroy_swap_chain(this, this->swap_chain);

	ev2::Result result = 
		create_swap_chain(this, desired_surface_width, desired_surface_height);

	if (result != ev2::SUCCESS)
		goto failure;

	result = create_swap_chain_targets(this);

	if (result != ev2::SUCCESS)
		goto failure;

	this->is_swap_chain_valid = true;

	return result;

failure:
	destroy_swap_chain(this, this->swap_chain);
	return result;
}

ev2::Result GfxContext::wait_for_frame_completion(uint64_t frame_index)
{
	if (!frame_counter)
		return ev2::SUCCESS;

	uint64_t wait_value = 1 + frame_index;
	VkSemaphoreWaitInfo wait_info = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
		.semaphoreCount = 1,
		.pSemaphores = &frame_semaphore,
		.pValues = &wait_value,
	};

	VkResult result = vkWaitSemaphores(device, &wait_info, EV2_FRAME_TIMEOUT);

	if (result == VK_TIMEOUT) {
		log_warn("Frame %d timed out", frame_index);
		return ev2::TIMEOUT;
	} else if (result != VK_SUCCESS) {
		return ev2::EUNKNOWN;
	}

	return ev2::SUCCESS;  
}

//------------------------------------------------------------------------------
// FrameContext

ResourceSync *FrameContext::get_resource_sync(TaggedResource resource, VkQueue queue)
{
	auto [it, inserted] = sync_map.emplace(SyncKey{
		.resource = resource,
		.queue = queue 
	}, ResourceSync{});

	ResourceSync &sync = it->second;

	if (inserted) {
		VkSemaphoreTypeCreateInfo timeline_info = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
			.pNext = NULL,
			.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
			.initialValue = 0,
		};

		VkSemaphoreCreateInfo create_info = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
			.pNext = &timeline_info,
		};

		VkResult result = vkCreateSemaphore(ctx->device, &create_info, nullptr, &sync.semaphore);

		if (result != VK_SUCCESS)
			return nullptr;

		//log_info("Allocated new VkSemaphore %llx", sync.semaphore);
	}

	return &sync;
}

void FrameContext::cull_unused_syncs()
{
	std::vector<SyncKey> old;
	for (auto &[key, sync] : sync_map) {
		bool should_delete = false;

		switch (key.resource.type){
			case RESOURCE_TYPE_BUFFER:
				should_delete = !ctx->is_valid_buffer(key.resource.to_buffer());
				break;
			case RESOURCE_TYPE_IMAGE:
				should_delete = !ctx->is_valid_image(key.resource.to_image());
				break;
		}
		
		if (should_delete) {
			//log_info("Destroyed VkSemaphore %llx", sync.semaphore);
			vkDestroySemaphore(ctx->device, sync.semaphore, nullptr);
			old.push_back(key);
		}
	}

	for (const SyncKey &key : old)
		sync_map.erase(key);
}

void DeferredDeleteQueue::enqueue(GfxContext *ctx, TaggedResource resource, ResourceDeleteFn fn)
{
	ResourceState *state = nullptr;
	switch(resource.type) {
		case RESOURCE_TYPE_IMAGE:
			state = &ctx->get_image(resource.to_image())->state;
			break;
		case RESOURCE_TYPE_BUFFER:
			state = &ctx->get_buffer(resource.to_buffer())->state;
			break;
	}

	std::vector<ResourceSync> syncs;
	if (state) {
		if (state->deleted) {
			log_error("Double delete on %s %d", resource.type_str(), resource.id());
		}
		state->deleted = true;
		state->get_wait_syncs_for_write(syncs);

		if (!state->last_used_by_frame) {
			log_warn("Deleting unused resource: %s %d", resource.type_str(), resource.id());
		}
	}

	queue.push_back(Entry{
		.resource = resource,
		.delete_fn = fn,
		.enqueued_frame_index = ctx->frame_counter,
		.sync_count = (uint32_t)syncs.size(),
	});

	for (const ResourceSync &sync : syncs) {
		queue.push_back(Entry{});
	}
}

Result DeferredDeleteQueue::process(GfxContext *ctx)
{
	uint64_t current_frame;
	VkResult result = 
		vkGetSemaphoreCounterValue(ctx->device, ctx->frame_semaphore, &current_frame);

	if (result < VK_SUCCESS)
		return EUNKNOWN;

	using ItType = decltype(queue)::iterator; 
	ItType it = queue.begin();
	while (it != queue.end()) {
		Entry ent = *it;
		TaggedResource resource = ent.resource;
		uint32_t sync_count = ent.sync_count;

		bool can_delete = true;

		ItType start = it;

		//if (!sync_count)
		//	log_warn("no syncs!");

#if EV2_USE_FINE_GRAINED_DELETION
#else
#endif
		ResourceState *state = nullptr;
		switch(resource.type) {
			case RESOURCE_TYPE_IMAGE:
				state = &ctx->get_image(resource.to_image())->state;
				break;
			case RESOURCE_TYPE_BUFFER:
				state = &ctx->get_buffer(resource.to_buffer())->state;
				break;
		}

		++it;
		for (uint32_t i = 0; i < sync_count; ++i) {
			++it;
#if EV2_USE_FINE_GRAINED_DELETION
			ResourceSync sync = it->sync;
			if (!can_delete)
				continue;

			uint64_t current;
			VkResult result = 
				vkGetSemaphoreCounterValue(ctx->device, sync.semaphore, &current);

			if (result != VK_SUCCESS)
				return ev2::EUNKNOWN;

			if (current < sync.wait_value)
				can_delete = false;
#endif
		}

#if not EV2_USE_FINE_GRAINED_DELETION
		if (state) {
			uint64_t last_used_by_frame = state->last_used_by_frame;
			if (last_used_by_frame + 3 < current_frame) {
				//log_warn(
				//	"%s %d on delete queue was last used on frame %lld, current frame is at %lld", 
				//	resource.type_str(), resource.id(), ent.enqueued_frame_index, current_frame);
			}

			if (last_used_by_frame >= current_frame) {
				can_delete = false;
			}
		}

		if (ent.enqueued_frame_index >= current_frame)
			can_delete = false;
#endif

		if (can_delete) {
			queue.erase(start, it);

			if (auto callback_it = callbacks.find(resource);
				callback_it != callbacks.end()) {
				callback_it->second();
				callbacks.erase(callback_it);
			}

			ent.delete_fn(ctx, resource);
		}
	}

	return SUCCESS;
}

void GfxContext::queue_delete(TaggedResource resource, ResourceDeleteFn fn)
{
	deferred_delete.enqueue(this, resource, fn);
}
void GfxContext::process_deferred_deletions()
{
	deferred_delete.process(this);
}

static Result init_vfs(GfxContext *ctx)
{
	ctx->vfs.reset(Vfs::create());

	ev2::Result result = ev2::SUCCESS;

#ifdef DEV_SHADER_BUILD_MOUNT
	if (!ctx->vfs->add_mount(
		EV2_SHADER_BUILD_MOUNT_NAME, 
		DEV_SHADER_BUILD_MOUNT,
		MOUNT_TYPE_FILESYSTEM,
		ev2::g_enable_reloading
	))
		result = ev2::EINIT_FAILED;
#endif

#ifdef DEV_CORE_MOUNT
	if (!ctx->vfs->add_mount(
		EV2_CORE_MOUNT_NAME, 
		DEV_CORE_MOUNT,
		MOUNT_TYPE_FILESYSTEM,
		ev2::g_enable_reloading
	))
		result = ev2::EINIT_FAILED;
#endif

	const char *mounts = getenv(ENV_MOUNTS);

	std::vector<std::pair<std::string, std::string>> failures;

	if (mounts) {
		std::string_view str (mounts);

		for(;;) {
			size_t next = str.find_first_of(",");

			if (size_t sep_idx = str.find_first_of(":");
				sep_idx != std::string::npos && sep_idx < next
			) {
				std::string name (str.substr(0, sep_idx));	
				std::string path (str.substr(1 + sep_idx, next - sep_idx - 1));	

				const VfsMount *mnt = ctx->vfs->add_mount(
					name.c_str(),
					path.c_str(), 
					MOUNT_TYPE_FILESYSTEM,
					ev2::g_enable_reloading
				);

				if (!mnt) {
					failures.push_back({
						std::move(name), std::move(path)
					});
				}
			}

			if (next == std::string::npos || 1 + next >= str.length())
				break;

			str = str.substr(1 + next);
		}

		std::stringstream msg;
		
		unsigned idx = 0;
		for (const auto &[name, path] : failures) {
			msg << std::format("\t" ANSI_YELLOW({}) ":{}", name, path);
			if (++idx < failures.size())
				msg << "\n";
		}

		if (!failures.empty())
			log_warn("The following mounts failed from EV2_MOUNTS:\n%s", msg.str().c_str());

	} else {
		log_info(ANSI_GREEN(EV2_MOUNTS is not set));
	}

	return result;
}

//------------------------------------------------------------------------------
// Interface

GfxContext *create_context_for_vulkan(const GfxContextVulkanInfo &params)
{
	if (!g_vk_instance) {
		log_error(
			"Vulkan is not initialized.  Try calling 'init_for_vulkan' first"
		);
		return nullptr;
	}
	if (!params.surface) {
		log_error(
			"VkSurfaceKHR is VK_NULL_HANDLE"
		);
		return nullptr;
	}

	GfxContext *ctx = new GfxContext{};
	ctx->surface = params.surface;

	ctx->main_thread_id = std::this_thread::get_id();

	ev2::Result result = ev2::SUCCESS;

	VulkanOptions opts = {
	};

	result = create_physical_device(ctx, opts);
	if (result)
		goto error;

	result = create_logical_device(ctx, opts);
	if (result)
		goto error;

	result = create_allocator(ctx);
	if (result)
		goto error;

	log_info(ANSI_GREEN(Initialized vulkan));

	// Resource pools
	ctx->buffer_pool.reset(Pool<ev2::Buffer>::create());
	ctx->image_pool.reset(Pool<ev2::Image>::create());
	ctx->texture_pool.reset(Pool<ev2::Texture>::create());
	ctx->bindings_pool.reset(Pool<ev2::Bindings>::create());
	ctx->mesh_pool.reset(Pool<Mesh>::create());
	ctx->view_pool.reset(Pool<ev2::View>::create());
	ctx->material_pool.reset(Pool<ev2::Material>::create());

	// Call before init_device_resources so the number of swapchain
	// images can be obtained
	ctx->reset_swap_chain();

	result = init_vfs(ctx);
	if (result)
		goto error;

	result = create_device_resources(ctx);
	if (result)
		goto error;
	
	return ctx;

error:
	delete ctx;
	return nullptr;
}

const VkPhysicalDeviceLimits *get_vulkan_physical_device_limits(GfxContext *ctx)
{
	return &ctx->caps.limits;
}

ev2::Result resize_swapchain(GfxContext *ctx, uint32_t width, uint32_t height)
{
	uint32_t old_width = ctx->desired_surface_width;
	uint32_t old_height = ctx->desired_surface_height;

	if (old_width != width || old_height != height) {
		ctx->desired_surface_width = width;
		ctx->desired_surface_height = height;
		ctx->is_swap_chain_valid = false;
	}

	return ev2::SUCCESS;
}

ev2::Result init_for_vulkan(const ev2::VulkanInitOptions &opts)
{
	Result result = ev2::platform::init();

	if (result < ev2::SUCCESS)
		return result;
	
	if (opts.enableValidationLayers && !checkValidationLayerSupport(opts)) {
		log_error("Validation layers required, but not available");
		return ev2::EINIT_FAILED;
    }

    VkApplicationInfo appInfo = {
    	.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
    	.pApplicationName = "Hello Triangle",
    	.applicationVersion = VK_VERSION,
    	.pEngineName = "No Engine",
    	.engineVersion = VK_VERSION,
    	.apiVersion = VK_API_VERSION,
	};
    
    auto extensions = getRequiredExtensions(opts);

    VkInstanceCreateInfo createInfo = {
    	.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
#ifdef __APPLE__
        .flags=VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
#endif
    	.pApplicationInfo = &appInfo,
    	.enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
    	.ppEnabledExtensionNames = extensions.data()
	};

    VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo{
		.sType = 
			VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
		.messageSeverity = 
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | 
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | 
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
		.messageType = 
			VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | 
			VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | 
			VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
		.pfnUserCallback = debugCallback,
		.pUserData = nullptr,
	};

    if (opts.enableValidationLayers) {
        createInfo.enabledLayerCount = static_cast<uint32_t>(opts.validationLayerCount);
        createInfo.ppEnabledLayerNames = opts.validationLayers;

        populateDebugMessengerCreateInfo(debugCreateInfo);
        debugCreateInfo.pNext = nullptr;
        createInfo.pNext = (VkDebugUtilsMessengerCreateInfoEXT*) &debugCreateInfo;
    }
    else {
        createInfo.enabledLayerCount = 0;
        createInfo.pNext  = nullptr;
    }

    if (vkCreateInstance(&createInfo, nullptr, &g_vk_instance) != VK_SUCCESS) {
        log_error("failed to create Vulkan instance!");
		return ev2::EINIT_FAILED;
    }

	if (opts.enableValidationLayers) {
		if (CreateDebugUtilsMessengerEXT(g_vk_instance, &debugCreateInfo, nullptr, &g_vk_messenger)) {
			log_error("Failed to create debug messenger!");
			return ev2::EINIT_FAILED;
		}
	}

    if ((false)) {
        uint32_t extensionCount = 0;
    
        vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);

        std::vector<VkExtensionProperties> extension_props(extensionCount);

        vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, extension_props.data());

		std::stringstream msg; 
		msg << "available extensions:\n"; 
        for (const auto& extension : extension_props)
            msg << "\t" << extension.extensionName << "\n";
		
		log_info("%s", msg.str().c_str());
    }

	return ev2::SUCCESS;
}

VkInstance get_vulkan_instance()
{
	return g_vk_instance;
}

static void destroy_frame_context(FrameContext *frame)
{
	GfxContext *ctx = frame->ctx;

	for (TransientCommands &commands : frame->commands) {
		commands.destroy();
	}

	if (frame->descriptor_pool)
		vkDestroyDescriptorPool(ctx->device, frame->descriptor_pool, nullptr);

	if (frame->image_available_sempahore)
		vkDestroySemaphore(ctx->device, frame->image_available_sempahore, nullptr);

	for (auto &[key, sync] : frame->sync_map) {
		vkDestroySemaphore(ctx->device, sync.semaphore, nullptr);
	}
}

void destroy_context(GfxContext *ctx)
{
	if (ctx->is_inside_frame()) {
		log_error("destroy_context called inside of frame, aborting");
		abort();
	}

	vkDeviceWaitIdle(ctx->device);

	for (FrameContext &frame : ctx->frames) {
		destroy_frame_context(&frame);
	}

	ctx->assets.reset();

	ev2::destroy_default_texture(ctx);
	ev2::destroy_default_mesh(ctx);

	ctx->transforms_gpu.destroy(ctx);
	ctx->mesh_info.destroy(ctx);
	ctx->material_info.destroy(ctx);

	for (uint32_t i = 0; i < ctx->max_frames_in_flight; ++i) {
		ctx->frames[i].gpu_pass_info.destroy(ctx);
	}

	ctx->view_pool.reset();

	destroy_swap_chain(ctx, ctx->swap_chain);

	ctx->upload_pools.clear();

	delete ctx;
}

ev2::Result add_mount(GfxContext *ctx, const char *name, const char *path)
{
	if (!ctx->vfs->add_mount(name, path, MOUNT_TYPE_FILESYSTEM, g_enable_reloading))
		return ev2::EBAD_MOUNT;

	return ev2::SUCCESS;
}

ev2::Result virtualize_path(GfxContext *ctx, const char *sys_path, char *out, size_t out_size)
{
	std::string path;
	ev2::Result result = ctx->vfs->virtualize_path(sys_path, &path);

	if (result != ev2::SUCCESS)
		return result;

	if (path.size() >= out_size) {
		return set_error(ev2::EBAD_PATH, "Output buffer too small for %s (%zu of %zu bytes)",
			path.c_str(), out_size, path.size() + 1);
	}

	memcpy(out, path.c_str(), path.size() + 1);

	return ev2::SUCCESS;
}

Result _set_error_internal(Result result, const char *file, int line, const char *msg, ...)
{
	assert(result != SUCCESS);

	va_list args;
    va_start(args, msg);
	_log_function_internal(LOG_LEVEL_ERROR, file, line, msg, args);
    va_end(args);

	return result;
}

Result _set_error_vk_internal(VkResult result, const char *file, int line, const char *msg, ...)
{
	if (result < VK_SUCCESS)
	{
		char buf[4096];
		int idx = 0;

		idx += snprintf(buf, sizeof(buf), "%s", string_VkResult(result));

		va_list args;
		va_start(args, msg);
		idx += snprintf(buf + idx, sizeof(buf), msg, args);
		va_end(args);

		_log_function(LOG_LEVEL_ERROR, file, line, "%s", buf);

		return ev2::EVULKAN;
	}
	return ev2::SUCCESS;
}

};

#ifdef EV2_IMGUI_COMPATIBILITY

#include <imgui.h>
#include "backends/imgui_impl_vulkan.h"

namespace ev2 {
void populate_imgui_vulkan_init_info(GfxContext *ctx, ImGui_ImplVulkan_InitInfo *info)
{
	std::vector<VkDynamicState> internal_dynamic_states = get_dynamic_states(ctx);

	ImVector<VkDynamicState> dynamic_states;
	dynamic_states.reserve(dynamic_states.size());
	for (VkDynamicState state : internal_dynamic_states)
		dynamic_states.push_back(state);

	*info = ImGui_ImplVulkan_InitInfo{
		.ApiVersion = VK_API_VERSION,
		.Instance = g_vk_instance,
		.PhysicalDevice = ctx->physicalDevice,
		.Device = ctx->device,
		.QueueFamily = ctx->graphics_family->index,
		.Queue = ctx->graphics_queue->queue,
		.DescriptorPool = VK_NULL_HANDLE,
		.DescriptorPoolSize = 16,
		.MinImageCount = ctx->max_frames_in_flight,
		.ImageCount = ctx->max_frames_in_flight,
		.PipelineCache = VK_NULL_HANDLE,
		.PipelineInfoMain = ImGui_ImplVulkan_PipelineInfo{
			.PipelineRenderingCreateInfo = get_swapchain_rendering_info(ctx),
		},
		.UseDynamicRendering = true,
		.Allocator = nullptr,
		.CheckVkResultFn = nullptr,
		.MinAllocationSize = 1024 * 1024,
	};
}
}

#endif

