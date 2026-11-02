#ifndef LIB_LIGHT_LAMPSHADOWS
#define LIB_LIGHT_LAMPSHADOWS

// Lamp shadows (SceneUtil::MWShadowTechnique, MWRender::LampShadows): indoors each actor is shadowed from its strongest
// lamp. Up to six tiles in one depth atlas (four columns, two rows), each drawn from one lamp; a light of the object's
// light list with a tile has its slot in PointLightShadowSlot, and only that light is dimmed where its tile shadows.
// Compiled in only while lamp shadows run: indoors with [Shadows] indoor lamp shadows (lampShadows 1, in place of the
// cascades) and outdoors at night with [Shadows] outdoor lamp shadows (lampShadows 2, on top of them).

#if @shadows_enabled && @lampShadows

#define LAMP_SHADOW_TILES 6
#define LAMP_SHADOW_COLUMNS 4.0
#define LAMP_SHADOW_ROWS 2.0
#define LAMP_SHADOW_TILE_SIZE 512.0
// world units the receiving point moves along its normal and towards the lamp, against self-shadowing (acne): a tile
// spreads a 512-texel map over all the actors one lamp lights
#define LAMP_SHADOW_NORMAL_OFFSET 4.0
#define LAMP_SHADOW_LIGHT_OFFSET 8.0

uniform sampler2DShadow lampShadowAtlas;
uniform float PointLightShadowSlot[@maxLights];
uniform mat4 lampShadowMatrix[LAMP_SHADOW_TILES];
uniform float lampShadowFloor[LAMP_SHADOW_TILES];

// 1 lit, 0 in the shadow of the light's tile.
float lampShadowVisibility(int lightIndex, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    float slot = PointLightShadowSlot[lightIndex];
    if (slot < 0.0)
        return 1.0;
    int tile = int(slot + 0.5);
    // nothing below the actors' feet (the room under a balcony)
    if ((viewToWorld * vec4(viewPos, 1.0)).z < lampShadowFloor[tile])
        return 1.0;
    vec4 coords = lampShadowMatrix[tile]
        * vec4(viewPos + viewNormal * LAMP_SHADOW_NORMAL_OFFSET + lightDir * LAMP_SHADOW_LIGHT_OFFSET, 1.0);
    if (coords.w <= 0.0)
        return 1.0;
    vec3 p = coords.xyz / coords.w;
    float column = mod(float(tile), LAMP_SHADOW_COLUMNS);
    float row = floor(float(tile) / LAMP_SHADOW_COLUMNS);
    vec2 cellSize = vec2(1.0 / LAMP_SHADOW_COLUMNS, 1.0 / LAMP_SHADOW_ROWS);
    vec2 cellMin = vec2(column, row) * cellSize;
    vec2 texel = vec2(1.0 / (LAMP_SHADOW_COLUMNS * LAMP_SHADOW_TILE_SIZE), 1.0 / (LAMP_SHADOW_ROWS * LAMP_SHADOW_TILE_SIZE));
    // beyond the tile (outside its view, or past its far plane) the lamp shadows nothing; the filter's taps stay
    // inside the cell
    if (p.z >= 1.0 || any(lessThan(p.xy, cellMin + texel * 1.5)) || any(greaterThan(p.xy, cellMin + cellSize - texel * 1.5)))
        return 1.0;
    float shadow = shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(-0.5, -0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(0.5, -0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(-0.5, 0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(0.5, 0.5), p.z)).r;
    return shadow * 0.25;
}

#endif

#endif
