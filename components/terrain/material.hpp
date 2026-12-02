#ifndef COMPONENTS_TERRAIN_MATERIAL_H
#define COMPONENTS_TERRAIN_MATERIAL_H

#include <osg/StateSet>

namespace osg
{
    class Texture2D;
}

namespace Resource
{
    class SceneManager;
}

namespace Terrain
{

    struct TextureLayer
    {
        osg::ref_ptr<osg::Texture2D> mDiffuseMap;
        osg::ref_ptr<osg::Texture2D> mNormalMap; // optional
        bool mParallax = false;
        bool mSpecular = false;
    };

    /// Terrain blending ([Terrain] object blending): near terrain draws after the opaque objects, in these bins (its
    /// first layer, then the rest), and fades over an object buried in it near where they meet. The application copies
    /// the scene's depth in the bin just before (MWRender::RenderBin_TerrainDepth).
    constexpr int ObjectBlendFirstBin = 6;
    constexpr int ObjectBlendLayerBin = 7;
    /// local (horizon142): the blended land's depth, drawn first (before the sky and the objects) and pushed back by
    /// ObjectBlendDepth along the view ray, so an object buried deeper than the fade is rejected before it is shaded
    /// (drawn after the objects, the land let every object behind a near hill be shaded in full: 0.77 ms a frame in
    /// open country). Where there is no object, the copied depth is the land's pushed depth, which the fade reads as
    /// fully covered, so the picture does not change.
    constexpr int ObjectBlendDepthBin = -2;
    /// The fade's depth in world units: the core overlay's --terrain-blend (32). Keep them equal.
    constexpr float ObjectBlendDepth = 32.f;

    std::vector<osg::ref_ptr<osg::StateSet>> createPasses(Resource::SceneManager* sceneManager,
        const std::vector<TextureLayer>& layers, const std::vector<osg::ref_ptr<osg::Texture2D>>& blendmaps,
        int blendmapScale, float layerTileSize, bool isComposite, bool esm4terrain = false, bool objectBlend = false);
}

#endif
