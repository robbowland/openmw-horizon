#ifndef COMPONENTS_SCENEUTIL_SHADOW_H
#define COMPONENTS_SCENEUTIL_SHADOW_H

#include <components/shader/shadermanager.hpp>

#include <vector>

#include "mwshadowtechnique.hpp"

namespace osg
{
    class StateSet;
    class Group;
}

namespace osgShadow
{
    class ShadowSettings;
    class ShadowedScene;
}

namespace Settings
{
    struct ShadowsCategory;
}

namespace SceneUtil
{
    class MWShadowTechnique;
    class ShadowManager
    {
    public:
        static Shader::ShaderManager::DefineMap getShadowsDisabledDefines();

        static const ShadowManager& instance();

        explicit ShadowManager(osg::ref_ptr<osg::Group> sceneRoot, osg::ref_ptr<osg::Group> rootNode,
            unsigned int outdoorShadowCastingMask, unsigned int indoorShadowCastingMask, unsigned int worldMask,
            const Settings::ShadowsCategory& settings, Shader::ShaderManager& shaderManager);
        ~ShadowManager();

        void setupShadowSettings(const Settings::ShadowsCategory& settings, Shader::ShaderManager& shaderManager);
        void setOutdoorShadowCastingMask(unsigned int mask);
        void setIndoorShadowCastingMask(unsigned int mask);
        /// What stops actor shadows indoors (indoor shadow occlusion): the scene and its world objects.
        void setIndoorOcclusionMask(unsigned int mask);

        void setupShaders(Shader::ShaderManager& shaderManager) const;

        void disableShadowsForStateSet(osg::StateSet& stateset) const;

        Shader::ShaderManager::DefineMap getShadowDefines(const Settings::ShadowsCategory& settings) const;

        void enableIndoorMode(const Settings::ShadowsCategory& settings);

        void enableOutdoorMode();

        /// Indoor shadow occlusion is on and running (indoors): actors need their floor heights.
        bool isOcclusionActive() const;

        bool isIndoorMode() const;

        /// Outdoor lamp shadows (torch time, [Shadows] outdoor lamp shadows): the tiles on top of the cascades.
        void setOutdoorLampShadows(bool enabled);
        bool getOutdoorLampShadows() const { return mOutdoorLamps; }

        /// Lamp shadows: this frame's tiles (MWRender::LampShadows).
        void setLampTiles(std::vector<MWShadowTechnique::LampTileSpec> tiles);

        /// Static lamp shadows: each slot's lamp (MWRender::LampShadows), what casts them, and whether they run (indoors).
        void setLampStatics(std::vector<MWShadowTechnique::LampStaticSpec> statics);
        void setLampStaticCasterMask(unsigned int mask);
        /// The near map cache (local): what it caches (the world) and what is drawn over it every frame (people).
        void setNearCacheMasks(unsigned int staticMask, unsigned int dynamicMask);
        void markLampStaticChange(const osg::BoundingSphere& bound);
        bool isLampStaticMode() const;

    protected:
        static ShadowManager* sInstance;

        bool mEnableShadows;
        bool mIndoorMode = false;
        bool mOutdoorLamps = false;
        bool mOutdoorLampStatics = false;

        osg::ref_ptr<osgShadow::ShadowedScene> mShadowedScene;
        osg::ref_ptr<osgShadow::ShadowSettings> mShadowSettings;
        osg::ref_ptr<MWShadowTechnique> mShadowTechnique;

        unsigned int mOutdoorShadowCastingMask;
        unsigned int mIndoorShadowCastingMask;
    };
}

#endif // COMPONENTS_SCENEUTIL_SHADOW_H
