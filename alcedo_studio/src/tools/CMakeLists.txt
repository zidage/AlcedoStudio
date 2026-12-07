# Runs from the install tree, with the same OpenCL registry as the product.
if(ALCEDO_OPENCL_ENABLED OR ALCEDO_METAL_ENABLED OR ALCEDO_VULKAN_ENABLED)
    qt_add_executable(alcedo_gpu_check gpu_kernel_check.cpp)
    # All packaged executables share one build-tree DLL directory. CMake's
    # dependency scan must see one path for each DLL, as it does after install.
    set_target_properties(alcedo_gpu_check PROPERTIES
        OUTPUT_NAME "alcedo-gpu-check"
        RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}")
    target_include_directories(alcedo_gpu_check PRIVATE "${ALCEDO_INCLUDE_ROOT}")
    target_link_libraries(alcedo_gpu_check PRIVATE Qt6::Core)
    if(ALCEDO_OPENCL_ENABLED)
        target_link_libraries(alcedo_gpu_check PRIVATE OpenClProgramLibrary)
        target_compile_definitions(alcedo_gpu_check PRIVATE
            ALCEDO_OPENCL_SHADER_SOURCE_ROOT="${ALCEDO_SRC_ROOT}")
    endif()
    if(ALCEDO_VULKAN_ENABLED)
        # --vulkan reads the build kernel folder when no packaged folder exists. It renders the
        # built-in Bayer image of the Vulkan start check through the Develop pass (#1302).
        target_sources(alcedo_gpu_check PRIVATE vulkan_develop_check.cpp vulkan_develop_check.hpp)
        target_link_libraries(alcedo_gpu_check PRIVATE
            VulkanContext EditRuntimeVulkanPasses EditInput EditGraph)
        add_dependencies(alcedo_gpu_check AlcedoVulkanKernels)
        # The Vulkan start check of the application runs this program from the folder of
        # alcedo_main, so a build of the application builds it too.
        if(TARGET alcedo_main)
            add_dependencies(alcedo_main alcedo_gpu_check)
        endif()
    endif()
    if(ALCEDO_METAL_ENABLED)
        target_link_libraries(alcedo_gpu_check PRIVATE MetalContext alcedo::metal_cpp)
    endif()
    alcedo_copy_linked_runtime_dlls(alcedo_gpu_check)
endif()

# Creates each catalog pipeline on a device that VulkanContext cannot use for a render: the null
# devices of the AMD Windows driver and of Mesa (scripts/gpu_driver_check/vulkan_driver_check.py).
# A developer tool; it is not installed.
if(ALCEDO_VULKAN_ENABLED)
    add_executable(alcedo_vulkan_pipeline_probe vulkan_pipeline_probe.cpp)
    set_target_properties(alcedo_vulkan_pipeline_probe PROPERTIES
        OUTPUT_NAME "alcedo-vulkan-pipeline-probe"
        RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}"
        EXCLUDE_FROM_ALL TRUE)
    target_include_directories(alcedo_vulkan_pipeline_probe PRIVATE "${ALCEDO_INCLUDE_ROOT}")
    target_link_libraries(alcedo_vulkan_pipeline_probe PRIVATE VulkanContext volk::volk)
    add_dependencies(alcedo_vulkan_pipeline_probe AlcedoVulkanKernels)
    alcedo_copy_linked_runtime_dlls(alcedo_vulkan_pipeline_probe)
endif()
