#pragma once

#include <cstdint>
#include <string>
#include <vector>

class Renderer
{
public:
    Renderer(int width, int height);
    ~Renderer();

    // No permitimos copias porque Renderer administra recursos de OpenGL.
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Actualiza la textura con los píxeles del fractal. width
    // y height pueden ser menores que los usados al construir
    // el Renderer (resolución interna reducida por rendimiento);
    // el quad de pantalla completa la estira con filtrado
    // bilineal sin cambios adicionales.
    void updateTexture(int width, int height, const std::vector<uint8_t>& pixels);

    // Congela la textura actual (la última imagen dibujada) como
    // "textura anterior" para el crossfade. Se llama justo antes
    // de reemplazar la textura actual por la del nuevo objetivo,
    // para que render() pueda disolver entre ambas en vez de
    // saltar de una a otra en un solo fotograma.
    void beginTransition();

    // Dibuja la textura en pantalla. blend = 1.0 muestra solo la
    // textura actual (caso normal); valores menores mezclan con
    // la textura congelada por beginTransition(), usado durante
    // el crossfade al cambiar de objetivo.
    //
    // zoomFactor >= 1.0 acerca digitalmente la textura actual
    // (recorta hacia el centro y estira) en vez de mostrarla tal
    // cual: el cálculo del fractal corre en un hilo de fondo (ver
    // FractalWorker en main.cpp) y puede quedar unos fotogramas
    // atrás de la animación real del zoom en los momentos más
    // caros. Mientras se espera el próximo resultado real, este
    // zoom aproximado disimula esa espera continuando el
    // movimiento en vez de dejar la imagen congelada y saltar de
    // golpe cuando por fin llega el fotograma nuevo.
    //
    // overlayLine1/overlayLine2: si no están vacías, se dibujan
    // como un HUD mínimo en la esquina inferior izquierda (ver
    // overlayfont.hpp) — magnificación actual y coordenadas del
    // centro, pensado para un público con formación técnica que
    // quiera saber "qué tan profundo" y "dónde" está la cámara.
    // Vacío = no dibuja nada.
    //
    // previousZoomFactor: lo mismo que zoomFactor para la textura
    // congelada. En el cambio de una minicopia al conjunto entero
    // (ver main.cpp) el crossfade dura más y la imagen congelada
    // tiene que seguir acercándose con la cámara; en los reinicios
    // queda en 1.0 (quieta).
    void render(
        float blend = 1.0f,
        float zoomFactor = 1.0f,
        const std::string& overlayLine1 = "",
        const std::string& overlayLine2 = "",
        float previousZoomFactor = 1.0f
    );

private:
    unsigned int compileShader(unsigned int type, const char* source);
    unsigned int createProgram(const char* vertexSource, const char* fragmentSource);
    void drawOverlay(const std::string& line1, const std::string& line2);

    int textureWidth_;
    int textureHeight_;

    int previousWidth_;
    int previousHeight_;

    // Resolución real de la ventana/framebuffer, fija desde la
    // construcción: a diferencia de textureWidth_/textureHeight_
    // (la resolución INTERNA del fractal, que baja dinámicamente
    // bajo presión de rendimiento, ver renderScale en main.cpp),
    // esto es lo que hace falta para posicionar el overlay en
    // espacio de pantalla sin que se mueva o reescale con esos
    // cambios.
    int screenWidth_;
    int screenHeight_;

    unsigned int texture_;
    unsigned int previousTexture_;
    unsigned int vao_;
    unsigned int vbo_;
    unsigned int shaderProgram_;

    int textureUniformLocation_;
    int previousTextureUniformLocation_;
    int blendUniformLocation_;
    int zoomFactorUniformLocation_;
    int previousZoomFactorUniformLocation_;

    unsigned int overlayVao_;
    unsigned int overlayVbo_;
    unsigned int overlayShaderProgram_;
    int overlayColorUniformLocation_;
};
