#include "drawcensus.hpp"

#include <map>
#include <string>
#include <utility>

#include <osg/Camera>
#include <osg/Geometry>
#include <osgUtil/RenderStage>

#include <components/debug/debuglog.hpp>

#include "vismask.hpp"

namespace MWRender
{
    namespace
    {
        struct Entry
        {
            unsigned int mDraws = 0;
            unsigned long long mVertices = 0;
        };

        using Census = std::map<std::string, Entry>;

        const char* getKind(unsigned int nodeMask)
        {
            static const std::pair<unsigned int, const char*> kinds[] = {
                { Mask_Actor, "actor" },
                { Mask_Player, "player" },
                { Mask_Groundcover, "groundcover" },
                { Mask_Terrain, "terrain" },
                { Mask_Static, "static" },
                { Mask_Object, "object" },
                { Mask_Water, "water" },
                { Mask_SimpleWater, "water" },
                { Mask_Sky, "sky" },
                { Mask_Effect, "effect" },
                { Mask_WeatherParticles, "weather" },
                { Mask_ParticleSystem, "particles" },
            };
            if (nodeMask != ~0u)
                for (const auto& [mask, kind] : kinds)
                    if (nodeMask & mask)
                        return kind;
            return nullptr;
        }

        /// The kind named by the visibility mask of the nearest ancestor that has one. An object's meshes are shared with
        /// the template it was made from, so every parent is tried.
        const char* getKind(const osg::Node& node)
        {
            if (const char* kind = getKind(node.getNodeMask()))
                return kind;
            for (unsigned int i = 0; i < node.getNumParents(); ++i)
                if (const char* kind = getKind(*node.getParent(i)))
                    return kind;
            return nullptr;
        }

        void add(const osgUtil::RenderLeaf& leaf, Census& census)
        {
            const osg::Drawable* drawable = leaf.getDrawable();
            if (drawable == nullptr)
                return;
            const char* kind = getKind(*drawable);
            Entry& entry = census[kind ? kind : "other"];
            ++entry.mDraws;
            if (const osg::Geometry* geometry = drawable->asGeometry())
                if (const osg::Array* vertices = geometry->getVertexArray())
                    entry.mVertices += vertices->getNumElements();
        }

        void add(const osgUtil::RenderBin& bin, Census& census)
        {
            for (const osgUtil::StateGraph* graph : bin.getStateGraphList())
                for (const auto& leaf : graph->_leaves)
                    add(*leaf, census);
            for (const osgUtil::RenderLeaf* leaf : bin.getRenderLeafList())
                add(*leaf, census);
            for (const auto& child : bin.getRenderBinList())
                add(*child.second, census);
        }
    }

    void logDrawCensus(const osgUtil::RenderStage& stage)
    {
        for (const auto& [order, before] : stage.getPreRenderList())
            logDrawCensus(*before);

        Census census;
        add(stage, census);
        std::string line = "DRAW_CENSUS " + (stage.getCamera() ? stage.getCamera()->getName() : std::string()) + ":";
        for (const auto& [kind, entry] : census)
            line += " " + kind + "=" + std::to_string(entry.mDraws) + "/" + std::to_string(entry.mVertices);
        Log(Debug::Info) << line;
    }
}
