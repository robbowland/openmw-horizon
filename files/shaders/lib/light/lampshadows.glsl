#ifndef LIB_LIGHT_LAMPSHADOWS
#define LIB_LIGHT_LAMPSHADOWS

// Lamp shadows (SceneUtil::MWShadowTechnique, MWRender::LampShadows): indoors each actor is shadowed from its strongest
// lamp. Up to six tiles in one depth atlas (four columns, two rows), each drawn from one lamp; a light of the object's
// light list with a tile has it in PointLightLampSlots, and only that light is dimmed where its tile shadows.
// Compiled in only while lamp shadows run: indoors with [Shadows] indoor lamp shadows (lampShadows 1, in place of the
// cascades) and outdoors at night with [Shadows] outdoor lamp shadows (lampShadows 2, on top of them).
// Static lamp shadows ([Shadows] indoor / outdoor lamp static shadows: lampStaticShadows): the lamps near the player also
// have six depth maps of the world round them (a cube, one face per axis direction, in a second atlas), and a light with
// a static slot in PointLightLampSlots does not reach what they hide.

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
// each light's tile and static slot: (static slot + 1) x 8 + (tile + 1), 0 for neither (SceneUtil::LightManager)
uniform float PointLightLampSlots[@maxLights];
uniform mat4 lampShadowMatrix[LAMP_SHADOW_TILES];
uniform float lampShadowFloor[LAMP_SHADOW_TILES];

// 1 lit, 0 in the shadow of the light's tile.
float lampTileVisibility(int lightIndex, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    float slots = PointLightLampSlots[lightIndex];
    float slot = slots - 8.0 * floor(slots / 8.0 + 0.01) - 1.0;
    if (slot < -0.5)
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
#if @lampShadows == 2
    // outdoors, where lamps light far more of the screen: one tap (the linear filter's 2x2 PCF)
    return shadow2D(lampShadowAtlas, vec3(p.xy, p.z)).r;
#else
    float shadow = shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(-0.5, -0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(0.5, -0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(-0.5, 0.5), p.z)).r
        + shadow2D(lampShadowAtlas, vec3(p.xy + texel * vec2(0.5, 0.5), p.z)).r;
    return shadow * 0.25;
#endif
}

#if @lampStaticShadows

#define LAMP_STATIC_SLOTS 42
#define LAMP_STATIC_COLUMNS 16.0
#define LAMP_STATIC_ROWS 16.0
#define LAMP_STATIC_FACE_SIZE 256.0
// texels drawn beyond each face's 90 degrees, and the near plane (MWShadowTechnique::sLampStatic*)
#define LAMP_STATIC_BORDER 2.0
#define LAMP_STATIC_NEAR 16.0

uniform sampler2DShadow lampStaticAtlas;
// each slot's lamp (where its maps were drawn) and their far plane; w 0 while the slot has no complete maps
uniform vec4 lampStaticLight[LAMP_STATIC_SLOTS];

// 1 lit, 0 where the world hides the point from the light.
float lampStaticVisibility(int lightIndex, vec3 viewPos, vec3 viewNormal, mat4 viewToWorld)
{
    float slotValue = floor(PointLightLampSlots[lightIndex] / 8.0 + 0.01) - 1.0;
    if (slotValue < -0.5)
        return 1.0;
    int slot = int(slotValue + 0.5);
    vec4 lamp = lampStaticLight[slot];
    if (lamp.w <= 0.0)
        return 1.0;
    vec3 toPoint = (viewToWorld * vec4(viewPos, 1.0)).xyz - lamp.xyz;
    float tanHalf = LAMP_STATIC_FACE_SIZE / (LAMP_STATIC_FACE_SIZE - 2.0 * LAMP_STATIC_BORDER);
    // a texel's width at this distance; the point moves that far off its surface, and towards the lamp (acne)
    vec3 a = abs(toPoint);
    float texelWorld = 2.0 * tanHalf * max(a.x, max(a.y, a.z)) / LAMP_STATIC_FACE_SIZE;
    toPoint += normalize(mat3(viewToWorld) * viewNormal) * (1.5 * texelWorld);
    a = abs(toPoint);
    // the face along the major axis and the point's place on it (MWShadowTechnique's face views)
    float face;
    float d;
    vec2 xy;
    if (a.x >= a.y && a.x >= a.z)
    {
        if (toPoint.x > 0.0) { face = 0.0; d = toPoint.x; xy = vec2(-toPoint.y, toPoint.z); }
        else { face = 1.0; d = -toPoint.x; xy = vec2(toPoint.y, toPoint.z); }
    }
    else if (a.y >= a.z)
    {
        if (toPoint.y > 0.0) { face = 2.0; d = toPoint.y; xy = vec2(toPoint.x, toPoint.z); }
        else { face = 3.0; d = -toPoint.y; xy = vec2(-toPoint.x, toPoint.z); }
    }
    else
    {
        if (toPoint.z > 0.0) { face = 4.0; d = toPoint.z; xy = vec2(-toPoint.x, toPoint.y); }
        else { face = 5.0; d = -toPoint.z; xy = vec2(toPoint.x, toPoint.y); }
    }
    float farPlane = lamp.w;
    if (d <= LAMP_STATIC_NEAR || d >= farPlane)
        return 1.0;
    vec2 local = 0.5 + 0.5 * xy / (d * tanHalf);
    float index = float(slot) * 6.0 + face;
    vec2 cell = vec2(mod(index, LAMP_STATIC_COLUMNS), floor(index / LAMP_STATIC_COLUMNS));
    vec2 uv = (cell + local) / vec2(LAMP_STATIC_COLUMNS, LAMP_STATIC_ROWS);
    // the window depth of this distance in the face's perspective projection, a little towards the lamp
    float nearPlane = LAMP_STATIC_NEAR;
    float reference = max(nearPlane, d - texelWorld - 1.0);
    float depth = 0.5 * ((farPlane + nearPlane) / (farPlane - nearPlane)
        - 2.0 * farPlane * nearPlane / ((farPlane - nearPlane) * reference)) + 0.5;
    // one tap: the linear filter compares the four nearest texels (2x2 PCF)
    return shadow2D(lampStaticAtlas, vec3(uv, depth)).r;
}

#endif

// 1 lit, 0 in shadow: the actors' tile, and with static lamp shadows the world.
float lampShadowVisibility(int lightIndex, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    // a surface facing away from the light gets none of its direct light anyway
    if (dot(viewNormal, lightDir) <= 0.0)
        return 1.0;
#if @lampStaticShadows
    float visibility = lampStaticVisibility(lightIndex, viewPos, viewNormal, viewToWorld);
    if (visibility <= 0.0)
        return 0.0;
    return visibility * lampTileVisibility(lightIndex, viewPos, viewNormal, lightDir, viewToWorld);
#else
    return lampTileVisibility(lightIndex, viewPos, viewNormal, lightDir, viewToWorld);
#endif
}

#endif

#endif
