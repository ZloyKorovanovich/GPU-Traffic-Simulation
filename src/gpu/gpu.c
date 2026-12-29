#include "gpu.h"
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#ifdef TRACY_ENABLE
#include "profile.h"
#endif

#define GPU_MAX_PIPELINES (16)
#define GPU_MAX_IMAGES    (16)
#define GPU_MAX_TIMESTAMPS (512)

#define VK_CHECK(call)                                                                         \
    do {                                                                                       \
        VkResult result_ = (call);                                                             \
        if(result_ != VK_SUCCESS) {                                                            \
            fprintf(stderr, ":! %s failed: %d (%s:%d)\n", #call, result_, __FILE__, __LINE__); \
            exit(EXIT_FAILURE);                                                                \
        }                                                                                      \
    } while(0)

struct GpuContext {
    GLFWwindow*              window;
    VkInstance               instance;
    VkDebugUtilsMessengerEXT messenger;
    VkPhysicalDevice         physical;
    VkDevice                 device;
    VkSurfaceKHR             surface;
    VkQueue                  queue;
    u32                      queue_family;
    VkSwapchainKHR           swapchain;
    VkFormat                 format;
    VkExtent2D               extent;
    VkImage                  images[GPU_MAX_IMAGES];
    VkImageView              views[GPU_MAX_IMAGES];
    VkSemaphore              present_ready[GPU_MAX_IMAGES];
    u32                      images_count;
    u32                      image_id;
    VkSemaphore              acquired;
    VkFence                  fence;
    VkCommandPool            pool;
    VkCommandBuffer          cmd;
    VkQueryPool              timestamps;
    u64                      timestamp_mask;
    f64                      timestamp_ms;
    GpuTime                  stages[GPU_MAX_TIMESTAMPS];
    u32                      timestamp_count;
    b32                      timing;
    GpuTimings               timings;
    VkPipelineLayout         layout;
    VkPipeline               pipelines[GPU_MAX_PIPELINES];
    VkPipelineBindPoint      bind_points[GPU_MAX_PIPELINES];
    u32                      pipelines_count;
    VkBuffer                 heap;
    VkDeviceMemory           heap_memory;
    u64                      heap_address;
    u64                      heap_size;
    u64                      heap_used;
    GpuConfigFlags           flags;
    u32                      validation_errors;
    b32                      resized;
#ifdef TRACY_ENABLE
    GpuProfiler* profiler;
#endif
};

/* ==== ==== ==== ==== ==== ==== ==== ==== ====
    initialization
   ==== ==== ==== ==== ==== ==== ==== ==== ==== */

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT      severity,
    VkDebugUtilsMessageTypeFlagsEXT             type,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void*                                       user
) {
    GpuContext* context = user;
    (void)type;
    if(severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        context->validation_errors++;
    }
    fprintf(stderr, "[vulkan] %s\n", data->pMessage);
    return VK_FALSE;
}

static void glfw_error(i32 code, const char* text) {
    fprintf(stderr, "[glfw %d] %s\n", code, text);
}

static void resize_callback(GLFWwindow* window, i32 width, i32 height) {
    GpuContext* context = glfwGetWindowUserPointer(window);
    (void)width;
    (void)height;
    context->resized = TRUE;
}

static u32 device_memory_type(VkPhysicalDevice device, u32 bits) {
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(device, &props);
    VkMemoryPropertyFlags mask = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    for(u32 i = 0; i < props.memoryTypeCount; i++) {
        if((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & mask) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            return i;
        }
    }
    return U32_MAX;
}

static void create_heap(GpuContext* context) {
    VkBufferCreateInfo info = {
        .sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size        = context->heap_size,
        .usage       = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    VK_CHECK(vkCreateBuffer(context->device, &info, NULL, &context->heap));

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(context->device, context->heap, &requirements);
    u32 type = device_memory_type(context->physical, requirements.memoryTypeBits);
    if(type == U32_MAX) {
        fatal("Vulkan heap requires device-local memory without host access");
    }

    VkMemoryAllocateFlagsInfo flags = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
    };
    VkMemoryAllocateInfo alloc = {
        .sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext           = &flags,
        .allocationSize  = requirements.size,
        .memoryTypeIndex = type
    };
    VK_CHECK(vkAllocateMemory(context->device, &alloc, NULL, &context->heap_memory));
    VK_CHECK(vkBindBufferMemory(context->device, context->heap, context->heap_memory, 0));

    VkBufferDeviceAddressInfo address = {
        .sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = context->heap
    };
    context->heap_address = vkGetBufferDeviceAddress(context->device, &address);
}

static void destroy_swapchain(GpuContext* context) {
    for(u32 i = 0; i < context->images_count; i++) {
        vkDestroyImageView(context->device, context->views[i], NULL);
        vkDestroySemaphore(context->device, context->present_ready[i], NULL);
    }
    vkDestroySwapchainKHR(context->device, context->swapchain, NULL);
    context->images_count = 0;
    context->swapchain = VK_NULL_HANDLE;
}

static b32 create_swapchain(GpuContext* context) {
    i32 width, height;
    glfwGetFramebufferSize(context->window, &width, &height);
    if(width == 0 || height == 0) {
        return FALSE;
    }
    VK_CHECK(vkDeviceWaitIdle(context->device));
    destroy_swapchain(context);

    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(context->physical, context->surface, &caps));
    u32 count = 0;
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(context->physical, context->surface, &count, NULL));
    if(!count) {
        fatal("surface has no formats");
    }
    VkSurfaceFormatKHR* formats = mem_alloc(count, sizeof(*formats));
    VK_CHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(context->physical, context->surface, &count, formats));
    VkSurfaceFormatKHR format = formats[0];
    if(format.format == VK_FORMAT_UNDEFINED) {
        format.format = VK_FORMAT_B8G8R8A8_UNORM;
    }
    for(u32 i = 0; i < count; i++) {
        if( formats[i].format == VK_FORMAT_B8G8R8A8_UNORM &&
            formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR
        ) {
            format = formats[i];
        }
    }
    free(formats);
    if(context->format != VK_FORMAT_UNDEFINED && context->format != format.format) {
        fatal("surface format changed");
    }
    context->format = format.format;
    context->extent = caps.currentExtent;
    if(caps.currentExtent.width == U32_MAX) {
        context->extent.width = MAX(caps.minImageExtent.width, MIN((u32)width, caps.maxImageExtent.width));
        context->extent.height = MAX(caps.minImageExtent.height, MIN((u32)height, caps.maxImageExtent.height));
    }

    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(context->physical, context->surface, &count, NULL));
    VkPresentModeKHR* modes = mem_alloc(count, sizeof(*modes));
    VK_CHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(context->physical, context->surface, &count, modes));
    for(u32 i = 0; i < count; i++) {
        if(!(context->flags & GPU_CONFIG_VSYNC) && modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) {
            mode = modes[i];
        }
    }
    free(modes);

    u32 images = caps.minImageCount + 1;
    if(caps.maxImageCount && images > caps.maxImageCount) {
        images = caps.maxImageCount;
    }
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for(u32 bit = 1; !(caps.supportedCompositeAlpha & alpha); bit <<= 1) {
        alpha = (VkCompositeAlphaFlagBitsKHR)bit;
    }
    VkSwapchainCreateInfoKHR info = {
        .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface          = context->surface,
        .minImageCount    = images,
        .imageFormat      = format.format,
        .imageColorSpace  = format.colorSpace,
        .imageExtent      = context->extent,
        .imageArrayLayers = 1,
        .imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform     = caps.currentTransform,
        .compositeAlpha   = alpha,
        .presentMode      = mode,
        .clipped          = VK_TRUE
    };
    VK_CHECK(vkCreateSwapchainKHR(context->device, &info, NULL, &context->swapchain));
    VK_CHECK(vkGetSwapchainImagesKHR(context->device, context->swapchain, &context->images_count, NULL));
    if(context->images_count > GPU_MAX_IMAGES) {
        fatal("too many swapchain images");
    }
    VK_CHECK(vkGetSwapchainImagesKHR(context->device, context->swapchain, &context->images_count, context->images));
    for(u32 i = 0; i < context->images_count; i++) {
        VkImageViewCreateInfo view = {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image            = context->images[i],
            .viewType         = VK_IMAGE_VIEW_TYPE_2D,
            .format           = format.format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        VkSemaphoreCreateInfo semaphore = {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO
        };
        VK_CHECK(vkCreateImageView(context->device, &view, NULL, &context->views[i]));
        VK_CHECK(vkCreateSemaphore(context->device, &semaphore, NULL, &context->present_ready[i]));
    }
    context->resized = FALSE;
    return TRUE;
}

GpuContext* gpu_init(const GpuInitInfo* init_info) {
    TracyCZoneN(zone, "Vulkan initialization", 1);
    GpuContext* context = mem_alloc(1, sizeof(*context));
    context->flags = init_info->config_flags;
    context->heap_size = init_info->malloc_heap_size;

    glfwSetErrorCallback(glfw_error);
    if(!glfwInit() || !glfwVulkanSupported()) {
        fatal("GLFW/Vulkan initialization failed");
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, !(context->flags & GPU_CONFIG_HIDDEN));
    context->window = glfwCreateWindow(
        (i32)init_info->window_width,
        (i32)init_info->window_height,
        init_info->window_name,
        NULL,
        NULL
    );
    if(!context->window) {
        fatal("cannot create window");
    }
    glfwSetWindowUserPointer(context->window, context);
    glfwSetFramebufferSizeCallback(context->window, resize_callback);

    u32 extensions_count;
    const char** glfw_extensions = glfwGetRequiredInstanceExtensions(&extensions_count);
    const char* extensions[16];
    if(extensions_count >= ARRAY_SIZE(extensions)) {
        fatal("too many instance extensions");
    }
    memcpy(extensions, glfw_extensions, extensions_count * sizeof(*extensions));
    b32 debug = !!(context->flags & GPU_CONFIG_DEBUG);
    if(debug) {
        extensions[extensions_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }

    const char* layer = "VK_LAYER_KHRONOS_validation";
    VkDebugUtilsMessengerCreateInfoEXT messenger = {
        .sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType     =
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = debug_callback,
        .pUserData       = context
    };
    VkApplicationInfo app = {
        .sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Traffic",
        .apiVersion       = VK_API_VERSION_1_3
    };
    VkInstanceCreateInfo instance = {
        .sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo        = &app,
        .enabledExtensionCount   = extensions_count,
        .ppEnabledExtensionNames = extensions,
        .enabledLayerCount       = debug ? 1u : 0u,
        .ppEnabledLayerNames     = debug ? &layer : NULL,
        .pNext                   = debug ? &messenger : NULL
    };
    VK_CHECK(vkCreateInstance(&instance, NULL, &context->instance));
    if(debug) {
        PFN_vkCreateDebugUtilsMessengerEXT create = (PFN_vkCreateDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(context->instance, "vkCreateDebugUtilsMessengerEXT");
        VK_CHECK(create(context->instance, &messenger, NULL, &context->messenger));
    }
    VK_CHECK(glfwCreateWindowSurface(context->instance, context->window, NULL, &context->surface));

    u32 devices_count;
    VK_CHECK(vkEnumeratePhysicalDevices(context->instance, &devices_count, NULL));
    VkPhysicalDevice* devices = mem_alloc(devices_count, sizeof(*devices));
    VK_CHECK(vkEnumeratePhysicalDevices(context->instance, &devices_count, devices));
    i32 best_score = -1;
    for(u32 i = 0; i < devices_count; i++) {

        VkPhysicalDeviceVulkan13Features features_13 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
        };
        VkPhysicalDeviceVulkan12Features features_12 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
            .pNext = &features_13
        };
        VkPhysicalDeviceFeatures2 features = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &features_12
        };

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        vkGetPhysicalDeviceFeatures2(devices[i], &features);

        if( props.apiVersion < VK_API_VERSION_1_3 ||
            !features_12.bufferDeviceAddress ||
            !features_13.dynamicRendering ||
            !features.features.shaderInt64 ||
            device_memory_type(devices[i], U32_MAX) == U32_MAX
        ) {
            continue;
        }

        u32 count;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &count, NULL);
        VkQueueFamilyProperties* families = mem_alloc(count, sizeof(*families));
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &count, families);
        for(u32 q = 0; q < count; q++) {
            VkBool32 present;
            VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], q, context->surface, &present));
            VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            i32 score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
            if(present && (families[q].queueFlags & required) == required && score > best_score) {
                context->physical     = devices[i];
                context->queue_family = q;
                u32 bits = families[q].timestampValidBits;
                context->timestamp_mask = bits ? UINT64_MAX >> (64 - bits) : 0;
                best_score            = score;
            }
        }
        free(families);
    }
    free(devices);
    if(!context->physical) {
        fatal("Vulkan 1.3, shaderInt64, bufferDeviceAddress, dynamicRendering and device-only memory are required");
    }

    f32 priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {
        .sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = context->queue_family,
        .queueCount       = 1,
        .pQueuePriorities = &priority
    };
    VkPhysicalDeviceVulkan13Features features_13 = {
        .sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features features_12 = {
        .sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext               = &features_13,
        .bufferDeviceAddress = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = {
        .shaderInt64 = VK_TRUE
    };
    const char* swapchain_extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo device = {
        .sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext                   = &features_12,
        .queueCreateInfoCount    = 1,
        .pQueueCreateInfos       = &queue,
        .pEnabledFeatures        = &features,
        .enabledExtensionCount   = 1,
        .ppEnabledExtensionNames = &swapchain_extension
    };
    VK_CHECK(vkCreateDevice(context->physical, &device, NULL, &context->device));
    vkGetDeviceQueue(context->device, context->queue_family, 0, &context->queue);

    VkCommandPoolCreateInfo pool = {
        .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = context->queue_family
    };
    VK_CHECK(vkCreateCommandPool(context->device, &pool, NULL, &context->pool));
    VkCommandBufferAllocateInfo cmd = {
        .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool        = context->pool,
        .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VK_CHECK(vkAllocateCommandBuffers(context->device, &cmd, &context->cmd));

    VkFenceCreateInfo fence = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT
    };
    VkSemaphoreCreateInfo semaphore = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO
    };
    VK_CHECK(vkCreateFence(context->device, &fence, NULL, &context->fence));
    VK_CHECK(vkCreateSemaphore(context->device, &semaphore, NULL, &context->acquired));

    VkPushConstantRange range = {
        .stageFlags = VK_SHADER_STAGE_ALL,
        .size       = 128
    };
    VkPipelineLayoutCreateInfo layout = {
        .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges    = &range
    };
    VK_CHECK(vkCreatePipelineLayout(context->device, &layout, NULL, &context->layout));

    create_heap(context);
    if(!create_swapchain(context)) {
        fatal("initial window is minimized");
    }

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(context->physical, &props);
    printf(":: GPU: %s\n", props.deviceName);
    if(TRAFFIC_PROFILING && context->timestamp_mask) {
        VkQueryPoolCreateInfo queries = {
            .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType  = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = GPU_MAX_TIMESTAMPS
        };
        VK_CHECK(vkCreateQueryPool(context->device, &queries, NULL, &context->timestamps));
        context->timestamp_ms = props.limits.timestampPeriod * 1e-6;
    }
#ifdef TRACY_ENABLE
    /* Profiling needs timestamp queries on the selected graphics/compute queue. */
    if(props.limits.timestampComputeAndGraphics) {
        context->profiler = profile_gpu_init(context->physical, context->device, context->queue, context->cmd);
    }
#endif
    TracyCZoneEnd(zone);
    return context;
}

/* ==== ==== ==== ==== ==== ==== ==== ==== ====
    pipelines
   ==== ==== ==== ==== ==== ==== ==== ==== ==== */

static VkShaderModule shader_module(GpuContext* context, const void* data, u64 size) {
    if(!data || size < 20 || size % 4 || *(const u32*)data != 0x07230203) {
        fatal("invalid SPIR-V module");
    }
    VkShaderModuleCreateInfo info = {
        .sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = (size_t)size,
        .pCode    = data
    };
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(context->device, &info, NULL, &module));
    return module;
}

GpuPipelineHandle gpu_compile_pipeline(GpuContext* context, const GpuPipelineInfo* info) {
    if(context->pipelines_count == GPU_MAX_PIPELINES) {
        fatal("pipeline pool exhausted");
    }
    u32 id = context->pipelines_count++;
    if(info->flags & GPU_PIPELINE_FLAG_COMPUTE) {
        VkShaderModule module = shader_module(context, info->compute, info->compute_size);
        VkComputePipelineCreateInfo pipeline = {
            .sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .layout = context->layout,
            .stage  = {
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = module,
                .pName  = GPU_COMPUTE_SHADER_ENTRY
            }
        };
        VK_CHECK(
            vkCreateComputePipelines(context->device, VK_NULL_HANDLE, 1, &pipeline, NULL, &context->pipelines[id])
        );
        vkDestroyShaderModule(context->device, module, NULL);
        context->bind_points[id] = VK_PIPELINE_BIND_POINT_COMPUTE;
    } else {
        VkShaderModule vertex = shader_module(context, info->vertex, info->vertex_size);
        VkShaderModule fragment = shader_module(context, info->fragment, info->fragment_size);
        VkPipelineShaderStageCreateInfo stages[] = {
            {
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_VERTEX_BIT,
                .module = vertex,
                .pName  = GPU_VERTEX_SHADER_ENTRY
            },
            {
                .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
                .module = fragment,
                .pName  = GPU_FRAGMENT_SHADER_ENTRY
            }
        };

        VkPipelineVertexInputStateCreateInfo input = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
        };
        VkPipelineInputAssemblyStateCreateInfo assembly = {
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = (info->flags & GPU_PIPELINE_FLAG_LINE_LIST)
                      ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                      : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
        };
        VkPipelineViewportStateCreateInfo viewport = {
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1
        };
        VkPipelineRasterizationStateCreateInfo raster = {
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_NONE,
            .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth   = 1.0f
        };
        VkPipelineMultisampleStateCreateInfo ms = {
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
        };
        VkPipelineColorBlendAttachmentState attachment = {
            .colorWriteMask = 15
        };
        VkPipelineColorBlendStateCreateInfo blend = {
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments    = &attachment
        };

        VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic = {
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates    = dynamic_states
        };
        VkPipelineRenderingCreateInfo rendering = {
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = 1,
            .pColorAttachmentFormats = &context->format
        };

        VkGraphicsPipelineCreateInfo pipeline = {
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering,
            .stageCount          = 2,
            .pStages             = stages,
            .pVertexInputState   = &input,
            .pInputAssemblyState = &assembly,
            .pViewportState      = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState   = &ms,
            .pColorBlendState    = &blend,
            .pDynamicState       = &dynamic,
            .layout              = context->layout
        };
        VK_CHECK(
            vkCreateGraphicsPipelines(context->device, VK_NULL_HANDLE, 1, &pipeline, NULL, &context->pipelines[id])
        );
        vkDestroyShaderModule(context->device, vertex, NULL);
        vkDestroyShaderModule(context->device, fragment, NULL);
        context->bind_points[id] = VK_PIPELINE_BIND_POINT_GRAPHICS;
    }
    return id;
}

/* ==== ==== ==== ==== ==== ==== ==== ==== ====
    heap and offscreen commands
   ==== ==== ==== ==== ==== ==== ==== ==== ==== */

u64 gpu_malloc(GpuContext* context, u64 size, u64 alignment) {
    assert(size && alignment && !(alignment & (alignment - 1)));
    u64 offset = ALIGN(context->heap_used, alignment);
    if(offset > context->heap_size || size > context->heap_size - offset) {
        fatal("GPU heap exhausted");
    }
    context->heap_used = offset + size;
    return context->heap_address + offset;
}

static void begin_commands(GpuContext* context) {
    VK_CHECK(vkResetCommandBuffer(context->cmd, 0));
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
    };
    VK_CHECK(vkBeginCommandBuffer(context->cmd, &begin));
#ifdef TRACY_ENABLE
    if(context->profiler) {
        profile_gpu_collect(context->profiler, context->cmd);
    }
#endif
    gpu_cmd_memory_barrier(context);
}

static void wait_commands(GpuContext* context) {
    TracyCZoneN(zone, "GPU fence wait", 1);
    VK_CHECK(vkWaitForFences(context->device, 1, &context->fence, VK_TRUE, UINT64_MAX));
    TracyCZoneEnd(zone);
}

void gpu_cmd_offscreen_begin(GpuContext* context) {
    wait_commands(context);
    begin_commands(context);
}

void gpu_cmd_offscreen_end(GpuContext* context) {
    VK_CHECK(vkEndCommandBuffer(context->cmd));
    VK_CHECK(vkResetFences(context->device, 1, &context->fence));
    VkSubmitInfo submit = {
        .sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers    = &context->cmd
    };
    VK_CHECK(vkQueueSubmit(context->queue, 1, &submit, context->fence));
    wait_commands(context);
}

static u64 heap_offset(GpuContext* context, u64 address, u64 size) {
    u64 offset = address - context->heap_address;
    if(offset > context->heap_used || size > context->heap_used - offset || offset % 4 || size % 4) {
        fatal("invalid GPU buffer transfer range");
    }
    return offset;
}

void gpu_cmd_update(GpuContext* context, const void* data, u64 size, u64 address) {
    u64 offset = heap_offset(context, address, size);
    const u8* bytes = data;
    while(size) {
        u64 chunk = MIN(size, 65536);
        vkCmdUpdateBuffer(context->cmd, context->heap, offset, chunk, bytes);
        offset += chunk;
        bytes  += chunk;
        size   -= chunk;
    }
}

void gpu_memcopy(GpuContext* context, const void* data, u64 size, u64 address) {
    TracyCZoneN(zone, "GPU upload", 1);
    gpu_cmd_offscreen_begin(context);
    gpu_cmd_update(context, data, size, address);
    gpu_cmd_offscreen_end(context);
    VK_CHECK(vkResetCommandBuffer(context->cmd, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT));
    TracyCZoneEnd(zone);
}

void gpu_cmd_copy(GpuContext* context, u64 source, u64 destination, u64 size) {
    VkBufferCopy copy = {
        .srcOffset = heap_offset(context, source, size),
        .dstOffset = heap_offset(context, destination, size),
        .size      = size
    };
    assert(size && (copy.srcOffset + size <= copy.dstOffset || copy.dstOffset + size <= copy.srcOffset));
    vkCmdCopyBuffer(context->cmd, context->heap, context->heap, 1, &copy);
}

void gpu_cmd_fill(GpuContext* context, u64 address, u64 size, u32 pattern) {
    u64 offset = heap_offset(context, address, size);
    vkCmdFillBuffer(context->cmd, context->heap, offset, size, pattern);
}

/* ==== ==== ==== ==== ==== ==== ==== ==== ====
    screen commands
   ==== ==== ==== ==== ==== ==== ==== ==== ==== */

static f64 profile_time(void) {
    return TRAFFIC_PROFILING ? glfwGetTime() : 0;
}

#if TRAFFIC_PROFILING
/* Each marker ends the interval that began at the previous marker. */
void gpu_cmd_timestamp(GpuContext* context, GpuTime stage) {
    if(!context->timing) {
        return;
    }
    assert(context->timestamp_count < GPU_MAX_TIMESTAMPS);
    u32 index = context->timestamp_count++;
    context->stages[index] = stage;
    vkCmdWriteTimestamp(context->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, context->timestamps, index);
}
#endif

static void collect_timings(GpuContext* context, GpuTimings* previous) {
    *previous = context->timings;
    u32 count = context->timestamp_count;
    if(!count) {
        return;
    }
    /* The frame fence has already signaled. Only query results reach the CPU. */
    u64 ticks[GPU_MAX_TIMESTAMPS];
    VK_CHECK(vkGetQueryPoolResults(context->device, context->timestamps, 0, count, sizeof(ticks),
                                   ticks, sizeof(u64), VK_QUERY_RESULT_64_BIT));
    previous->timestamps = TRUE;
    for(u32 i = 1; i < count; i++) {
        u64 delta = (ticks[i] - ticks[i - 1]) & context->timestamp_mask;
        previous->ms[context->stages[i]] += delta * context->timestamp_ms;
    }
}

GpuResult gpu_cmd_screen_begin(GpuContext* context, u32* width, u32* height, GpuTimings* previous) {
    b32 suspended = !(context->flags & GPU_CONFIG_HIDDEN) &&
                    (glfwGetWindowAttrib(context->window, GLFW_ICONIFIED) ||
                     !glfwGetWindowAttrib(context->window, GLFW_VISIBLE));
    if(suspended || (context->resized && !create_swapchain(context))) {
        glfwWaitEventsTimeout(0.05);
        return GPU_RESULT_SKIP;
    }
    f64 start = profile_time();
    wait_commands(context);
    f64 acquired_start = profile_time();
    TracyCZoneN(zone, "Acquire swapchain image", 1);
    VkResult result = vkAcquireNextImageKHR(
        context->device,
        context->swapchain,
        UINT64_MAX,
        context->acquired,
        VK_NULL_HANDLE,
        &context->image_id
    );
    TracyCZoneEnd(zone);
    if(result == VK_ERROR_OUT_OF_DATE_KHR) {
        context->resized = TRUE;
        return GPU_RESULT_SKIP;
    }
    if(result != VK_SUBOPTIMAL_KHR) {
        VK_CHECK(result);
    }
    if(result == VK_SUBOPTIMAL_KHR) {
        context->resized = TRUE;
    }
    f64 acquired_end = profile_time();
    if(TRAFFIC_PROFILING && previous) {
        collect_timings(context, previous);
    }
    context->timings.fence = (acquired_start - start) * 1000;
    context->timings.acquire = (acquired_end - acquired_start) * 1000;
    begin_commands(context);
    context->timestamp_count = 0;
    context->timing = TRAFFIC_PROFILING && previous && context->timestamps;
    if(context->timing) {
        vkCmdResetQueryPool(context->cmd, context->timestamps, 0, GPU_MAX_TIMESTAMPS);
    }
    *width = context->extent.width;
    *height = context->extent.height;
    context->timings.setup = (profile_time() - acquired_end) * 1000;
    return GPU_RESULT_SUCCESS;
}

void gpu_cmd_begin_rendering(GpuContext* context) {
    VkImageMemoryBarrier barrier = {
        .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image               = context->images[context->image_id],
        .subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        context->cmd,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0,
        0,
        NULL,
        0,
        NULL,
        1,
        &barrier
    );

    VkRenderingAttachmentInfo color = {
        .sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView   = context->views[context->image_id],
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp     = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue  = {
            .color = {{0, 0, 0, 1}}
        }
    };
    VkRenderingInfo info = {
        .sType                = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea           = {{0, 0}, context->extent},
        .layerCount           = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments    = &color
    };
    vkCmdBeginRendering(context->cmd, &info);
    VkViewport viewport = {0, 0, (f32)context->extent.width, (f32)context->extent.height, 0, 1};
    VkRect2D scissor = {{0, 0}, context->extent};
    vkCmdSetViewport(context->cmd, 0, 1, &viewport);
    vkCmdSetScissor(context->cmd, 0, 1, &scissor);
}

void gpu_cmd_end_rendering(GpuContext* context) {
    vkCmdEndRendering(context->cmd);
    VkImageMemoryBarrier barrier = {
        .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image               = context->images[context->image_id],
        .subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        context->cmd,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0,
        0,
        NULL,
        0,
        NULL,
        1,
        &barrier
    );
}

void gpu_cmd_screen_end(GpuContext* context) {
    TracyCZoneN(zone, "Submit and present", 1);
    context->timing = FALSE;
    f64 start = profile_time();
    VK_CHECK(vkEndCommandBuffer(context->cmd));
    VK_CHECK(vkResetFences(context->device, 1, &context->fence));
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit = {
        .sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount   = 1,
        .pWaitSemaphores      = &context->acquired,
        .pWaitDstStageMask    = &stage,
        .commandBufferCount   = 1,
        .pCommandBuffers      = &context->cmd,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores    = &context->present_ready[context->image_id]
    };
    VK_CHECK(vkQueueSubmit(context->queue, 1, &submit, context->fence));

    f64 submitted = profile_time();
    VkPresentInfoKHR present = {
        .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores    = &context->present_ready[context->image_id],
        .swapchainCount     = 1,
        .pSwapchains        = &context->swapchain,
        .pImageIndices      = &context->image_id
    };
    VkResult result = vkQueuePresentKHR(context->queue, &present);
    context->timings.submit = (submitted - start) * 1000;
    context->timings.present = (profile_time() - submitted) * 1000;
    if(result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        context->resized = TRUE;
    } else {
        VK_CHECK(result);
    }
    TracyCZoneEnd(zone);
}

#ifdef TRAFFIC_TEST
b32 gpu_draw_has_samples(
    GpuContext* context, GpuPipelineHandle pipeline, const void* data, u32 size, u32 vertices, u32 instances
) {
    u32 width, height;
    GpuResult status = GPU_RESULT_SKIP;
    for(u32 attempt = 0; attempt < 20 && status == GPU_RESULT_SKIP; attempt++) {
        glfwPollEvents();
        status = gpu_cmd_screen_begin(context, &width, &height, NULL);
    }
    if(status != GPU_RESULT_SUCCESS) {
        fatal("cannot acquire image for GPU assertions");
    }

    VkQueryPoolCreateInfo info = {
        .sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType  = VK_QUERY_TYPE_OCCLUSION,
        .queryCount = 1
    };
    VkQueryPool query;
    VK_CHECK(vkCreateQueryPool(context->device, &info, NULL, &query));
    vkCmdResetQueryPool(context->cmd, query, 0, 1);
    gpu_cmd_begin_rendering(context);
    vkCmdBeginQuery(context->cmd, query, 0, 0);
    gpu_cmd_bind_pipeline(context, pipeline);
    gpu_cmd_push_constants(context, data, size);
    gpu_cmd_draw(context, vertices, instances);
    vkCmdEndQuery(context->cmd, query, 0);
    gpu_cmd_end_rendering(context);
    gpu_cmd_screen_end(context);
    wait_commands(context);

    u32 samples = 0;
    VK_CHECK(vkGetQueryPoolResults(context->device, query, 0, 1, sizeof(samples), &samples, sizeof(samples), 0));
    vkDestroyQueryPool(context->device, query, NULL);
    return samples != 0;
}
#endif

void gpu_cmd_memory_barrier(GpuContext* context) {
    VkMemoryBarrier barrier = {
        .sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
    };
    vkCmdPipelineBarrier(
        context->cmd,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        0,
        1,
        &barrier,
        0,
        NULL,
        0,
        NULL
    );
}

void gpu_cmd_bind_pipeline(GpuContext* context, GpuPipelineHandle id) {
    vkCmdBindPipeline(context->cmd, context->bind_points[id], context->pipelines[id]);
}

void gpu_cmd_push_constants(GpuContext* context, const void* data, u32 size) {
    vkCmdPushConstants(context->cmd, context->layout, VK_SHADER_STAGE_ALL, 0, size, data);
}

void gpu_cmd_draw(GpuContext* context, u32 vertices, u32 instances) {
    vkCmdDraw(context->cmd, vertices, instances, 0, 0);
}

void gpu_cmd_dispatch(GpuContext* context, u32 x, u32 y, u32 z) {
    vkCmdDispatch(context->cmd, x, y, z);
}

void* gpu_get_glfw_window(GpuContext* context) {
    return context->window;
}

b32 gpu_wait_idle(GpuContext* context) {
    return vkDeviceWaitIdle(context->device) == VK_SUCCESS;
}

u32 gpu_get_validation_errors(GpuContext* context) {
    return context->validation_errors;
}

#ifdef TRACY_ENABLE
/* Zones are sequential, never nested. No allocation per frame. */
void gpu_cmd_profile_begin(GpuContext* context, GpuProfileZone zone) {
    if(context->profiler) {
        profile_gpu_begin(context->profiler, context->cmd, zone);
    }
}

void gpu_cmd_profile_end(GpuContext* context) {
    if(context->profiler) {
        profile_gpu_end(context->profiler);
    }
}
#endif

/* ==== ==== ==== ==== ==== ==== ==== ==== ====
    shutdown
   ==== ==== ==== ==== ==== ==== ==== ==== ==== */

void gpu_terminate(GpuContext* context) {
    VK_CHECK(vkDeviceWaitIdle(context->device));
#ifdef TRACY_ENABLE
    if(context->profiler) {
        /* Collect the last submitted frame before releasing query storage. */
        gpu_cmd_offscreen_begin(context);
        gpu_cmd_offscreen_end(context);
        profile_gpu_destroy(context->profiler);
    }
#endif
    destroy_swapchain(context);
    for(u32 i = 0; i < context->pipelines_count; i++) {
        vkDestroyPipeline(context->device, context->pipelines[i], NULL);
    }
    vkDestroyPipelineLayout(context->device, context->layout, NULL);
    if(TRAFFIC_PROFILING) {
        vkDestroyQueryPool(context->device, context->timestamps, NULL);
    }
    vkDestroyBuffer(context->device, context->heap, NULL);
    vkFreeMemory(context->device, context->heap_memory, NULL);
    vkDestroyFence(context->device, context->fence, NULL);
    vkDestroySemaphore(context->device, context->acquired, NULL);
    vkDestroyCommandPool(context->device, context->pool, NULL);
    vkDestroyDevice(context->device, NULL);
    vkDestroySurfaceKHR(context->instance, context->surface, NULL);
    if(context->messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(context->instance, "vkDestroyDebugUtilsMessengerEXT");
        destroy(context->instance, context->messenger, NULL);
    }
    vkDestroyInstance(context->instance, NULL);
    glfwDestroyWindow(context->window);
    glfwTerminate();
    free(context);
}
