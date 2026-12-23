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
// each light's tiles and static slot: (static slot + 1) x 64 + (second tile + 1) x 8 + (tile + 1), 0 for none
// (SceneUtil::LightManager); the second tile shows the actors on the lamp's far side
uniform float PointLightLampSlots[@maxLights];
uniform mat4 lampShadowMatrix[LAMP_SHADOW_TILES];
uniform float lampShadowFloor[LAMP_SHADOW_TILES];

// The receiving point and its normal in world space, worked out by the first light of the fragment that needs them:
// the same for every light of the lighting loop.
bool lampWorldReady = false;
vec3 lampWorldPos;
vec3 lampWorldNormal;

void lampPrepareWorld(vec3 viewPos, vec3 viewNormal, mat4 viewToWorld)
{
    if (lampWorldReady)
        return;
    lampWorldPos = (viewToWorld * vec4(viewPos, 1.0)).xyz;
    lampWorldNormal = normalize(mat3(viewToWorld) * viewNormal);
    lampWorldReady = true;
}

// 1 lit, 0 in the shadow of this tile.
float lampTileVisibilityAt(int tile, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    // nothing below the actors' feet (the room under a balcony)
    lampPrepareWorld(viewPos, viewNormal, viewToWorld);
    if (lampWorldPos.z < lampShadowFloor[tile])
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

// 1 lit, 0 in the shadow of the light's tiles: (second tile + 1) x 8 + (tile + 1).
float lampTileVisibility(float tiles, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    float secondTile = floor(tiles / 8.0 + 0.01) - 1.0;
    float tile = tiles - 8.0 * (secondTile + 1.0) - 1.0;
    float visibility = 1.0;
    if (tile > -0.5)
        visibility = lampTileVisibilityAt(int(tile + 0.5), viewPos, viewNormal, lightDir, viewToWorld);
    if (secondTile > -0.5)
        visibility *= lampTileVisibilityAt(int(secondTile + 0.5), viewPos, viewNormal, lightDir, viewToWorld);
    return visibility;
}

#if @lampStaticShadows

#define LAMP_STATIC_SLOTS 42
#define LAMP_STATIC_COLUMNS 16.0
#define LAMP_STATIC_ROWS 16.0
#define LAMP_STATIC_FACE_SIZE 256.0
// texels drawn beyond each face's 90 degrees, and the near plane (MWShadowTechnique::sLampStatic*)
#define LAMP_STATIC_BORDER 3.0
#define LAMP_STATIC_NEAR 16.0
// how far the filter reaches, in texels ([Shadows] lamp static shadow softness): the receiving point moves further off
// its surface for a wider one, so that its taps do not fall behind the surface (acne)
#if @lampStaticFilter == 2
#define LAMP_STATIC_FILTER_RADIUS 3.0
#elif @lampStaticFilter == 1
#define LAMP_STATIC_FILTER_RADIUS 2.0
#else
#define LAMP_STATIC_FILTER_RADIUS 1.0
#endif

uniform sampler2DShadow lampStaticAtlas;
#define LAMP_DYNAMIC_LIGHTS 4
// each slot's lamp (where its maps were drawn) and their far plane, in whole units; w 0 while the slot has no complete
// maps, and for a moving light (a torch someone carries) minus one more than its index among the moving lights; the
// fraction of w is how much of the lamp's shadow shows (x 0.99: it fades in and out as the lamp gets and leaves a slot)
uniform vec4 lampStaticLight[LAMP_STATIC_SLOTS];

// how far each fixed lamp stands from where its maps were drawn: a flame sways, a lantern swings
uniform vec3 lampStaticSway[LAMP_STATIC_SLOTS];

// the origin and far plane of each moving light's faces (moving light x 6 + face), which are redrawn in turn where it is
uniform vec4 lampDynamicFaces[LAMP_DYNAMIC_LIGHTS * 6];

// The face along v's major axis (MWShadowTechnique's face views: +x, -x, +y, -y, +z, -z) and the point on it: its
// coordinates across the face, and its distance along the axis.
float lampStaticFace(vec3 v, out vec3 onFace)
{
    vec3 a = abs(v);
    if (a.x >= a.y && a.x >= a.z)
    {
        float side = v.x > 0.0 ? 1.0 : -1.0;
        onFace = vec3(-side * v.y, v.z, a.x);
        return 0.5 - 0.5 * side;
    }
    if (a.y >= a.z)
    {
        float side = v.y > 0.0 ? 1.0 : -1.0;
        onFace = vec3(side * v.x, v.z, a.y);
        return 2.5 - 0.5 * side;
    }
    float side = v.z > 0.0 ? 1.0 : -1.0;
    onFace = vec3(-side * v.x, v.y, a.z);
    return 4.5 - 0.5 * side;
}

float lampStaticTap(float x, float y, float depth)
{
    return shadow2D(lampStaticAtlas,
        vec3(vec2(x, y) / (vec2(LAMP_STATIC_COLUMNS, LAMP_STATIC_ROWS) * LAMP_STATIC_FACE_SIZE), depth)).r;
}

// 1 lit, 0 in shadow at this place of the atlas, in texels. Softer edges are smooth tent filters made of the linear
// filter's 2x2 compares, weighted by where the point falls between texels (Ignacio Castano's, from The Witness, as in
// MJP's Shadows sample): 3x3 texels in four compares, 5x5 in nine.
float lampStaticFiltered(vec2 texel, float depth)
{
#if @lampStaticFilter
    vec2 base = floor(texel + 0.5);
    vec2 st = texel + 0.5 - base;
    base -= 0.5;
#if @lampStaticFilter == 1
    vec2 w0 = 3.0 - 2.0 * st;
    vec2 w1 = 4.0 - w0;
    vec2 p0 = base + (2.0 - st) / w0 - 1.0;
    vec2 p1 = base + st / w1 + 1.0;
    float sum = w0.y * (w0.x * lampStaticTap(p0.x, p0.y, depth) + w1.x * lampStaticTap(p1.x, p0.y, depth))
        + w1.y * (w0.x * lampStaticTap(p0.x, p1.y, depth) + w1.x * lampStaticTap(p1.x, p1.y, depth));
    return sum / 16.0;
#else
    vec2 w0 = 4.0 - 3.0 * st;
    vec2 w1 = vec2(7.0);
    vec2 w2 = 1.0 + 3.0 * st;
    vec2 p0 = base + (3.0 - 2.0 * st) / w0 - 2.0;
    vec2 p1 = base + (3.0 + st) / w1;
    vec2 p2 = base + st / w2 + 2.0;
    float sum = w0.y * (w0.x * lampStaticTap(p0.x, p0.y, depth) + w1.x * lampStaticTap(p1.x, p0.y, depth)
                    + w2.x * lampStaticTap(p2.x, p0.y, depth))
        + w1.y * (w0.x * lampStaticTap(p0.x, p1.y, depth) + w1.x * lampStaticTap(p1.x, p1.y, depth)
                    + w2.x * lampStaticTap(p2.x, p1.y, depth))
        + w2.y * (w0.x * lampStaticTap(p0.x, p2.y, depth) + w1.x * lampStaticTap(p1.x, p2.y, depth)
                    + w2.x * lampStaticTap(p2.x, p2.y, depth));
    return sum / 144.0;
#endif
#else
    // one tap: the linear filter compares the four nearest texels (2x2 PCF)
    return lampStaticTap(texel.x, texel.y, depth);
#endif
}

// The place in the atlas of a point on a face, in texels.
vec2 lampStaticTexel(float slot, float face, vec3 onFace)
{
    const float tanHalf = LAMP_STATIC_FACE_SIZE / (LAMP_STATIC_FACE_SIZE - 2.0 * LAMP_STATIC_BORDER);
    vec2 local = clamp((0.5 + onFace.xy * (0.5 / tanHalf / onFace.z)) * LAMP_STATIC_FACE_SIZE, vec2(LAMP_STATIC_BORDER),
        vec2(LAMP_STATIC_FACE_SIZE - LAMP_STATIC_BORDER));
    float index = slot * 6.0 + face;
    float row = floor(index / LAMP_STATIC_COLUMNS);
    return vec2(index - LAMP_STATIC_COLUMNS * row, row) * LAMP_STATIC_FACE_SIZE + local;
}

// The window depth of a distance along a face's axis, in its perspective projection.
float lampStaticDepth(float distanceOnAxis, float farPlane)
{
    float reference = max(LAMP_STATIC_NEAR, distanceOnAxis);
    return farPlane * (reference - LAMP_STATIC_NEAR) / ((farPlane - LAMP_STATIC_NEAR) * reference);
}

// 1 where nothing hides this point (from where the maps were drawn) within half its distance.
float lampStaticNearHalf(float slot, vec3 point, float farPlane)
{
    vec3 onFace;
    float face = lampStaticFace(point, onFace);
    vec2 texel = lampStaticTexel(slot, face, onFace);
    return lampStaticTap(texel.x, texel.y, lampStaticDepth(0.5 * onFace.z, farPlane));
}

// The point moved aside, slid along the line to the lamp until it is on its own surface again (its plane's normal is
// lampWorldNormal), or the surface would hide it.
vec3 lampStaticAside(vec3 point, vec3 move)
{
    vec3 aside = point + move;
    return aside * clamp(dot(lampWorldNormal, point) / min(dot(lampWorldNormal, aside), -0.01), 0.8, 1.25);
}

// Where in a lamp's maps to look for what hides this point from its flame, which has swayed from where they were drawn.
// That lies beside the point by the sway times (the point's distance / the blocker's - 1). The maps only tell whether
// something is nearer than a distance, so there are two kinds of blocker: within half the point's distance (as at a
// third of it, twice the sway) and beyond (as at three quarters, a third of the sway). So the shadow of a cup by the
// candle sweeps the wall, and a table's stays with its feet.
vec3 lampStaticSwayed(float slot, vec3 point, vec3 sway, float farPlane)
{
    vec3 wide = lampStaticAside(point, 2.0 * sway);
    float clear = lampStaticNearHalf(slot, point, farPlane) * lampStaticNearHalf(slot, wide, farPlane);
    return clear < 0.99 ? wide : lampStaticAside(point, 0.33 * sway);
}

// 1 lit, 0 where the world hides the point from the light.
float lampStaticVisibility(float slot, vec3 viewPos, vec3 viewNormal, mat4 viewToWorld)
{
    vec4 lamp = lampStaticLight[int(slot + 0.5)];
    float code = abs(lamp.w);
    float farPlane = floor(code);
    float fade = (code - farPlane) / 0.99;
    if (fade <= 0.0)
        return 1.0;
    lampPrepareWorld(viewPos, viewNormal, viewToWorld);
    vec3 worldPos = lampWorldPos;
    vec3 toPoint = worldPos - lamp.xyz;
    // a fixed lamp's shadow ends at its maps' far plane (whole units of w), by distance: nothing further to look up
    float distanceToLamp = length(toPoint);
    if (lamp.w > 0.0 && distanceToLamp >= farPlane)
        return 1.0;
    const float tanHalf = LAMP_STATIC_FACE_SIZE / (LAMP_STATIC_FACE_SIZE - 2.0 * LAMP_STATIC_BORDER);
    // a texel's width at this distance; the point moves off its surface by the filter's reach, and towards the lamp
    // (acne)
    vec3 a = abs(toPoint);
    float texelWorld = 2.0 * tanHalf / LAMP_STATIC_FACE_SIZE * max(a.x, max(a.y, a.z));
    vec3 offset = lampWorldNormal * ((LAMP_STATIC_FILTER_RADIUS + 0.5) * texelWorld);
    vec3 point = toPoint + offset;
    vec3 sway = lampStaticSway[int(slot + 0.5)];
    if (dot(sway, sway) > 0.01)
        point = lampStaticSwayed(slot, point, sway, farPlane);
    vec3 onFace;
    float face = lampStaticFace(point, onFace);
    if (lamp.w < 0.0)
    {
        // A moving light: through the origin the face was drawn from, choosing the face again from there (near a
        // seam the faces' origins differ by a few frames of travel); lit where they still disagree.
        int faces = (int(farPlane + 0.5) - 1) * 6;
        vec4 origin = lampDynamicFaces[faces + int(face + 0.5)];
        float fromOrigin = lampStaticFace(worldPos + offset - origin.xyz, onFace);
        if (fromOrigin != face)
        {
            face = fromOrigin;
            origin = lampDynamicFaces[faces + int(face + 0.5)];
            if (lampStaticFace(worldPos + offset - origin.xyz, onFace) != face)
                return 1.0;
        }
        farPlane = origin.w;
    }
    if (onFace.z <= LAMP_STATIC_NEAR || onFace.z >= farPlane)
        return 1.0;
    // a little towards the lamp
    float depth = lampStaticDepth(onFace.z - LAMP_STATIC_FILTER_RADIUS * texelWorld - 1.0, farPlane);
    // the shadow thins out over the last fifth of the maps' reach (where the light is faint), not ending in a line; by
    // distance from the lamp, so that the lookup can stop there
    fade *= 1.0 - smoothstep(0.8 * farPlane, farPlane, distanceToLamp);
    return mix(1.0, lampStaticFiltered(lampStaticTexel(slot, face, onFace), depth), fade);
}

#endif

// 1 lit, 0 in shadow: the actors' tile, and with static lamp shadows the world.
float lampShadowVisibility(int lightIndex, vec3 viewPos, vec3 viewNormal, vec3 lightDir, mat4 viewToWorld)
{
    float tiles = PointLightLampSlots[lightIndex];
    float visibility = 1.0;
#if @lampStaticShadows
    float slot = floor(tiles / 64.0 + 0.001) - 1.0;
    tiles -= 64.0 * (slot + 1.0);
#if !defined(GROUNDCOVER)
    // a surface facing away from the light gets none of its direct light (grass is lit from both sides): no static lookup
    if (slot > -0.5 && dot(viewNormal, lightDir) > 0.0)
#else
    if (slot > -0.5)
#endif
        visibility = lampStaticVisibility(slot, viewPos, viewNormal, viewToWorld);
#endif
    if (tiles > 0.5 && visibility > 0.0)
        visibility *= lampTileVisibility(tiles, viewPos, viewNormal, lightDir, viewToWorld);
    return visibility;
}

#endif

#endif
