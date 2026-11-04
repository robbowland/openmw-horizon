#ifndef OPENMW_HEIGHT_SHADOWS_GLSL
#define OPENMW_HEIGHT_SHADOWS_GLSL

// The land's shadows and sky light (MWRender::TerrainHeightShadows), one texture twice as wide as high: on the left
// half the shadows (RGBA: the land's rays for the sun a degree lower and higher, then the land's and objects'), on the
// right the share of the sky each ground texel sees and the ground's height.
#if @shadows_enabled && @heightShadows
uniform sampler2D heightShadowMap;
uniform vec2 heightShadowZRange;
uniform float heightSkyStrength;
varying vec3 passHeightShadowCoord;

bool heightShadowsCover(vec2 uv)
{
    return heightShadowZRange.y > heightShadowZRange.x && all(greaterThanEqual(uv, vec2(0.0)))
        && all(lessThanEqual(uv, vec2(1.0)));
}

// Lit above the highest rays of a sun a degree lower, dark below those of a sun a degree higher; with the objects' as
// `objects` rises from 0 to 1.
float heightShadowing(float objects)
{
    vec2 uv = passHeightShadowCoord.xy;
    if (!heightShadowsCover(uv))
        return 1.0;
    vec4 encoded = texture2D(heightShadowMap, vec2(min(uv.x, 1.0 - 1.0 / 1024.0) * 0.5, uv.y));
    vec2 rays = mix(vec2(heightShadowZRange.x), vec2(heightShadowZRange.y), mix(encoded.rg, encoded.ba, objects));
    // between its vertices the land can sit a little under the filtered grid: keep it lit
    const float bias = 48.0;
    return clamp((passHeightShadowCoord.z + bias - rays.y) / max(rays.x - rays.y, 1.0), 0.0, 1.0);
}

// The share of the sky's light that reaches here: the ground's, rising to all of it 600 units above the ground (roofs,
// canopies).
float heightSkyLight()
{
    vec2 uv = passHeightShadowCoord.xy;
    if (heightSkyStrength <= 0.0 || !heightShadowsCover(uv))
        return 1.0;
    vec2 sky = texture2D(heightShadowMap, vec2(0.5 + max(uv.x, 1.0 / 1024.0) * 0.5, uv.y)).rg;
    float ground = mix(heightShadowZRange.x, heightShadowZRange.y, sky.y);
    float visible = mix(sky.x, 1.0, clamp((passHeightShadowCoord.z - ground) / 600.0, 0.0, 1.0));
    return mix(1.0, visible, heightSkyStrength);
}
#else
float heightShadowing(float objects)
{
    return 1.0;
}

float heightSkyLight()
{
    return 1.0;
}
#endif

#endif
