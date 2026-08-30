#version 120

#if @opaqueShadowCaster

// local (horizon140): the caster's floor height still goes to the colour target when there is one (the lamp atlas)
uniform float shadowCasterFloor;

void main()
{
    // No alpha or material work: depth, and the floor height for indoor shadow occlusion.
    gl_FragData[0] = vec4(shadowCasterFloor, 1.0, 1.0, 1.0);
}

#else

#if @useGPUShader4
    #extension GL_EXT_gpu_shader4: require
#endif

uniform sampler2D diffuseMap;
varying vec2 diffuseMapUV;

varying float alphaPassthrough;

uniform bool useDiffuseMapForShadowAlpha;
uniform bool alphaTestShadows;
uniform float alphaRef;
// The caster's floor height, for indoor shadow occlusion (MWShadowTechnique; the colour target holds it, when there is one)
uniform float shadowCasterFloor;

#include "lib/material/alpha.glsl"

void main()
{
    gl_FragData[0].rgb = vec3(shadowCasterFloor, 1.0, 1.0);
    if (useDiffuseMapForShadowAlpha)
        gl_FragData[0].a = texture2D(diffuseMap, diffuseMapUV).a * alphaPassthrough;
    else
        gl_FragData[0].a = alphaPassthrough;

    gl_FragData[0].a = alphaTest(gl_FragData[0].a, alphaRef);

    // Prevent translucent things casting shadow (including the player using an invisibility effect).
    // This replaces alpha blending, which obviously doesn't work with depth buffers
    if (alphaTestShadows && gl_FragData[0].a <= 0.5)
        discard;
}

#endif
