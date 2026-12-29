cmake_minimum_required(VERSION 3.27)
set(CMAKE_CXX_STANDARD 20)

include(warnings)

file(GLOB SOURCES
	"./*.cpp"
)

target_sources(ev2-engine PRIVATE 
	${SOURCES}
)

target_link_libraries(ev2-engine 
	PUBLIC 
		glad
		OpenGL::GL
		Vulkan::Vulkan
	PRIVATE
		vulkan_memory_allocator
		robin_hood
)

# yaml_to_vk.cpp is generated but checked in, so this is not part of the build.
# Run it by hand after changing the script.
find_package(Python3 COMPONENTS Interpreter QUIET)
find_file(EV2_VK_REGISTRY vk.xml
	HINTS "${Vulkan_INCLUDE_DIR}/../share/vulkan/registry"
	PATHS /usr/share/vulkan/registry
)
if(Python3_FOUND AND EV2_VK_REGISTRY)
	add_custom_target(generate_yaml_to_vk
		COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../scripts/gen_yaml_to_vk.py"
			-r "${EV2_VK_REGISTRY}"
			-o "${CMAKE_CURRENT_SOURCE_DIR}/yaml_to_vk.cpp"
		VERBATIM
	)
endif()
