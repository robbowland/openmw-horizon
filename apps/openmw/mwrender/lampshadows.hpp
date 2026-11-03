#ifndef OPENMW_MWRENDER_LAMPSHADOWS_H
#define OPENMW_MWRENDER_LAMPSHADOWS_H

#include <chrono>
#include <map>
#include <vector>

#include <osg/Vec3f>
#include <osg/ref_ptr>

#include <components/sceneutil/mwshadowtechnique.hpp>

#include "../mwworld/ptr.hpp"

namespace osg
{
    class Group;
    class NodeCallback;
}

namespace SceneUtil
{
    class LightManager;
    class LightSource;
    class ShadowManager;
}

namespace MWRender
{
    /// Lamp shadows (vanilla-style actor shadows, OpenMW #4863): each actor near the player is shadowed by its
    /// strongest lamp. Each frame, after the lights of the update traversal are known, it picks every actor's lamp and
    /// groups the actors by lamp into at most a few tiles (the player's first), which the shadow technique draws and the
    /// receivers apply to that lamp's light only. OPENMW_LAMP_SHADOW_LOG=1 logs the tiles every two seconds.
    class LampShadows
    {
    public:
        struct Tile
        {
            const SceneUtil::LightSource* mLight = nullptr;
            int mLightId = -1;
            osg::Vec3f mLightPosition;
            float mLightRadius = 0.f;
            std::vector<MWWorld::Ptr> mActors;
            float mScore = 0.f;
        };

        LampShadows(osg::Group* rootNode, SceneUtil::LightManager* lightRoot, SceneUtil::ShadowManager* shadowManager);
        ~LampShadows();

        void setEnabled(bool enabled) { mEnabled = enabled; }
        bool isEnabled() const { return mEnabled; }

        /// The chosen tiles of the last update traversal, at most getMaxTiles().
        const std::vector<Tile>& getTiles() const { return mTiles; }

        static constexpr std::size_t getMaxTiles() { return 6; }

        /// Called by the root node's update callback once the lights have been gathered.
        void update();

    private:
        osg::ref_ptr<osg::Group> mRootNode;
        osg::ref_ptr<SceneUtil::LightManager> mLightRoot;
        SceneUtil::ShadowManager* mShadowManager;
        osg::ref_ptr<osg::NodeCallback> mCallback;
        bool mEnabled = false;
        bool mWasEnabled = false;
        std::vector<Tile> mTiles;
        // each actor's lamp last frame (by light id), so a rival must be clearly stronger to take over
        std::map<const MWWorld::LiveCellRefBase*, int> mChoices;
        // static lamp shadows: the light id of each slot (-1: free); a lamp keeps its slot, and its maps, while chosen
        std::vector<int> mStaticSlots;
        // a lamp no longer chosen keeps its slot while its shadows fade out: the frames left (0: chosen or free), and
        // each slot's last spec
        std::vector<unsigned int> mStaticLeaving;
        std::vector<SceneUtil::MWShadowTechnique::LampStaticSpec> mStaticSpecs;
        // lights seen moving (a lantern a script carries about): left out for a while, their maps would be redrawn on
        // and on; by light id, where it was last frame and the frame it may come back
        struct LightMotion
        {
            osg::Vec3f mPosition;
            unsigned int mStillFrom = 0;
        };
        std::map<int, LightMotion> mMotion;
        unsigned int mFrame = 0;
        std::size_t mCarriedSeen = 0; // lights actors carry, last frame (for the log)
        std::size_t mCarriedChosen = 0;

        /// Static lamp shadows: the lamps nearest the player get slots (fixed lamps, not carried ones). Fills the light
        /// id -> slot map the light lists carry.
        void updateStatics(const osg::Vec3f& playerPosition, std::map<int, int>& staticSlots);
        std::chrono::steady_clock::time_point mNextLog;
    };
}

#endif
