#include "renderer.hpp"

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include <array>
#include <stdexcept>
#include <string>


namespace
{
    // ------------------------------------------------------------
    // Shaders
    //
    // Se incrustan como literales para que el ejecutable no
    // dependa de encontrar los archivos .vert/.frag en tiempo de
    // ejecución (un screensaver puede ser lanzado por el sistema
    // operativo desde cualquier directorio de trabajo). El
    // contenido coincide con shaders/fractal.vert y
    // shaders/fractal.frag, que se mantienen como referencia.
    // ------------------------------------------------------------

    const char* VERTEX_SHADER_SOURCE = R"GLSL(
        #version 330 core

        layout(location = 0) in vec2 aPosition;
        layout(location = 1) in vec2 aTexCoord;

        out vec2 vTexCoord;

        void main()
        {
            vTexCoord = aTexCoord;
            gl_Position = vec4(aPosition, 0.0, 1.0);
        }
    )GLSL";

    const char* FRAGMENT_SHADER_SOURCE = R"GLSL(
        #version 330 core

        in vec2 vTexCoord;

        out vec4 fragColor;

        uniform sampler2D uFractalTexture;
        uniform sampler2D uPreviousTexture;
        uniform float uBlend;
        uniform float uZoomFactor;

        // Promedio 3x3 mezclado al 50% con el píxel sin difuminar:
        // el color por iteraciones puede cambiar bruscamente entre
        // píxeles vecinos cerca del borde del fractal (es una zona
        // caóticamente sensible por naturaleza), lo que se veía
        // como puntos sueltos de colores distintos en vez de una
        // forma reconocible. Mezclar en vez de reemplazar del todo
        // amortigua esos saltos sin comerse el contorno de las
        // estructuras (un promedio 3x3 completo difuminaba también
        // los bordes nítidos, no solo el ruido de color). No toca
        // el cálculo del fractal, solo el resultado en pantalla.
        vec4 blurredSample(sampler2D tex, vec2 uv)
        {
            vec2 texel = 1.0 / vec2(textureSize(tex, 0));

            vec4 sharp = texture(tex, uv);
            vec4 sum = vec4(0.0);

            for (int oy = -1; oy <= 1; ++oy)
            {
                for (int ox = -1; ox <= 1; ++ox)
                {
                    sum += texture(tex, uv + vec2(float(ox), float(oy)) * texel);
                }
            }

            vec4 blurred = sum / 9.0;

            return mix(sharp, blurred, 0.5);
        }

        // Acerca digitalmente hacia el centro: recorta una región
        // más chica de la textura (dividiendo por zoomFactor) y la
        // estira a pantalla completa. Con zoomFactor = 1.0 es la
        // identidad. Nunca sale de los bordes de la textura porque
        // zoomFactor >= 1.0 siempre reduce la región muestreada.
        vec2 digitalZoomUv(vec2 uv, float zoomFactor)
        {
            return (uv - vec2(0.5)) / zoomFactor + vec2(0.5);
        }

        void main()
        {
            vec4 current = blurredSample(
                uFractalTexture,
                digitalZoomUv(vTexCoord, uZoomFactor)
            );

            vec4 previous = blurredSample(uPreviousTexture, vTexCoord);
            fragColor = mix(previous, current, uBlend);
        }
    )GLSL";
}


Renderer::Renderer(int width, int height)
    : textureWidth_(width),
      textureHeight_(height),
      previousWidth_(width),
      previousHeight_(height),
      texture_(0),
      previousTexture_(0),
      vao_(0),
      vbo_(0),
      shaderProgram_(0),
      textureUniformLocation_(-1),
      previousTextureUniformLocation_(-1),
      blendUniformLocation_(-1),
      zoomFactorUniformLocation_(-1)
{
    // --------------------------------------------------------
    // Crear texturas OpenGL
    //
    // texture_ es la textura "actual", reemplazada cada
    // fotograma por updateTexture(). previousTexture_ solo se
    // actualiza en beginTransition(), cuando congela una copia
    // de texture_ justo antes de que esta cambie de objetivo:
    // es lo que permite disolver (crossfade) entre la vista
    // anterior y la nueva en vez de saltar de una a otra.
    // --------------------------------------------------------

    // El buffer de píxeles es RGB empaquetado (3 bytes/píxel, sin
    // relleno de fila). El alineamiento por defecto de OpenGL es
    // de 4 bytes: si el ancho de la textura no es múltiplo de 4,
    // cada fila se interpretaría con un desfase acumulado,
    // produciendo un cizallamiento (shear) diagonal en la imagen.
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    for (unsigned int* tex : { &texture_, &previousTexture_ })
    {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_MIN_FILTER,
            GL_LINEAR
        );

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_MAG_FILTER,
            GL_LINEAR
        );

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_WRAP_S,
            GL_CLAMP_TO_EDGE
        );

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_WRAP_T,
            GL_CLAMP_TO_EDGE
        );

        // Reservamos espacio para la textura.
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGB8,
            width,
            height,
            0,
            GL_RGB,
            GL_UNSIGNED_BYTE,
            nullptr
        );
    }

    glBindTexture(GL_TEXTURE_2D, 0);


    // --------------------------------------------------------
    // Quad que ocupa toda la pantalla
    // --------------------------------------------------------

    const float vertices[] =
    {
        // posición      // coordenadas de textura

        -1.0f, -1.0f,     0.0f, 0.0f,
         1.0f, -1.0f,     1.0f, 0.0f,
         1.0f,  1.0f,     1.0f, 1.0f,

        -1.0f, -1.0f,     0.0f, 0.0f,
         1.0f,  1.0f,     1.0f, 1.0f,
        -1.0f,  1.0f,     0.0f, 1.0f
    };


    // --------------------------------------------------------
    // VAO
    // --------------------------------------------------------

    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);


    // --------------------------------------------------------
    // VBO
    // --------------------------------------------------------

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);

    glBufferData(
        GL_ARRAY_BUFFER,
        sizeof(vertices),
        vertices,
        GL_STATIC_DRAW
    );


    // --------------------------------------------------------
    // Posición
    // --------------------------------------------------------

    glVertexAttribPointer(
        0,
        2,
        GL_FLOAT,
        GL_FALSE,
        4 * sizeof(float),
        reinterpret_cast<void*>(0)
    );

    glEnableVertexAttribArray(0);


    // --------------------------------------------------------
    // Coordenadas UV
    // --------------------------------------------------------

    glVertexAttribPointer(
        1,
        2,
        GL_FLOAT,
        GL_FALSE,
        4 * sizeof(float),
        reinterpret_cast<void*>(
            2 * sizeof(float)
        )
    );

    glEnableVertexAttribArray(1);


    // --------------------------------------------------------
    // Limpiar estado
    // --------------------------------------------------------

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);


    // --------------------------------------------------------
    // Shader program
    //
    // Un contexto OpenGL 3.3 core no tiene pipeline de función
    // fija: sin un programa de shaders la textura nunca se
    // dibuja, así que esto no es opcional.
    // --------------------------------------------------------

    shaderProgram_ = createProgram();

    textureUniformLocation_ = glGetUniformLocation(
        shaderProgram_,
        "uFractalTexture"
    );

    previousTextureUniformLocation_ = glGetUniformLocation(
        shaderProgram_,
        "uPreviousTexture"
    );

    blendUniformLocation_ = glGetUniformLocation(
        shaderProgram_,
        "uBlend"
    );

    zoomFactorUniformLocation_ = glGetUniformLocation(
        shaderProgram_,
        "uZoomFactor"
    );
}


Renderer::~Renderer()
{
    if (vbo_ != 0)
    {
        glDeleteBuffers(1, &vbo_);
    }

    if (vao_ != 0)
    {
        glDeleteVertexArrays(1, &vao_);
    }

    if (texture_ != 0)
    {
        glDeleteTextures(1, &texture_);
    }

    if (previousTexture_ != 0)
    {
        glDeleteTextures(1, &previousTexture_);
    }

    if (shaderProgram_ != 0)
    {
        glDeleteProgram(shaderProgram_);
    }
}


unsigned int Renderer::compileShader(unsigned int type, const char* source)
{
    const unsigned int shader = glCreateShader(type);

    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    int success = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);

    if (!success)
    {
        std::array<char, 1024> log{};
        glGetShaderInfoLog(shader, static_cast<int>(log.size()), nullptr, log.data());

        glDeleteShader(shader);

        throw std::runtime_error(
            std::string("Error al compilar shader: ") + log.data()
        );
    }

    return shader;
}


unsigned int Renderer::createProgram()
{
    const unsigned int vertexShader =
        compileShader(GL_VERTEX_SHADER, VERTEX_SHADER_SOURCE);

    const unsigned int fragmentShader =
        compileShader(GL_FRAGMENT_SHADER, FRAGMENT_SHADER_SOURCE);

    const unsigned int program = glCreateProgram();

    glAttachShader(program, vertexShader);
    glAttachShader(program, fragmentShader);
    glLinkProgram(program);

    int success = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &success);

    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);

    if (!success)
    {
        std::array<char, 1024> log{};
        glGetProgramInfoLog(program, static_cast<int>(log.size()), nullptr, log.data());

        glDeleteProgram(program);

        throw std::runtime_error(
            std::string("Error al enlazar el programa de shaders: ") + log.data()
        );
    }

    return program;
}


void Renderer::updateTexture(
    int width,
    int height,
    const std::vector<uint8_t>& pixels
)
{
    if (pixels.size() !=
        static_cast<size_t>(width) * height * 3)
    {
        throw std::runtime_error(
            "Tamaño incorrecto del buffer de píxeles."
        );
    }

    glBindTexture(GL_TEXTURE_2D, texture_);

    if (width != textureWidth_ || height != textureHeight_)
    {
        // La resolución interna cambió (escalado dinámico por
        // rendimiento): hay que reservar de nuevo el
        // almacenamiento de la textura con el nuevo tamaño.
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGB8,
            width,
            height,
            0,
            GL_RGB,
            GL_UNSIGNED_BYTE,
            pixels.data()
        );

        textureWidth_ = width;
        textureHeight_ = height;
    }
    else
    {
        glTexSubImage2D(
            GL_TEXTURE_2D,
            0,
            0,
            0,
            width,
            height,
            GL_RGB,
            GL_UNSIGNED_BYTE,
            pixels.data()
        );
    }

    glBindTexture(GL_TEXTURE_2D, 0);
}


void Renderer::beginTransition()
{
    // previousTexture_ debe tener el mismo tamaño que texture_
    // para que el blit sea una copia directa sin reescalado.
    if (previousWidth_ != textureWidth_ || previousHeight_ != textureHeight_)
    {
        glBindTexture(GL_TEXTURE_2D, previousTexture_);

        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGB8,
            textureWidth_,
            textureHeight_,
            0,
            GL_RGB,
            GL_UNSIGNED_BYTE,
            nullptr
        );

        glBindTexture(GL_TEXTURE_2D, 0);

        previousWidth_ = textureWidth_;
        previousHeight_ = textureHeight_;
    }

    // Copiamos texture_ -> previousTexture_ por la GPU (framebuffer
    // blit, disponible desde GL 3.0 core) en vez de leer los
    // píxeles a CPU y volver a subirlos: es la misma operación,
    // sin el costo de un roundtrip por el bus.
    unsigned int readFbo = 0;
    unsigned int drawFbo = 0;

    glGenFramebuffers(1, &readFbo);
    glGenFramebuffers(1, &drawFbo);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
    glFramebufferTexture2D(
        GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture_, 0
    );

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFbo);
    glFramebufferTexture2D(
        GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, previousTexture_, 0
    );

    glBlitFramebuffer(
        0, 0, textureWidth_, textureHeight_,
        0, 0, previousWidth_, previousHeight_,
        GL_COLOR_BUFFER_BIT,
        GL_NEAREST
    );

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);

    glDeleteFramebuffers(1, &readFbo);
    glDeleteFramebuffers(1, &drawFbo);
}


void Renderer::render(float blend, float zoomFactor)
{
    // --------------------------------------------------------
    // Limpiar pantalla
    // --------------------------------------------------------

    glClearColor(
        0.0f,
        0.0f,
        0.0f,
        1.0f
    );

    glClear(GL_COLOR_BUFFER_BIT);


    // --------------------------------------------------------
    // Activar shader y texturas
    //
    // blend < 1.0 mezcla con previousTexture_ (ver beginTransition):
    // así el salto de objetivo se disuelve en vez de saltar de
    // golpe. En el caso normal (blend = 1.0) previousTexture_ no
    // aporta nada a la mezcla.
    // --------------------------------------------------------

    glUseProgram(shaderProgram_);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glUniform1i(textureUniformLocation_, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, previousTexture_);
    glUniform1i(previousTextureUniformLocation_, 1);

    glUniform1f(blendUniformLocation_, blend);
    glUniform1f(zoomFactorUniformLocation_, zoomFactor);


    // --------------------------------------------------------
    // Dibujar quad
    // --------------------------------------------------------

    glBindVertexArray(vao_);

    glDrawArrays(
        GL_TRIANGLES,
        0,
        6
    );

    glBindVertexArray(0);


    // --------------------------------------------------------
    // Limpiar
    // --------------------------------------------------------

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);

    glUseProgram(0);
}
