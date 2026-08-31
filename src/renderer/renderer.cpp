#include "renderer.hpp"
#include "overlayfont.hpp"

#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include <algorithm>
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

    // Shader mínimo para el overlay de diagnóstico (ver
    // overlayfont.hpp): geometría ya en NDC, sin textura, un solo
    // color plano por draw call (fondo semitransparente, luego
    // texto encima con otro color) — no hace falta más para dibujar
    // rectángulos sólidos.
    const char* OVERLAY_VERTEX_SHADER_SOURCE = R"GLSL(
        #version 330 core

        layout(location = 0) in vec2 aPosition;

        void main()
        {
            gl_Position = vec4(aPosition, 0.0, 1.0);
        }
    )GLSL";

    const char* OVERLAY_FRAGMENT_SHADER_SOURCE = R"GLSL(
        #version 330 core

        out vec4 fragColor;

        uniform vec4 uColor;

        void main()
        {
            fragColor = uColor;
        }
    )GLSL";
}


Renderer::Renderer(int width, int height)
    : textureWidth_(width),
      textureHeight_(height),
      previousWidth_(width),
      previousHeight_(height),
      screenWidth_(width),
      screenHeight_(height),
      texture_(0),
      previousTexture_(0),
      vao_(0),
      vbo_(0),
      shaderProgram_(0),
      textureUniformLocation_(-1),
      previousTextureUniformLocation_(-1),
      blendUniformLocation_(-1),
      zoomFactorUniformLocation_(-1),
      overlayVao_(0),
      overlayVbo_(0),
      overlayShaderProgram_(0),
      overlayColorUniformLocation_(-1)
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

    shaderProgram_ = createProgram(VERTEX_SHADER_SOURCE, FRAGMENT_SHADER_SOURCE);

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


    // --------------------------------------------------------
    // Overlay de diagnóstico (ver drawOverlay): VAO/VBO propio,
    // position-only y de tamaño variable (se resube cada
    // fotograma con glBufferData, GL_DYNAMIC_DRAW) porque el
    // texto cambia todo el tiempo (magnificación y coordenadas).
    // --------------------------------------------------------

    glGenVertexArrays(1, &overlayVao_);
    glBindVertexArray(overlayVao_);

    glGenBuffers(1, &overlayVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);

    glVertexAttribPointer(
        0,
        2,
        GL_FLOAT,
        GL_FALSE,
        2 * sizeof(float),
        reinterpret_cast<void*>(0)
    );

    glEnableVertexAttribArray(0);

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    overlayShaderProgram_ = createProgram(OVERLAY_VERTEX_SHADER_SOURCE, OVERLAY_FRAGMENT_SHADER_SOURCE);

    overlayColorUniformLocation_ = glGetUniformLocation(
        overlayShaderProgram_,
        "uColor"
    );

    // El shader del fractal siempre escribe alpha=1 (una textura
    // GL_RGB no tiene canal alfa propio, texture() la completa en
    // 1.0), así que dejar el blending habilitado todo el tiempo no
    // le cambia nada a ese draw call — evita tener que prenderlo y
    // apagarlo cada fotograma solo para el overlay.
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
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

    if (overlayVbo_ != 0)
    {
        glDeleteBuffers(1, &overlayVbo_);
    }

    if (overlayVao_ != 0)
    {
        glDeleteVertexArrays(1, &overlayVao_);
    }

    if (overlayShaderProgram_ != 0)
    {
        glDeleteProgram(overlayShaderProgram_);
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


unsigned int Renderer::createProgram(const char* vertexSource, const char* fragmentSource)
{
    const unsigned int vertexShader =
        compileShader(GL_VERTEX_SHADER, vertexSource);

    const unsigned int fragmentShader =
        compileShader(GL_FRAGMENT_SHADER, fragmentSource);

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


void Renderer::render(
    float blend,
    float zoomFactor,
    const std::string& overlayLine1,
    const std::string& overlayLine2
)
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

    drawOverlay(overlayLine1, overlayLine2);
}


void Renderer::drawOverlay(const std::string& line1, const std::string& line2)
{
    if (line1.empty() && line2.empty())
    {
        return;
    }

    using namespace overlayfont;

    constexpr float MARGIN_PX = 14.0f;
    constexpr float GLYPH_HEIGHT_PX = 15.0f;
    constexpr float LINE_SPACING_PX = 8.0f;
    constexpr float PADDING_PX = 8.0f;

    // line1 abajo, line2 arriba de esa — ambas ancladas a la
    // esquina inferior izquierda de la pantalla.
    const float line1OriginY = MARGIN_PX;

    const float line2OriginY = line2.empty()
        ? line1OriginY
        : line1OriginY + GLYPH_HEIGHT_PX + LINE_SPACING_PX;

    std::vector<float> textVerticesPixels;

    const float width1 = appendLine(line1, MARGIN_PX, line1OriginY, GLYPH_HEIGHT_PX, textVerticesPixels);
    const float width2 = appendLine(line2, MARGIN_PX, line2OriginY, GLYPH_HEIGHT_PX, textVerticesPixels);

    const float maxWidth = std::max(width1, width2);

    const float topY = (line2.empty() ? line1OriginY : line2OriginY) + GLYPH_HEIGHT_PX;

    std::vector<float> bgVerticesPixels;

    {
        const float x0 = MARGIN_PX - PADDING_PX;
        const float y0 = line1OriginY - PADDING_PX;
        const float x1 = MARGIN_PX + maxWidth + PADDING_PX;
        const float y1 = topY + PADDING_PX;

        const float quad[12] =
        {
            x0, y0,  x1, y0,  x1, y1,
            x0, y0,  x1, y1,  x0, y1
        };

        bgVerticesPixels.insert(bgVerticesPixels.end(), quad, quad + 12);
    }

    // Espacio de píxeles (origen abajo-izquierda, Y hacia arriba,
    // igual convención que overlayfont.hpp) -> NDC: un escalado
    // lineal directo, sin invertir ningún eje.
    const auto toNdc = [this](std::vector<float>& vertices)
    {
        for (size_t i = 0; i + 1 < vertices.size(); i += 2)
        {
            vertices[i] = -1.0f + 2.0f * vertices[i] / static_cast<float>(screenWidth_);
            vertices[i + 1] = -1.0f + 2.0f * vertices[i + 1] / static_cast<float>(screenHeight_);
        }
    };

    toNdc(bgVerticesPixels);
    toNdc(textVerticesPixels);

    glUseProgram(overlayShaderProgram_);
    glBindVertexArray(overlayVao_);
    glBindBuffer(GL_ARRAY_BUFFER, overlayVbo_);

    // Fondo semitransparente: legibilidad sobre cualquier color que
    // tenga el fractal debajo en ese punto.
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<long long>(bgVerticesPixels.size() * sizeof(float)),
        bgVerticesPixels.data(),
        GL_DYNAMIC_DRAW
    );

    glUniform4f(overlayColorUniformLocation_, 0.0f, 0.0f, 0.0f, 0.45f);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<int>(bgVerticesPixels.size() / 2));

    if (!textVerticesPixels.empty())
    {
        glBufferData(
            GL_ARRAY_BUFFER,
            static_cast<long long>(textVerticesPixels.size() * sizeof(float)),
            textVerticesPixels.data(),
            GL_DYNAMIC_DRAW
        );

        glUniform4f(overlayColorUniformLocation_, 0.55f, 0.85f, 1.0f, 0.85f);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<int>(textVerticesPixels.size() / 2));
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glUseProgram(0);
}
