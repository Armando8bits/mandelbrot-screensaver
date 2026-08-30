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

    // Dibuja la textura en pantalla.
    void render();

private:
    unsigned int compileShader(unsigned int type, const char* source);
    unsigned int createProgram();

    int textureWidth_;
    int textureHeight_;

    unsigned int texture_;
    unsigned int vao_;
    unsigned int vbo_;
    unsigned int shaderProgram_;

    int textureUniformLocation_;
};
