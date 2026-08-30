#version 330 core

in vec2 vTexCoord;

out vec4 fragColor;

uniform sampler2D uFractalTexture;

void main()
{
    fragColor = texture(uFractalTexture, vTexCoord);
}
