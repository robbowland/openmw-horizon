#ifndef OPENMW_COMPONENTS_SCENEUTIL_SHADOWBIN_H
#define OPENMW_COMPONENTS_SCENEUTIL_SHADOWBIN_H

#include <array>
#include <osg/StateSet>
#include <osgUtil/RenderBin>
#include <unordered_set>

namespace osg
{
    class AlphaFunc;
}

namespace SceneUtil
{
    class Material;

    /// Whether objects with this state cast the same shadow as any other: their shape alone matters, not their texture.
    /// ShadowsBin draws such objects without their state.
    bool isSolidCaster(const osg::StateSet& stateSet);

    /// renderbin which culls redundant state for shadow map rendering
    class ShadowsBin : public osgUtil::RenderBin
    {
    public:
        template <class T>
        using Array = std::array<T, GL_ALWAYS - GL_NEVER + 1>;

        using CastingPrograms = Array<osg::ref_ptr<osg::Program>>;

        META_Object(SceneUtil, ShadowsBin)
        /// Create shadow-state reduction with dedicated opaque and alpha-tested caster programs.
        ShadowsBin(const CastingPrograms& castingPrograms, osg::Program* opaqueCastingProgram);
        ShadowsBin(const ShadowsBin& rhs, const osg::CopyOp& copyop)
            : osgUtil::RenderBin(rhs, copyop)
            , mNoTestStateSet(rhs.mNoTestStateSet)
            , mShaderAlphaTestStateSet(rhs.mShaderAlphaTestStateSet)
            , mAlphaFuncShaders(rhs.mAlphaFuncShaders)
        {
        }

        void sortImplementation() override;

        struct State
        {
            State()
                : mAlphaBlend(false)
                , mAlphaBlendOverride(false)
                , mAlphaFunc(nullptr)
                , mAlphaFuncOverride(false)
                , mMaterial(nullptr)
                , mMaterialOverride(false)
                , mImportantState(false)
            {
            }

            bool mAlphaBlend;
            bool mAlphaBlendOverride;
            osg::AlphaFunc* mAlphaFunc;
            bool mAlphaFuncOverride;
            SceneUtil::Material* mMaterial;
            bool mMaterialOverride;
            bool mImportantState;
            bool needTexture() const;
            bool needShadows() const;
            // A state is interesting if there's anything about it that might affect whether we can optimise child state
            bool interesting() const
            {
                return !needShadows() || needTexture() || mAlphaBlendOverride || mAlphaFuncOverride || mMaterialOverride
                    || mImportantState;
            }
        };

        osgUtil::StateGraph* cullStateGraph(osgUtil::StateGraph* sg, osgUtil::StateGraph* root,
            std::unordered_set<osgUtil::StateGraph*>& uninteresting, bool cullFaceOverridden);

    private:
        ShadowsBin() {}

        osg::ref_ptr<osg::StateSet> mNoTestStateSet;
        osg::ref_ptr<osg::StateSet> mShaderAlphaTestStateSet;

        Array<osg::ref_ptr<osg::StateSet>> mAlphaFuncShaders;
    };

    /// renderbin for the indoor shadow occlusion pass: every leaf drawn with the pass's own state alone
    class ShadowOcclusionBin : public osgUtil::RenderBin
    {
    public:
        META_Object(SceneUtil, ShadowOcclusionBin)
        ShadowOcclusionBin()
            : mStateSet(new osg::StateSet)
        {
        }
        ShadowOcclusionBin(const ShadowOcclusionBin& rhs, const osg::CopyOp& copyop)
            : osgUtil::RenderBin(rhs, copyop)
            , mStateSet(rhs.mStateSet)
        {
        }

        void sortImplementation() override;

    private:
        osg::ref_ptr<osg::StateSet> mStateSet;
    };
}

#endif
