#ifndef GAME_RENDER_ACTORANIMATION_H
#define GAME_RENDER_ACTORANIMATION_H

#include <array>
#include <map>
#include <optional>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/ref_ptr>

#include <components/sceneutil/creatureslope.hpp>

#include <components/vfs/pathutil.hpp>

#include "../mwworld/containerstore.hpp"

#include "animation.hpp"
#include "bonesprings.hpp"
#include "fallingbody.hpp"
#include "footikcontroller.hpp"
#include "handikcontroller.hpp"
#include "posturecontroller.hpp"

namespace osg
{
    class Node;
}

namespace MWWorld
{
    class ConstPtr;
}

namespace SceneUtil
{
    class LightSource;
    class LightListCallback;
}

namespace MWRender
{

    class ActorAnimation : public Animation, public MWWorld::ContainerStoreListener
    {
    public:
        ActorAnimation(
            const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode, Resource::ResourceSystem* resourceSystem);
        virtual ~ActorAnimation();

        void itemAdded(const MWWorld::ConstPtr& item, int count) override;
        void itemRemoved(const MWWorld::ConstPtr& item, int count) override;
        virtual bool isArrowAttached() const { return false; }
        bool useShieldAnimations() const override;
        bool updateCarriedLeftVisible(ESM::RefId weaptype) const override;

        void removeFromScene() override;

        std::optional<GroundAlignmentState> getGroundAlignment() const override;
        bool setGroundAlignment(const SceneUtil::CreatureSlope::Params& params) override;

    protected:
        // local: drops the lights of carried light items (the player's shadow body: the player's own animation has them)
        void removeHiddenItemLights();
        // local: the transform foot IK lowers the body on, if any
        osg::MatrixTransform* getFootIkTransform() { return mFootIkTransform.get(); }
        // the player's first-person body (FBA): the body's drop goes on the hips alone (the upper body carries the
        // arms and weapon in view)
        bool mFootIkFirstPerson = false;
        // Visual slope pose: live walking quadrupeds, and every actor's corpse. Call once per
        // frame after the animation has run; root motion is unaffected.
        void updateSlopePose(float duration);

        // Feet on the ground they stand on (NPCs other than the player): rays under each foot every frame, the body
        // lowered to the lower foot's ground and the other leg bent to its own (FootIkController). Call once per
        // frame after the animation has run, and addFootIkController from addControllers.
        void updateFootIk(float duration);
        void addFootIkController();
        // local: the posture layer (bone turns from Lua over whatever plays); call from addControllers after foot IK
        void addPostureController();
        // Hands on what they touch. Call it before every other controller of the root bone: the first added is the last
        // to turn the bones, so nothing moves a hand off what it holds.
        void addHandIkController();
        /// The player's shadow body puts its hands where the body in view does.
        void followHands(const ActorAnimation& other);
        // local: weight (BoneSprings); call addBoneSprings from addControllers before foot IK, whose feet it keeps, and
        // updateBoneSprings once per frame after foot IK's update
        void addBoneSprings();
        // local: outside every other layer: call before all of them in addControllers
        void addFallingBody();
        void updateBoneSprings();
        // local: the bone the layers over the animation run on: everything any of them turns hangs from it
        osg::MatrixTransform* getLayerRoot();

    public:
        /// local: turn a bone in the actor's model space over its animation, `degrees` about the model's x (pitch),
        /// y (roll) and z (yaw) axes, eased in over about `seconds`; no value eases it back out. Turns on one bone in
        /// different layers add up (PostureState).
        void setBoneTurn(std::string_view bone, const std::optional<osg::Vec3f>& degrees, float seconds,
            std::string_view layer);
        /// local: drops every layer's turns at once (the scripts that set them are gone)
        void clearBoneTurns();

        /// Sends a hand (0 left, 1 right) to a target, from wherever it is; no target lets go, over `release` seconds or
        /// the target's own.
        void setHandTarget(std::size_t side, std::optional<HandTarget> target, std::optional<float> release);
        /// What a hand is doing, if it has a target.
        const HandIkState::Hand* getHandTarget(std::size_t side) const;
        /// local: give a bone weight, or take it away again (BoneSpring).
        void setBoneSpring(std::string_view bone, const std::optional<BoneSpring>& spring);
        void setWalkVelocity(const osg::Vec2f& velocity) override { mWalkVelocity = velocity; }
        /// local: takes every spring and the body's shift away (the scripts that set them are gone)
        void releaseBoneSprings();
        /// local: a dead body falls by its weight from here on (FallingBody), over its death animation.
        void dropBody(const BodyDrop& drop);
        /// local: how a dropped body lies, once it does.
        BodyPose getRestingPose() const;
        /// local: move the body over feet that stay planted; model space, units, eased over about `seconds`.
        void setBodyShift(const osg::Vec3f& units, float seconds);
        /// local: a blow or shove (world space, units a second): the bone named, or else the sprung one nearest to `at`,
        /// starts to move with this velocity and those that carry it give way with it.
        void pushBody(const osg::Vec3f& velocity, const osg::Vec3f& at);
        void pushBone(std::string_view bone, const osg::Vec3f& velocity);
        /// local: a twitch: degrees a second about the model's axes.
        void turnBone(std::string_view bone, const osg::Vec3f& degrees);

    public:
        /// The inventory doll and other previews: no foot IK (they are not in the world).
        void setFootIkAllowed(bool allowed) { mFootIkAllowed = allowed; }
        void rebaseFootIk(const osg::Vec3f& movement);

    protected:

        osg::Group* getBoneByName(std::string_view boneName) const;
        void updateHolsteredWeapon(bool showHolsteredWeapons);
        void updateHolsteredShield(bool showCarriedLeft);
        void updateQuiver();
        VFS::Path::Normalized getShieldMesh(const MWWorld::ConstPtr& shield, bool female) const;
        virtual std::string getSheathedShieldMesh(const MWWorld::ConstPtr& shield) const;
        std::string_view getHolsteredWeaponBoneName(const MWWorld::ConstPtr& weapon);

        PartHolderPtr attachMesh(
            VFS::Path::NormalizedView model, std::string_view bonename, const osg::Vec4f* glowColor = nullptr);

        osg::ref_ptr<osg::Node> attach(
            VFS::Path::NormalizedView model, std::string_view bonename, std::string_view bonefilter, bool isLight);

        PartHolderPtr mScabbard;
        PartHolderPtr mHolsteredShield;

    private:
        void addHiddenItemLight(const MWWorld::ConstPtr& item, const ESM::Light* esmLight);
        void removeHiddenItemLight(const MWWorld::ConstPtr& item);
        void resetControllers(osg::Node* node);
        void removeFromSceneImpl();
        void applyFootIkDrop();
        BoneSprings& getSprings();
        void bindBoneSprings();
        void lendBoneSpring(const std::string& bone);

        typedef std::map<MWWorld::ConstPtr, osg::ref_ptr<SceneUtil::LightSource>> ItemLightMap;
        ItemLightMap mItemLights;

        osg::ref_ptr<osg::Group> mSlopeParent;
        osg::ref_ptr<osg::MatrixTransform> mSlopeTransform;
        SceneUtil::CreatureSlope mSlope;
        SceneUtil::CreatureSlope::Params mSlopeParams;
        osg::Vec3f mSlopeNormal{ 0.f, 0.f, 1.f };
        osg::Vec3f mPreviousSlopePosition;
        float mSlopeSink = 0.f;
        float mSlopeSinkResidual = 0.f;
        float mSlopeLogTimer = 0.f;
        bool mSlopeOnTerrain = false;
        bool mSlopeAliveEligible = false; // walking, non-bipedal, non-flying creature
        bool mSlopeUpright = true; // transform currently identity
        bool mSlopeDebug = false;

        enum class FootIkKind
        {
            None,
            Unknown, // a creature not yet seen animated
            Upright, // two legs: NPCs, bipeds, creatures standing up
            AllFours, // four legs, half the slope tilt
        };
        osg::ref_ptr<osg::Group> mFootIkParent;
        osg::ref_ptr<osg::MatrixTransform> mFootIkTransform; // lowers the body
        osg::ref_ptr<FootIkController> mFootIk;
        osg::ref_ptr<FootIkController> mFootIkLast; // the last one built: a rebuilt one takes over its legs
        std::shared_ptr<PostureState> mPostureState;
        osg::ref_ptr<PostureController> mPosture;
        std::shared_ptr<HandIkState> mHands;
        std::shared_ptr<HandIkBones> mHandBones;
        osg::ref_ptr<HandIkController> mHandIk;
        osg::ref_ptr<BoneSprings> mSprings;
        osg::ref_ptr<FallingBody> mFalling;
        osg::Vec2f mWalkVelocity;
        std::size_t mSpringLegs = 0; // the legs foot IK knew of when the springs were bound to the skeleton
        FootIkKind mFootIkKind = FootIkKind::None;
        std::vector<osg::Vec3f> mFootIkHints; // each leg's bend, from its animation
        std::vector<float> mFootIkGround; // ground under each foot, from the body's ground plane, smoothed
        std::vector<osg::Vec3f> mFootIkNormal;
        // where the rays were last cast (the actor's origin and yaw, each probe in model space), what they found and
        // the rotation into model space then: an actor standing still keeps its ground without casting again
        std::vector<osg::Vec3f> mFootIkProbes;
        std::vector<float> mFootIkHit;
        std::vector<osg::Vec3f> mFootIkHitNormal;
        osg::Vec3f mFootIkProbeOrigin;
        osg::Vec3f mFootIkPosition;
        osg::Quat mFootIkToModel;
        osg::Matrix mFootIkToWorld; // model to world (without this transform's lowering), when last probed
        // foot locking (two legs): a planted foot held where it planted until it lifts or drifts too far
        std::vector<char> mFootIkLocked;
        std::vector<osg::Vec3f> mFootIkLock; // world
        std::vector<osg::Vec3f> mFootIkAnkleWorld; // the animated ankle last frame, world
        std::vector<osg::Vec2f> mFootIkSlide; // model space, eased
        std::vector<osg::Vec2f> mFootIkSlideSpeed; // its rate of change (units a second): kept when a lock lets go
        std::vector<float> mFootIkPlantTime; // how long each foot has been planted and still, up to the lock
        float mFootIkProbeYaw = 0.f;
        float mFootIkWeight = 0.f;
        float mFootIkDrop = 0.f; // the lowering now applied
        float mFootIkDropTarget = 0.f; // where the planted feet put the body
        float mFootIkDropEased = 0.f; // the body's lowering, eased towards the target
        float mFootIkScale = 1.f; // hip height / 50
        float mFootIkAge = 0.f;
        float mFootIkHandRatio = 0.f; // hands' height over the hips', summed while a creature is classed
        int mFootIkHandSamples = 0;
        float mFootIkCentre = 0.f; // ground under the body's middle, from its ground plane, smoothed
        float mFootIkCentreHit = 0.f;
        float mFootIkLogTimer = 0.f;
        float mSlopeTiltShare = 1.f;
        bool mFootIkProbed = false;
        bool mFootIkAllowed = true;
    };

}

#endif
