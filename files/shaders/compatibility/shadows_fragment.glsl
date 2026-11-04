#define SHADOWS @shadows_enabled

#if SHADOWS

#ifndef PER_PIXEL_LIGHTING
#define PER_PIXEL_LIGHTING 0
#endif

    uniform float maximumShadowMapDistance;
    uniform float shadowFadeStart;
    @foreach shadow_texture_unit_index @shadow_texture_unit_list
        uniform sampler2DShadow shadowTexture@shadow_texture_unit_index;
        varying vec4 shadowSpaceCoords@shadow_texture_unit_index;

#if @softShadows
        uniform mat4 shadowSpaceMatrix@shadow_texture_unit_index;
#endif

#if @perspectiveShadowMaps
        varying vec4 shadowRegionCoords@shadow_texture_unit_index;
#endif

#if @shadowOcclusion
        uniform sampler2D shadowOcclusionMap@shadow_texture_unit_index;
        uniform mat4 shadowToWorld@shadow_texture_unit_index;
#endif
    @endforeach


#if @shadowOcclusion
// How far below the caster's floor its shadow may still fall (steps, a ramp), in world units.
#ifndef SHADOW_OCCLUSION_FLOOR_DROP
#define SHADOW_OCCLUSION_FLOOR_DROP 64.0
#endif

// Indoors only actors cast shadows, so nothing would stop one at a floor or wall. The occlusion map keeps, per texel,
// the depth of the first world surface behind the casters and the floor height of the caster in front: the shadow
// lands on that surface and anything before it, never beyond it nor far below the caster's floor (a balcony's drop).
// Where no caster is in the texel (depth 0) the shadow is dropped too: there the soft filter only has the edges of
// neighbouring texels, which would leave the outline of a dropped shadow. Decided for the four texels round the point
// and blended like the hardware's own filtering, so a kept shadow's edge fades over a texel instead of stepping.
// 1 where the shadow may land here.
float shadowOcclusionTexel(sampler2D occlusionMap, vec2 uv, float depth, float height)
{
    vec2 occlusion = texture2D(occlusionMap, uv).rg;
    return depth > occlusion.r || height < occlusion.g - SHADOW_OCCLUSION_FLOOR_DROP ? 0.0 : 1.0;
}

float shadowOcclusion(sampler2D occlusionMap, mat4 shadowToWorld, vec4 shadowCoords, vec3 shadowXYZ)
{
    vec4 world = shadowToWorld * shadowCoords;
    float height = world.z / world.w;
    vec2 texel = shadowXYZ.xy * @shadowMapResolution - 0.5;
    vec2 weight = fract(texel);
    vec2 uv = (floor(texel) + 0.5) / @shadowMapResolution;
    vec2 texelStep = vec2(1.0 / @shadowMapResolution, 0.0);
    return mix(mix(shadowOcclusionTexel(occlusionMap, uv, shadowXYZ.z, height),
                   shadowOcclusionTexel(occlusionMap, uv + texelStep.xy, shadowXYZ.z, height), weight.x),
               mix(shadowOcclusionTexel(occlusionMap, uv + texelStep.yx, shadowXYZ.z, height),
                   shadowOcclusionTexel(occlusionMap, uv + texelStep.xx, shadowXYZ.z, height), weight.x), weight.y);
}
#endif

// ============================================================================
// Soft Shadow Filtering (8-tap spiral disc with PCSS penumbra)
// ============================================================================
#if @softShadows

#define SHADOWMAP_RES (@shadowMapResolution * 0.5)

// Minimum texels the filter should span (prevents undersampling at distance)
#ifndef FILTER_MIN_TEXELS
#define FILTER_MIN_TEXELS 1.3
#endif

// Penumbra width scaling (pseudo-PCSS)
#ifndef PENUMBRA_NEAR
#define PENUMBRA_NEAR 1
#endif

#ifndef PENUMBRA_FAR
#define PENUMBRA_FAR 3.0
#endif

#ifndef PENUMBRA_SCALING
#define PENUMBRA_SCALING 1
#endif

// Interleaved Gradient Noise - smooth spatial variation for rotation
float getIGNRotation()
{
    float noise = fract(52.9829189 * fract(0.06711056 * gl_FragCoord.x + 0.00583715 * gl_FragCoord.y));
    return noise * 6.283185;
}

// Precomputed 8-tap spiral with alternating flip
// Designed so rotated copies interleave rather than overlap
const vec2 spiralDisc[8] = vec2[8](
    vec2(-0.7071,  0.7071),
    vec2( 0.0000, -0.8750),
    vec2( 0.5303,  0.5303),
    vec2(-0.6250,  0.0000),
    vec2( 0.3536, -0.3536),
    vec2( 0.0000,  0.3750),
    vec2(-0.1768, -0.1768),
    vec2( 0.1250,  0.0000)
);

float getFilteredShadowing(sampler2DShadow tex, vec4 coord, mat4 matrix)
{
    vec3 shadowUV = coord.xyz / coord.w;
    float texelScale = coord.w / SHADOWMAP_RES;

    // ---- Compute filter directions aligned to surface plane ----
#if PER_PIXEL_LIGHTING && !defined(WATER)
    // Use surface normal to derive tangent frame in shadow space
    vec3 viewNormal = normalize(gl_NormalMatrix * passNormal);
    vec3 viewTangent = cross(viewNormal, normalize(vec3(0.9153, -0.0115, -0.5141)));
    vec3 viewBitangent = cross(viewNormal, viewTangent);

    // Transform tangents to shadow space and find resulting UV directions
    vec3 shadowTangent = normalize((matrix * vec4(viewTangent, 0.0)).xyz);
    vec3 shadowBitangent = normalize((matrix * vec4(viewBitangent, 0.0)).xyz);
    vec4 tangentCoord = coord + vec4(shadowTangent, 0.0);
    vec4 bitangentCoord = coord + vec4(shadowBitangent, 0.0);
    vec3 filterX = normalize((tangentCoord.xyz / tangentCoord.w) - shadowUV);
    vec3 filterY = normalize((bitangentCoord.xyz / bitangentCoord.w) - shadowUV);
#else
    // Fallback: use screen-space derivatives
    vec3 filterX = normalize(dFdx(shadowUV));
    vec3 filterY = normalize(dFdy(shadowUV));
#endif

    // Enforce orthogonality between filter axes
    filterY = normalize(cross(filterX, cross(filterX, filterY)));

    // Build offset vectors (scaled to shadow map texels)
    vec4 offs_x = vec4(filterX, 0.0) * texelScale;
    vec4 offs_y = vec4(filterY, 0.0) * texelScale;

    // ---- Ensure minimum texel coverage (prevents undersampling at distance) ----
    float minSize = texelScale * FILTER_MIN_TEXELS;
    offs_x *= max(1.0, minSize / length(offs_x.xy));
    offs_y *= max(1.0, minSize / length(offs_y.xy));

#if PENUMBRA_SCALING
    // ---- Pseudo-PCSS: widen penumbra based on depth in shadow ----
    float penumbra = mix(float(PENUMBRA_NEAR), float(PENUMBRA_FAR), clamp(shadowUV.z, 0.0, 1.0));
    offs_x *= penumbra;
    offs_y *= penumbra;
#endif

    // ---- Sample shadow map with rotated spiral disc ----
    float rotation = getIGNRotation();
    float c = cos(rotation);
    float s = sin(rotation);

    float shadow = 0.0;
    for (int i = 0; i < 8; i++)
    {
        vec2 p = spiralDisc[i];
        vec2 rotated = vec2(p.x * c - p.y * s, p.x * s + p.y * c);
        shadow += shadow2DProj(tex, coord + offs_x * rotated.x + offs_y * rotated.y).r;
    }

    return shadow * 0.125;
}

#endif // @softShadows

#endif // SHADOWS

// ============================================================================

#if SHADOWS && @heightShadows
uniform sampler2D heightShadowMap;
uniform vec2 heightShadowZRange;
varying vec3 passHeightShadowCoord;

// The land's shadow (MWRender::TerrainHeightShadows): lit above the highest rays of a sun a degree lower (red), dark
// below those of a sun a degree higher (green), out to the view distance; with the objects' (blue, alpha) as `objects`
// rises from 0 to 1.
float heightShadowing(float objects)
{
    vec2 uv = passHeightShadowCoord.xy;
    if (heightShadowZRange.y <= heightShadowZRange.x || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0;
    vec4 encoded = texture2D(heightShadowMap, uv);
    vec2 rays = mix(vec2(heightShadowZRange.x), vec2(heightShadowZRange.y), mix(encoded.rg, encoded.ba, objects));
    // between its vertices the land can sit a little under the filtered grid: keep it lit
    const float bias = 48.0;
    return clamp((passHeightShadowCoord.z + bias - rays.y) / max(rays.x - rays.y, 1.0), 0.0, 1.0);
}
#endif

float unshadowedLightRatio(float distance)
{
    float shadowing = 1.0;
    // In indoor lamp mode the cascades are not drawn.
#if SHADOWS && @lampShadows != 1
#if @limitShadowMapDistance
    float fade = clamp((distance - shadowFadeStart) / (maximumShadowMapDistance - shadowFadeStart), 0.0, 1.0);
#else
    float fade = 0.0;
#endif
#else
    float fade = 1.0;
#endif
    // the objects' shadows from the map only where the shadow maps fade out
#if SHADOWS && @heightShadows
    float landShadowing = heightShadowing(fade);
#else
    float landShadowing = 1.0;
#endif
#if SHADOWS && @lampShadows != 1
#if @limitShadowMapDistance
    if (fade == 1.0)
        return landShadowing;
#endif
    bool doneShadows = false;
    @foreach shadow_texture_unit_index @shadow_texture_unit_list
        if (!doneShadows)
        {
            vec3 shadowXYZ = shadowSpaceCoords@shadow_texture_unit_index.xyz / shadowSpaceCoords@shadow_texture_unit_index.w;
#if @perspectiveShadowMaps
            vec3 shadowRegionXYZ = shadowRegionCoords@shadow_texture_unit_index.xyz / shadowRegionCoords@shadow_texture_unit_index.w;
#endif
            if (all(lessThan(shadowXYZ.xy, vec2(1.0, 1.0))) && all(greaterThan(shadowXYZ.xy, vec2(0.0, 0.0))))
            {
#if @softShadows
                float mapShadowing = getFilteredShadowing(
                    shadowTexture@shadow_texture_unit_index,
                    shadowSpaceCoords@shadow_texture_unit_index,
                    shadowSpaceMatrix@shadow_texture_unit_index
                );
#else
                float mapShadowing = shadow2DProj(shadowTexture@shadow_texture_unit_index, shadowSpaceCoords@shadow_texture_unit_index).r;
#endif
#if @shadowOcclusion
                if (mapShadowing < 1.0)
                    mapShadowing = mix(1.0, mapShadowing, shadowOcclusion(shadowOcclusionMap@shadow_texture_unit_index,
                        shadowToWorld@shadow_texture_unit_index, shadowSpaceCoords@shadow_texture_unit_index, shadowXYZ));
#endif
                shadowing = min(mapShadowing, shadowing);

                doneShadows = all(lessThan(shadowXYZ, vec3(0.95, 0.95, 1.0))) && all(greaterThan(shadowXYZ, vec3(0.05, 0.05, 0.0)));
#if @perspectiveShadowMaps
                doneShadows = doneShadows && all(lessThan(shadowRegionXYZ, vec3(1.0, 1.0, 1.0))) && all(greaterThan(shadowRegionXYZ.xy, vec2(-1.0, -1.0)));
#endif
            }
        }
    @endforeach
#if @limitShadowMapDistance
    shadowing = mix(shadowing, 1.0, fade);
#endif
#endif // SHADOWS
    return min(shadowing, landShadowing);
}

void applyShadowDebugOverlay()
{
#if SHADOWS && @useShadowDebugOverlay && @heightShadows
    // the land's shadow in blue
    gl_FragData[0].z += 0.3 * (1.0 - heightShadowing(1.0));
#endif
#if SHADOWS && @useShadowDebugOverlay
    bool doneOverlay = false;
    float colourIndex = 0.0;
    @foreach shadow_texture_unit_index @shadow_texture_unit_list
        if (!doneOverlay)
        {
            vec3 shadowXYZ = shadowSpaceCoords@shadow_texture_unit_index.xyz / shadowSpaceCoords@shadow_texture_unit_index.w;
#if @perspectiveShadowMaps
            vec3 shadowRegionXYZ = shadowRegionCoords@shadow_texture_unit_index.xyz / shadowRegionCoords@shadow_texture_unit_index.w;
#endif
            if (all(lessThan(shadowXYZ.xy, vec2(1.0, 1.0))) && all(greaterThan(shadowXYZ.xy, vec2(0.0, 0.0))))
            {
                colourIndex = mod(@shadow_texture_unit_index.0, 3.0);
                if (colourIndex < 1.0)
                    gl_FragData[0].x += 0.1;
                else if (colourIndex < 2.0)
                    gl_FragData[0].y += 0.1;
                else
                    gl_FragData[0].z += 0.1;

                doneOverlay = all(lessThan(shadowXYZ, vec3(0.95, 0.95, 1.0))) && all(greaterThan(shadowXYZ, vec3(0.05, 0.05, 0.0)));
#if @perspectiveShadowMaps
                doneOverlay = doneOverlay && all(lessThan(shadowRegionXYZ.xyz, vec3(1.0, 1.0, 1.0))) && all(greaterThan(shadowRegionXYZ.xy, vec2(-1.0, -1.0)));
#endif
            }
        }
    @endforeach
#endif // SHADOWS
}
