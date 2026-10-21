#version 120

varying vec2 diffuseMapUV;
varying float alphaPassthrough;

uniform mat4 texMat0;
uniform float alpha;
// Set by rigs skinned on the GPU; this program overrides their own, so the switch is a uniform.
uniform bool skinned;

#include "lib/core/skinning.glsl"

#include "lib/core/vertex.h.glsl"
#include "lib/material/vertexcolors.glsl"

void main()
{
    Material material = getMaterial();

    vec4 vertex = gl_Vertex;
    if (skinned)
        vertex = skinMatrix() * gl_Vertex;

    gl_Position = modelToClip(vertex);

    vec4 viewPos = modelToView(vertex);
    gl_ClipVertex = viewPos;

    if (material.vertexColorMode == ColorMode_AmbientAndDiffuse)
        alphaPassthrough = gl_Color.a;
    else
        alphaPassthrough = material.diffuse.a;

    alphaPassthrough *= alpha;

    diffuseMapUV = (texMat0 * gl_MultiTexCoord0).xy;
}
