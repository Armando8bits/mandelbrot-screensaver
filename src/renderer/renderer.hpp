#pragma once

#include <cstdint>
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
    void render(float blend = 1.0f);

private:
    unsigned int compileShader(unsigned int type, const char* source);
    unsigned int createProgram();

    int textureWidth_;
    int textureHeight_;

    int previousWidth_;
    int previousHeight_;

    unsigned int texture_;
    unsigned int previousTexture_;
    unsigned int vao_;
    unsigned int vbo_;
    unsigned int shaderProgram_;

    int textureUniformLocation_;
    int previousTextureUniformLocation_;
    int blendUniformLocation_;
};
