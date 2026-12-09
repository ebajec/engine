cmake_minimum_required(VERSION 3.27)
set(CMAKE_CXX_STANDARD 20)

project(cgltf)

file(GLOB SOURCES
    "*.c"
    )

add_library(cgltf STATIC ${SOURCES})

target_include_directories(cgltf PUBLIC cgltf)
