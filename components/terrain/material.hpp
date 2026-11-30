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
    constexpr int ObjectBlendFirstBin = 7;
    constexpr int ObjectBlendLayerBin = 8;

    std::vector<osg::ref_ptr<osg::StateSet>> createPasses(Resource::SceneManager* sceneManager,
        const std::vector<TextureLayer>& layers, const std::vector<osg::ref_ptr<osg::Texture2D>>& blendmaps,
        int blendmapScale, float layerTileSize, bool isComposite, bool esm4terrain = false, bool objectBlend = false);
}

#endif
