# Herramientas de medición y diagnóstico (opción FRACTAL_BUILD_TOOLS).
# Ver tools/README.md.

# Sin ventana ni GPU: solo el generador.
add_executable(perf perf/perf.cpp)
target_link_libraries(perf PRIVATE fractal_core)

add_executable(zoom_render zoom_render/zoom_render.cpp)
target_link_libraries(zoom_render PRIVATE fractal_core)
# stb_image_write viene con las fuentes de GLFW.
target_include_directories(zoom_render PRIVATE ${glfw_SOURCE_DIR}/deps)

add_executable(reference_image reference_image/reference_image.cpp)
target_link_libraries(reference_image PRIVATE fractal_core)

# El renderer real en una ventana oculta.
add_executable(
    accum_bench
    accum_bench/accum_bench.cpp
    ${PROJECT_SOURCE_DIR}/src/renderer/renderer.cpp
)
target_link_libraries(accum_bench PRIVATE fractal_core glfw libglew_static OpenGL::GL)

if(WIN32)
    add_executable(screen_capture screen_capture/screen_capture.cpp)
    target_link_libraries(screen_capture PRIVATE d3d11 dxgi user32)

    add_executable(preview_host preview_host/preview_host.cpp)
    target_link_libraries(preview_host PRIVATE user32 gdi32)
endif()
