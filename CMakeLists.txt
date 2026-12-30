cmake_minimum_required(VERSION 3.20)

project(
    FractalScreensaver
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Biblioteca de C++ de MSVC dentro del ejecutable (/MT en vez de
# /MD), también en GLFW y GLEW: el protector instalado no depende
# del "Visual C++ Redistributable", así que funciona en una PC sin
# Visual Studio ni ese paquete. Tiene que ir antes de crear
# cualquier objetivo.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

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
set(USE_MSVC_RUNTIME_LIBRARY_DLL OFF CACHE BOOL "" FORCE)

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
    src/settings.cpp
    src/settings.hpp

    src/fractal/mandelbrot.cpp
    src/fractal/mandelbrot.hpp
    src/fractal/bigfloat.hpp
    src/fractal/palette.hpp
    src/errorlog.hpp

    src/renderer/renderer.cpp
    src/renderer/renderer.hpp
    src/renderer/overlayfont.hpp
)

# Subsistema Windows: sin esto Windows abre una ventana de consola
# junto al protector (también en la vista previa del selector).
# main() sigue siendo el punto de entrada. Sin consola, los errores
# al arrancar se avisan con una ventana de mensaje (ver showError en
# main.cpp).
if(WIN32)
    set_target_properties(FractalScreensaver PROPERTIES WIN32_EXECUTABLE ON)

    if(MSVC)
        target_link_options(FractalScreensaver PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()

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

if(WIN32)
    # Registro (configuración) y controles de la ventana de
    # configuración (ver src/settings.cpp).
    target_link_libraries(FractalScreensaver PRIVATE advapi32 comctl32)
endif()

# Fuentes en UTF-8: los textos de la ventana de configuración son
# cadenas anchas (L"...") con tildes, que MSVC sin esto leería en la
# página de códigos del sistema.
if(MSVC)
    target_compile_options(FractalScreensaver PRIVATE /utf-8)
endif()

# ------------------------------------------------------------
# Compilación de diagnóstico
#
# Con -DFRACTAL_DIAG=ON el protector escribe cada 60 cuadros una
# línea DIAG en fractal_screensaver_error.log (profundidad,
# resolución relativa, iteraciones, peor cuadro) y acepta la
# variable de entorno FRACTAL_DIAG_ORDER para fijar el orden de
# visita. Sirve para comparar dos versiones en el monitor
# (tools/scripts/run_ab.ps1). Apagada por defecto.
# ------------------------------------------------------------

option(FRACTAL_DIAG "Registro DIAG y orden de visita fijo" OFF)

if(FRACTAL_DIAG)
    target_compile_definitions(FractalScreensaver PRIVATE FRACTAL_DIAG)
endif()

# ------------------------------------------------------------
# Pruebas y herramientas
#
# Apagadas por defecto: la compilación normal solo produce el
# protector. fractal_core es el generador solo, sin ventana.
# ------------------------------------------------------------

option(FRACTAL_BUILD_TESTS "Compilar las pruebas (ctest)" OFF)
option(FRACTAL_BUILD_TOOLS "Compilar las herramientas de tools/" OFF)

if(FRACTAL_BUILD_TESTS OR FRACTAL_BUILD_TOOLS)
    add_library(fractal_core STATIC src/fractal/mandelbrot.cpp)
    target_include_directories(fractal_core PUBLIC src)
    target_link_libraries(fractal_core PUBLIC Threads::Threads)
endif()

if(FRACTAL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(FRACTAL_BUILD_TOOLS)
    add_subdirectory(tools)
endif()
