#ifndef OPENMW_MWRENDER_HANDIKCONTROLLER_H
#define OPENMW_MWRENDER_HANDIKCONTROLLER_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/Quat>
#include <osg/Vec3f>
#include <osg/observer_ptr>

#include <components/sceneutil/nodecallback.hpp>

#include "handiksolver.hpp"

namespace MWRender
{
    /// What one hand is asked to meet (animation.setHandTarget). Points and directions are in the axes of the frame,
    /// but for mFollow and mElbow, which are in the actor's, the first measured from the shoulder.
    struct HandTarget
    {
        enum class Frame
        {
            World,
            Actor, // the actor itself: its place and heading
            ActorBone, // a bone or attachment of its own
            Object, // another object: its place and turn, not its scale
            ObjectBone, // a bone of another actor
        };
        enum class Touch
        {
            Palm,
            Fingers,
            Grip, // the middle of what a closing hand holds
            Wrist,
        };

        Frame mFrame = Frame::World;
        std::string mBone; // of the actor itself, in lower case
        osg::observer_ptr<const osg::Node> mNode; // of another object

        osg::Vec3f mPosition;
        std::optional<osg::Vec3f> mTo; // the hand may slide along the line from mPosition to here
        std::optional<osg::Vec3f> mFollow; // the point it keeps level with as it slides along that line or the surface
        float mSwing = 0.f; // how much that point goes ahead and back with the animation's own swing of the arm, 0 to 1
        float mStick = 0.f; // planted instead: it stays where it came down until that point is this far on, then steps
        bool mMeets = false; // the surface is on its way: the hand waits for it at that point
        std::optional<osg::Vec3f> mNormal; // out of the surface: the palm lies against it
        std::optional<osg::Vec3f> mPalm; // where the palm faces, unless it lies flat on the surface
        std::optional<osg::Vec3f> mFingers; // where they point
        std::optional<osg::Vec3f> mElbow; // where it points

        Touch mTouch = Touch::Palm;
        float mTurn = 1.f;
        float mWeight = 1.f;
        float mSeconds = 0.3f; // about the time to get there
        float mRelease = 0.3f; // and back
        std::optional<float> mCurl; // degrees each finger joint bends; none: as the animation has them
        int mBelow = 6; // gives way to an animation of this priority on the arm or torso
        std::string mGroup; // only while this animation plays on the arm
        bool mPin = false; // given in the axes of the world; the frame carries it from where that is now
        bool mToward = false; // out of reach, the hand goes for it along the line of sight instead of letting go
    };

    /// What the hands are doing, by hand (left, right). It outlives the controllers, which are rebuilt with every
    /// change of animation, and the player's shadow body shares it with the body in view.
    struct HandIkState
    {
        struct Hand
        {
            std::optional<HandTarget> mTarget;
            std::optional<HandTarget> mPrevious; // replaced since the last frame
            bool mReleased = true;
            double mTime = -1.0; // when it last moved on; none for a hand without a target
            bool mLetGo = false; // out of reach, until back well within it
            bool mAimed = false;
            bool mTouches = false; // there, and so is the surface
            std::optional<osg::Vec3f> mPlanted; // where a sticking hand came down, in the target's frame
            osg::Vec3f mAt; // the point aimed at in this frame, in model space
            float mLevel = 0.f; // of the shoulder, without its rise and fall at every step
            float mWeight = 0.f; // how far the hand has come from the animation to its target
            float mWeightSpeed = 0.f;
            float mWeightLead = 0.f; // on its way ahead of it, so the hand eases out of rest; likewise below
            HandIk::Shape mGoal; // the arm at full weight, the change below included
            // A changed target: what is left of the way from the last one
            osg::Vec3f mOffset;
            osg::Vec3f mOffsetSpeed;
            osg::Vec3f mOffsetLead;
            osg::Quat mHandOffset;
            float mSwivelOffset = 0.f;
            float mRollOffset = 0.f;
            float mTurnLeft = 0.f; // of the three turns above, from 1 to 0
            float mTurnLeftSpeed = 0.f;
            float mTurnLead = 0.f;
            osg::Vec3f mLift; // off the surface while the hand travels
            float mCurl = 0.f;
            float mCurlSpeed = 0.f;
            float mCurlWeight = 0.f;
            float mCurlWeightSpeed = 0.f;
            osg::Vec3f mShrug; // the collarbone's turn at full weight, its axis times its angle
            osg::Vec3f mShrugSpeed;
            float mStretch = 0.f; // the way from the shoulder over the arm's length
            osg::Matrix mToWorld; // the hand bone's, as last drawn
            osg::Vec3f mPlace; // of its touching part in the world, likewise
        };
        std::array<Hand, 2> mHands;
    };

    /// The bones turned in the last frame, and the animation's matrices to give back before it poses them again: a bone
    /// no animation poses would pile the turns up, and a blend between animations starts from the bones as they are.
    struct HandIkBones
    {
        struct Bone
        {
            osg::ref_ptr<osg::MatrixTransform> mNode;
            osg::Matrix mAnimated;
        };
        std::vector<Bone> mBones;

        void write(osg::MatrixTransform& node, const osg::Matrix& matrix);
        void restore();
    };

    /// Hands on what they touch: runs last on the root bone, after the animation, posture, look and foot IK have posed
    /// the skeleton, and bends each asked arm so its hand meets its target in this same frame.
    class HandIkController : public SceneUtil::NodeCallback<HandIkController>
    {
    public:
        struct Finger
        {
            osg::ref_ptr<osg::MatrixTransform> mNode;
            int mDigit = 0; // 0 is the thumb
            int mJoint = 0; // 0 is the knuckle
        };
        struct Arm
        {
            osg::ref_ptr<osg::MatrixTransform> mClavicle; // the upper arm's parent; none: the shoulder stays
            osg::ref_ptr<osg::MatrixTransform> mUpperArm;
            osg::ref_ptr<osg::MatrixTransform> mForearm;
            osg::ref_ptr<osg::MatrixTransform> mHand;
            std::vector<Finger> mFingers; // knuckles before tips
            int mPriority = 0; // of the animation on this arm or on the torso, whichever is higher
            std::string mGroup; // the animation on this arm
        };

        /// `eyes`: the bone it looks from, for targets out of reach.
        HandIkController(osg::Group* modelRoot, osg::MatrixTransform* eyes, std::shared_ptr<HandIkState> state,
            std::shared_ptr<HandIkBones> bones, std::array<Arm, 2> arms, std::string actor);

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

    private:
        struct Frame // of one update
        {
            double mTime = 0.0;
            float mDuration = 0.f; // since the hand last moved on
            bool mLeads = false; // moves the hand on (the body that comes second in a frame only follows it)
            const osg::Node* mSceneRoot = nullptr;
            osg::Matrix mToWorld; // the model's
            osg::Matrix mToModel; // the world's
        };

        void solve(std::size_t side, Frame frame);
        HandIk::Shape advance(HandIkState::Hand& hand, std::size_t side, const osg::Vec3f& collar,
            const HandIk::Arm& animated, const HandIk::Shape& from, const Frame& frame);
        std::optional<osg::Matrix> frameToModel(const HandTarget& target, std::size_t side, const Frame& frame);
        void pin(HandTarget& target, std::size_t side, const Frame& frame);
        struct Wanted
        {
            HandIk::Target mTarget;
            osg::Matrix mToModel; // from the frame of the hand's target
            bool mMet = true; // the surface is there
        };
        std::optional<Wanted> inModel(
            const HandTarget& target, std::size_t side, const osg::Vec3f& shoulder, const Frame& frame);
        void plant(HandIkState::Hand& hand, Wanted& wanted, const Frame& frame) const;
        std::optional<osg::Vec3f> fingertips(const HandTarget& target, const Arm& arm) const;
        osg::Vec3f touchingPart(const HandTarget& target, const Arm& arm) const;
        void poseFingers(const HandIkState::Hand& hand, const Arm& arm);

        osg::observer_ptr<osg::Group> mModelRoot;
        osg::ref_ptr<osg::MatrixTransform> mEyes;
        std::shared_ptr<HandIkState> mState;
        std::shared_ptr<HandIkBones> mBones;
        std::array<Arm, 2> mArms;
        std::string mActor; // for the log
        std::array<std::string, 2> mFrameBoneNames;
        std::array<osg::observer_ptr<osg::MatrixTransform>, 2> mFrameBones;
    };
}

#endif
