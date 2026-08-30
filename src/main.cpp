#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "fractal/mandelbrot.hpp"
#include "renderer/renderer.hpp"

namespace
{
    // --------------------------------------------------------
    // Animación
    // --------------------------------------------------------

    constexpr double START_SCALE = 3.2;

    // Fracción de la escala que se recorre en un segundo de
    // reloj; aplicada por segundo (no por fotograma) para no
    // depender de los FPS reales.
    constexpr double ZOOM_SPEED_PER_SECOND = 0.406;   // ~0.985^60

    // Más allá de este nivel de zoom, un double de 64 bits ya
    // no tiene precisión suficiente y la imagen se degrada en
    // bloques/ruido. Reiniciamos el recorrido antes de llegar
    // ahí.
    constexpr double MIN_SCALE = 1e-13;

    constexpr int BASE_ITERATIONS = 150;
    constexpr int MAX_ITERATIONS_CAP = 1500;

    // --------------------------------------------------------
    // Presupuesto de rendimiento
    //
    // maxIterations se fija solo por el nivel de zoom: bajarlo
    // dinámicamente para ganar velocidad hace que píxeles con
    // color real (que habrían escapado un poco más tarde) se
    // corten antes de tiempo y se pinten negros por error. En
    // vez de eso, cuando un fotograma tarda más de la cuenta
    // reducimos la RESOLUCIÓN interna del cálculo (no la
    // precisión del color) y dejamos que la GPU la estire con
    // filtrado bilineal; se nota como una leve pérdida de
    // nitidez, nunca como pérdida de detalle/color.
    // --------------------------------------------------------

    constexpr double TARGET_FRAME_SECONDS = 1.0 / 30.0;
    constexpr double MIN_RENDER_SCALE = 0.35;

    // --------------------------------------------------------
    // Detección de zonas planas
    //
    // Si durante un buen tramo de tiempo real casi no hay
    // píxeles "interesantes" (la cámara quedó sobre una zona
    // interior u exterior sin detalle visible), saltamos al
    // siguiente punto de interés en vez de seguir acercando el
    // zoom a algo que no muestra estructura. Se mide en
    // segundos reales (no en fotogramas) para no depender de
    // los FPS.
    // --------------------------------------------------------

    constexpr double INTERESTING_THRESHOLD = 0.05;
    constexpr double BORING_TIME_LIMIT_SECONDS = 3.0;

    struct Point
    {
        double x;
        double y;
    };

    // Puntos de interés sobre el borde del conjunto. La cámara
    // se centra en uno de ellos desde el primer fotograma (no
    // hay paneo): con START_SCALE de por medio, cualquiera de
    // estos puntos ya muestra el conjunto completo, así que
    // acercar el zoom hacia el mismo punto todo el recorrido es
    // lo que produce el efecto de "zoom hacia un objeto". Se
    // usan en orden para dar variedad a un screensaver que
    // puede pasar horas corriendo sin supervisión.
    constexpr std::array<Point, 4> TARGETS =
    {{
        { -0.743643887037151, 0.131825904205330 },
        { -0.7746806106269039, -0.1374168856037867 },
        { -1.25066, 0.02012 },
        { 0.28693186889504513, 0.014286693904085048 },
    }};

    struct AppState
    {
        bool exitRequested = false;

        bool mousePositionKnown = false;
        double lastMouseX = 0.0;
        double lastMouseY = 0.0;
    };

    void onKey(GLFWwindow* window, int, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onMouseButton(GLFWwindow* window, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onCursorPos(GLFWwindow* window, double x, double y)
    {
        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));

        // La primera llamada solo registra la posición inicial:
        // algunos sistemas "mueven" el cursor al centro al
        // entrar en pantalla completa y eso no debe contar como
        // interacción del usuario.
        if (!state->mousePositionKnown)
        {
            state->lastMouseX = x;
            state->lastMouseY = y;
            state->mousePositionKnown = true;
            return;
        }

        constexpr double MOVEMENT_THRESHOLD = 5.0;

        const double dx = x - state->lastMouseX;
        const double dy = y - state->lastMouseY;

        if (std::sqrt(dx * dx + dy * dy) > MOVEMENT_THRESHOLD)
        {
            state->exitRequested = true;
        }
    }
}

int main(int argc, char** argv)
{
    // --------------------------------------------------------
    // Argumentos al estilo de los screensavers de Windows.
    //
    // No implementamos vista previa incrustada (/p) ni diálogo
    // de configuración (/c); simplemente evitamos abrir una
    // ventana de pantalla completa cuando el sistema los invoca
    // para no interferir con el selector de protectores.
    // --------------------------------------------------------

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg.size() >= 2 && arg[0] == '/' &&
            (arg[1] == 'p' || arg[1] == 'P' ||
             arg[1] == 'c' || arg[1] == 'C'))
        {
            return 0;
        }
    }

    // --------------------------------------------------------
    // Inicializar GLFW
    // --------------------------------------------------------

    if (!glfwInit())
    {
        std::cerr << "Error: no se pudo inicializar GLFW\n";
        return -1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);

    // --------------------------------------------------------
    // Crear ventana
    // --------------------------------------------------------

    GLFWmonitor* monitor = glfwGetPrimaryMonitor();

    const GLFWvidmode* mode = glfwGetVideoMode(monitor);

    if (!mode)
    {
        std::cerr << "Error: no se pudo obtener el monitor\n";
        glfwTerminate();
        return -1;
    }

    GLFWwindow* window = glfwCreateWindow(
        mode->width,
        mode->height,
        "Fractal Screensaver",
        monitor,
        nullptr
    );

    if (!window)
    {
        std::cerr << "Error: no se pudo crear la ventana\n";
        glfwTerminate();
        return -1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // --------------------------------------------------------
    // Cargar funciones de OpenGL
    // --------------------------------------------------------

    glewExperimental = GL_TRUE;

    if (glewInit() != GLEW_OK)
    {
        std::cerr << "Error: no se pudo inicializar GLEW\n";
        glfwDestroyWindow(window);
        glfwTerminate();
        return -1;
    }

    // --------------------------------------------------------
    // Tamaño real del framebuffer
    //
    // En monitores con escalado de Windows (125%/150%/200%),
    // el tamaño en píxeles del framebuffer no coincide con
    // mode->width/height (que está en coordenadas de pantalla).
    // Si el viewport no se ajusta explícitamente al framebuffer
    // real, OpenGL solo dibuja sobre una parte de él y el resto
    // queda con contenido sin inicializar: se ve como si la
    // pantalla estuviera partida en dos mitades inconexas.
    // --------------------------------------------------------

    int framebufferWidth = 0;
    int framebufferHeight = 0;

    glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
    glViewport(0, 0, framebufferWidth, framebufferHeight);

    // --------------------------------------------------------
    // Entrada: cualquier tecla, clic o movimiento de ratón
    // cierra el screensaver.
    // --------------------------------------------------------

    AppState state;

    glfwSetWindowUserPointer(window, &state);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);

    glfwSetKeyCallback(window, onKey);
    glfwSetMouseButtonCallback(window, onMouseButton);
    glfwSetCursorPosCallback(window, onCursorPos);

    // --------------------------------------------------------
    // Fractal y renderer
    // --------------------------------------------------------

    Renderer renderer(framebufferWidth, framebufferHeight);

    double scale = START_SCALE;

    size_t targetIndex = 0;

    double lastTime = glfwGetTime();

    double renderScale = 1.0;
    double boringSeconds = 0.0;

    // --------------------------------------------------------
    // Loop principal
    // --------------------------------------------------------

    while (!glfwWindowShouldClose(window) && !state.exitRequested)
    {
        glfwPollEvents();

        const double now = glfwGetTime();
        const double dt = now - lastTime;
        lastTime = now;

        // --------------------------------------------
        // Animación del zoom (independiente de los FPS)
        //
        // Sin paneo: la cámara está centrada en el punto
        // objetivo desde el primer fotograma, y solo cambia el
        // nivel de zoom. Así nunca queda a medio camino entre
        // dos puntos sin estructura visible cerca.
        // --------------------------------------------

        scale *= std::pow(ZOOM_SPEED_PER_SECOND, dt);

        if (scale < MIN_SCALE || boringSeconds > BORING_TIME_LIMIT_SECONDS)
        {
            targetIndex = (targetIndex + 1) % TARGETS.size();
            scale = START_SCALE;
            renderScale = 1.0;
            boringSeconds = 0.0;
        }

        const Point& target = TARGETS[targetIndex];

        const double centerX = target.x;
        const double centerY = target.y;

        // Cuanto más cerca del borde del fractal estamos, más
        // iteraciones hacen falta para conservar el detalle.
        // Esto nunca se reduce por rendimiento: ver el bloque de
        // "Presupuesto de rendimiento" más arriba.
        const int maxIterations = std::min(
            MAX_ITERATIONS_CAP,
            BASE_ITERATIONS + static_cast<int>(
                40.0 * std::log2(START_SCALE / scale)
            )
        );

        // La resolución interna sí se ajusta dinámicamente: es
        // la palanca de rendimiento que no compromete el color.
        const int renderWidth = std::max(
            1,
            static_cast<int>(framebufferWidth * renderScale)
        );

        const int renderHeight = std::max(
            1,
            static_cast<int>(framebufferHeight * renderScale)
        );

        // --------------------------------------------
        // Calcular fractal y dibujar
        // --------------------------------------------

        const MandelbrotConfig config
        {
            renderWidth,
            renderHeight,
            centerX,
            centerY,
            scale,
            maxIterations
        };

        const double computeStart = glfwGetTime();

        const MandelbrotResult result = generateMandelbrot(config);

        const double computeSeconds = glfwGetTime() - computeStart;

        if (computeSeconds > TARGET_FRAME_SECONDS)
        {
            renderScale = std::max(MIN_RENDER_SCALE, renderScale * 0.9);
        }
        else if (computeSeconds < TARGET_FRAME_SECONDS * 0.5)
        {
            renderScale = std::min(1.0, renderScale * 1.03);
        }

        if (result.interestingFraction < INTERESTING_THRESHOLD)
        {
            boringSeconds += dt;
        }
        else
        {
            boringSeconds = 0.0;
        }

        renderer.updateTexture(renderWidth, renderHeight, result.pixels);
        renderer.render();

        glfwSwapBuffers(window);
    }

    // --------------------------------------------------------
    // Liberar recursos
    // --------------------------------------------------------

    glfwDestroyWindow(window);
    glfwTerminate();

    return 0;
}
