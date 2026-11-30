#ifndef OPENMW_MWRENDER_RENDERBIN_H
#define OPENMW_MWRENDER_RENDERBIN_H

namespace MWRender
{

    /// Defines the render bin numbers used in the OpenMW scene graph. The bin with the lowest number is rendered first.
    enum RenderBins
    {
        RenderBin_Sky = -1,
        RenderBin_Default = 0, // osg::StateSet::OPAQUE_BIN
        // Alpha-tested geometry after the opaque: tile-based GPUs (Apple) remove hidden opaque surfaces only for
        // what is drawn before the first discard
        RenderBin_AlphaTested = 1,
        // Terrain blending ([Terrain] object blending): the scene's depth copied just before near terrain draws in
        // Terrain::ObjectBlendFirstBin and ObjectBlendLayerBin (6 and 7); groundcover after both, so the land never
        // fades over the grass's buried lower halves
        RenderBin_TerrainDepth = 5,
        RenderBin_GroundcoverAfterTerrain = 8,
        RenderBin_OpaqueResolve = 9,
        RenderBin_DepthSorted = 10, // osg::StateSet::TRANSPARENT_BIN
        RenderBin_OcclusionQuery = 11,
        RenderBin_FirstPerson = 12,
        RenderBin_SunGlare = 13,
        RenderBin_Distortion = 14,
    };

}

#endif
