cmake_minimum_required(VERSION 3.20)

project(
    FractalScreensaver
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# ------------------------------------------------------------
# GLFW
# ------------------------------------------------------------

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.5.1
    GIT_SHALLOW TRUE
)

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(glfw)

# ------------------------------------------------------------
# GLEW
#
# Carga en tiempo de ejecución las funciones de OpenGL moderno
# (VAO, shaders, ...) que no vienen declaradas en los headers
# del sistema, ni en Windows ni en la mayoría de instalaciones
# de Linux.
# ------------------------------------------------------------

FetchContent_Declare(
    glew
    GIT_REPOSITORY https://github.com/Perlmint/glew-cmake.git
    GIT_TAG glew-cmake-2.3.1
    GIT_SHALLOW TRUE
)

set(glew-cmake_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(glew-cmake_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ONLY_LIBS ON CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(glew)

# ------------------------------------------------------------
# OpenGL
# ------------------------------------------------------------

find_package(OpenGL REQUIRED)

# ------------------------------------------------------------
# Threads
#
# generateMandelbrot() reparte el trabajo entre varios hilos;
# en Linux esto requiere enlazar pthread explícitamente.
# ------------------------------------------------------------

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# ------------------------------------------------------------
# Ejecutable
# ------------------------------------------------------------

add_executable(
    FractalScreensaver

    src/main.cpp

    src/fractal/mandelbrot.cpp
    src/fractal/mandelbrot.hpp
    src/fractal/bigfloat.hpp
    src/fractal/palette.hpp
    src/errorlog.hpp

    src/renderer/renderer.cpp
    src/renderer/renderer.hpp
    src/renderer/overlayfont.hpp
)

# ------------------------------------------------------------
# Includes
# ------------------------------------------------------------

target_include_directories(
    FractalScreensaver
    PRIVATE
        src
)

# ------------------------------------------------------------
# Libraries
# ------------------------------------------------------------

target_link_libraries(
    FractalScreensaver
    PRIVATE
        glfw
        libglew_static
        OpenGL::GL
        Threads::Threads
)