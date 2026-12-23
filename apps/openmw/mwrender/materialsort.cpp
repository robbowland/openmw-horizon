#include "materialsort.hpp"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <osg/AlphaFunc>
#include <osg/StateSet>
#include <osgUtil/CullVisitor>
#include <osgUtil/RenderStage>

#include "drawcensus.hpp"

namespace MWRender
{
    namespace
    {
        struct Material
        {
            const osg::StateAttribute* mProgram = nullptr;
            const osg::StateAttribute* mTexture = nullptr;
            bool mCutOut = false;
            bool mBlended = false;

            /// Solid pieces come before cut-out ones: the chip shades a cut-out piece also where a later piece hides
            /// it, but not where an earlier one does. See-through pieces that their mesh keeps in the opaque bin come
            /// last, in the order the cull found them.
            bool operator<(const Material& other) const
            {
                if (mBlended || other.mBlended)
                    return !mBlended;
                if (mCutOut != other.mCutOut)
                    return other.mCutOut;
                const std::less<const osg::StateAttribute*> less;
                if (mProgram != other.mProgram)
                    return less(mProgram, other.mProgram);
                return less(mTexture, other.mTexture);
            }
        };

        using Materials = std::unordered_map<const osgUtil::StateGraph*, Material>;

        /// What the state sets from the scene's root down to this one leave set.
        Material getMaterial(const osgUtil::StateGraph* graph, Materials& known)
        {
            if (graph == nullptr)
                return {};
            if (const auto found = known.find(graph); found != known.end())
                return found->second;

            Material material = getMaterial(graph->_parent, known);
            if (const osg::StateSet* stateSet = graph->getStateSet())
            {
                if (const osg::StateAttribute* program = stateSet->getAttribute(osg::StateAttribute::PROGRAM))
                    material.mProgram = program;
                if (const osg::StateAttribute* texture = stateSet->getTextureAttribute(0, osg::StateAttribute::TEXTURE))
                    material.mTexture = texture;
                if (const osg::StateAttribute* test = stateSet->getAttribute(osg::StateAttribute::ALPHAFUNC))
                    material.mCutOut
                        = static_cast<const osg::AlphaFunc*>(test)->getFunction() != osg::AlphaFunc::ALWAYS;
                if (const auto blend = stateSet->getMode(GL_BLEND); blend != osg::StateAttribute::INHERIT)
                    material.mBlended = (blend & osg::StateAttribute::ON) != 0;
            }
            known.emplace(graph, material);
            return material;
        }

        void sortByMaterial(osgUtil::RenderBin::StateGraphList& graphs)
        {
            Materials known;
            std::vector<std::pair<Material, osgUtil::StateGraph*>> sorted;
            sorted.reserve(graphs.size());
            for (osgUtil::StateGraph* graph : graphs)
                sorted.emplace_back(getMaterial(graph, known), graph);
            std::stable_sort(sorted.begin(), sorted.end(),
                [](const auto& left, const auto& right) { return left.first < right.first; });
            std::transform(
                sorted.begin(), sorted.end(), graphs.begin(), [](const auto& entry) { return entry.second; });
        }

        struct MaterialSort : public osgUtil::RenderBin::SortCallback
        {
            void sortImplementation(osgUtil::RenderBin* bin) override
            {
                sortByMaterial(bin->getStateGraphList());

                static const bool census = std::getenv("OPENMW_DRAW_CENSUS") != nullptr;
                static unsigned int calls = 0;
                if (census && ++calls % 120 == 0)
                    logDrawCensus(*bin->getStage());
            }
        };
    }

    SortByMaterial::SortByMaterial()
        : mSort(new MaterialSort)
    {
    }

    void SortByMaterial::operator()(osg::Node* node, osgUtil::CullVisitor* cv)
    {
        cv->getCurrentRenderStage()->setSortCallback(mSort);
        traverse(node, cv);
    }
}
