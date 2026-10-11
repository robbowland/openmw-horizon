#ifndef OPENMW_MECHANICS_ACTOR_H
#define OPENMW_MECHANICS_ACTOR_H

#include <algorithm>
#include <array>
#include <memory>

#include <osg/Vec3f>
#include <osg/observer_ptr>
#include <osg/ref_ptr>

#include "../mwrender/maincamerahide.hpp"

#include "character.hpp"
#include "creaturestats.hpp"
#include "greetingstate.hpp"

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwworld/class.hpp"

#include <components/misc/timer.hpp>

namespace MWRender
{
    class Animation;
}
namespace MWWorld
{
    class Ptr;
}

namespace MWMechanics
{
    /// @brief Holds temporary state for an actor that will be discarded when the actor leaves the scene.
    class Actor
    {
    public:
        Actor(const MWWorld::Ptr& ptr, MWRender::Animation& animation)
            : mCharacterController(ptr, animation)
            , mPositionAdjusted(ptr.getClass().getCreatureStats(ptr).getFallHeight() > 0)
        {
        }

        const MWWorld::Ptr& getPtr() const { return mCharacterController.getPtr(); }

        /// Notify this actor of its new base object Ptr, use when the object changed cells
        void updatePtr(const MWWorld::Ptr& newPtr) { mCharacterController.updatePtr(newPtr); }

        CharacterController& getCharacterController() { return mCharacterController; }
        const CharacterController& getCharacterController() const { return mCharacterController; }

        int getGreetingTimer() const { return mGreetingTimer; }
        void setGreetingTimer(int timer) { mGreetingTimer = timer; }

        float getAngleToPlayer() const { return mTargetAngleRadians; }
        void setAngleToPlayer(float angle) { mTargetAngleRadians = angle; }

        GreetingState getGreetingState() const { return mGreetingState; }
        void setGreetingState(GreetingState state) { mGreetingState = state; }

        bool isTurningToPlayer() const { return mIsTurningToPlayer; }
        void setTurningToPlayer(bool turning) { mIsTurningToPlayer = turning; }

        Misc::TimerStatus updateEngageCombatTimer(float duration)
        {
            return mEngageCombat.update(duration, MWBase::Environment::get().getWorld()->getPrng());
        }

        void setPositionAdjusted(bool adjusted) { mPositionAdjusted = adjusted; }
        bool getPositionAdjusted() const { return mPositionAdjusted; }

        // Occlusion with hysteresis: hide immediately, but require kOccludeFrames consecutive
        // "all-blocked" results before actually occluding. This prevents flickering for actors
        // on the borderline of being hidden (e.g., partially behind a distant tree).
        static constexpr int kOccludeFrames = 2;
        void setOcclusionResult(bool allBlocked)
        {
            if (allBlocked)
                mOccludedFrames = std::min(mOccludedFrames + 1, kOccludeFrames);
            else
                mOccludedFrames = 0;
        }
        void forceOccluded() { mOccludedFrames = kOccludeFrames; }
        bool isOccluded() const { return mOccludedFrames >= kOccludeFrames; }

        /// Hides the actor from the main camera only (actor raycast culling); attached on first use.
        void setHiddenFromMainCamera(osg::Node* node, bool hidden)
        {
            if (node == nullptr || (!hidden && mMainCameraHide == nullptr))
                return;
            if (mMainCameraHide == nullptr)
                mMainCameraHide = new MWRender::MainCameraHide;
            if (mMainCameraHideNode.get() != node)
            {
                node->addCullCallback(mMainCameraHide);
                mMainCameraHideNode = node;
            }
            mMainCameraHide->setHidden(hidden);
        }

        ~Actor()
        {
            if (mMainCameraHide != nullptr)
                mMainCameraHide->setHidden(false);
        }

        // Debug: cached silhouette targets and per-ray block state from last bucket test.
        std::array<osg::Vec3f, 8> mDebugTargets{};
        std::array<bool, 8> mDebugBlocked{};
        bool mDebugTargetsValid{ false };

        void invalidate()
        {
            mInvalid = true;
            mCharacterController.detachAnimation();
        }
        bool isInvalid() const { return mInvalid; }

    private:
        CharacterController mCharacterController;
        int mGreetingTimer{ 0 };
        float mTargetAngleRadians{ 0.f };
        GreetingState mGreetingState{ GreetingState::None };
        Misc::DeviatingPeriodicTimer mEngageCombat{ 1.0f, 0.25f,
            Misc::Rng::deviate(0, 0.25f, MWBase::Environment::get().getWorld()->getPrng()) };
        bool mIsTurningToPlayer{ false };
        bool mInvalid{ false };
        bool mPositionAdjusted;
        // Experiment D: cached occlusion state for amortized raycast culling.
        // Updated once every N frames; applied every frame.
        int mOccludedFrames{ 0 }; // counts consecutive "all-blocked" bucket results
        osg::ref_ptr<MWRender::MainCameraHide> mMainCameraHide;
        osg::observer_ptr<osg::Node> mMainCameraHideNode;
    };

}

#endif
