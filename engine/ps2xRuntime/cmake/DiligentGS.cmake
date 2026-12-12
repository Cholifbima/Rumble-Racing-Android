# Shared GPU implementation, with API backends selected by Diligent for the host.
# No samples, tools, extra executables or installation targets are built.
function(ps2x_add_diligent_gs)
    include(FetchContent)
    set(DILIGENT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(DILIGENT_INSTALL_CORE OFF CACHE BOOL "" FORCE)
    set(DILIGENT_NO_ARCHIVER ON CACHE BOOL "" FORCE)
    set(DILIGENT_NO_SUPER_RESOLUTION ON CACHE BOOL "" FORCE)
    set(DILIGENT_NO_WEBGPU ON CACHE BOOL "" FORCE)
    FetchContent_Declare(diligentcore
        GIT_REPOSITORY https://github.com/DiligentGraphics/DiligentCore.git
        GIT_TAG b37336e5aac0c944a6d8f51b9f453ba3813738b5)
    FetchContent_GetProperties(diligentcore)
    if(NOT diligentcore_POPULATED)
        FetchContent_Populate(diligentcore)
    endif()
    # One fence the driver loses (PowerVR GE8320) must not stop all memory from being given back. Applied once.
    set(fences "${CMAKE_CURRENT_SOURCE_DIR}/cmake/diligent-lost-fences.patch")
    find_package(Git REQUIRED)
    execute_process(COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace --reverse --check "${fences}"
        WORKING_DIRECTORY "${diligentcore_SOURCE_DIR}" RESULT_VARIABLE missing OUTPUT_QUIET ERROR_QUIET)
    if(missing)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply --ignore-whitespace "${fences}"
            WORKING_DIRECTORY "${diligentcore_SOURCE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
    add_subdirectory("${diligentcore_SOURCE_DIR}" "${diligentcore_BINARY_DIR}" EXCLUDE_FROM_ALL)
    add_library(ps2_gs_gpu STATIC src/lib/gs/gs_diligent_device.cpp)
    target_include_directories(ps2_gs_gpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_include_directories(ps2_gs_gpu PRIVATE "${diligentcore_SOURCE_DIR}")
    target_compile_features(ps2_gs_gpu PUBLIC cxx_std_20)
    target_compile_definitions(ps2_gs_gpu PUBLIC PS2X_HAS_DILIGENT_GS=1)
    target_link_libraries(ps2_gs_gpu PRIVATE Diligent-Common)
    foreach(api D3D11 D3D12 Vk OpenGL)
        if(TARGET Diligent-GraphicsEngine${api}-static)
            target_link_libraries(ps2_gs_gpu PRIVATE Diligent-GraphicsEngine${api}-static)
            target_compile_definitions(ps2_gs_gpu PRIVATE PS2X_GPU_${api}=1)
        endif()
    endforeach()
endfunction()
