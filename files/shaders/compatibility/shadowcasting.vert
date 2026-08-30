#version 120

#if @opaqueShadowCaster

// local (horizon140): skinned as the other casters are (rigs skinned on the GPU set `skinned`)
uniform bool skinned;

#include "lib/core/skinning.glsl"

void main(void)
{
    // Opaque casters need only clip-space position and user clip-plane distance.
    vec4 vertex = gl_Vertex;
    if (skinned)
        vertex = skinMatrix() * gl_Vertex;
    gl_Position = gl_ModelViewProjectionMatrix * vertex;
    gl_ClipVertex = gl_ModelViewMatrix * vertex;
}

#else

#include "lib/core/vertex.h.glsl"
#include "lib/material/colormodes.glsl"

varying vec2 diffuseMapUV;

varying float alphaPassthrough;

uniform bool useTreeAnim;
uniform bool useDiffuseMapForShadowAlpha = true;
uniform bool alphaTestShadows = true;
uniform float alpha;
uniform float actorFade;
uniform mat4 texMat0;
// Set by rigs skinned on the GPU; the casting programs override their own, so the switch is a uniform.
uniform bool skinned;

#include "lib/core/skinning.glsl"

void main(void)
{
    Material material = getMaterial();

    vec4 vertex = gl_Vertex;
    if (skinned)
        vertex = skinMatrix() * gl_Vertex;

    gl_Position = gl_ModelViewProjectionMatrix * vertex;

    vec4 viewPos = (gl_ModelViewMatrix * vertex);
    gl_ClipVertex = viewPos;

    if (useDiffuseMapForShadowAlpha)
        diffuseMapUV = (texMat0 * gl_MultiTexCoord0).xy;
    else
        diffuseMapUV = vec2(0.0); // Avoid undefined behaviour if running on hardware predating the concept of dynamically uniform expressions
    if (material.vertexColorMode == ColorMode_AmbientAndDiffuse)
        alphaPassthrough = useTreeAnim ? 1.0 : gl_Color.a;
    else
        // This is uniform, so if it's too low, we might be able to put the position/clip vertex outside the view frustum and skip the fragment shader and rasteriser
        alphaPassthrough = material.diffuse.a;

    alphaPassthrough *= actorFade * alpha;
}

#endif
