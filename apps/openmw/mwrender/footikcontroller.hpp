#ifndef OPENMW_MWRENDER_FOOTIKCONTROLLER_H
#define OPENMW_MWRENDER_FOOTIKCONTROLLER_H

#include <optional>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/Quat>
#include <osg/Vec3f>

#include <components/sceneutil/nodecallback.hpp>

namespace MWRender
{
    /// Feet on the ground they stand on (slopes, stairs). Runs on the root bone: it lets the animation pose the
    /// skeleton first (traversing the bones), then bends each leg so its ankle moves up by its lift and turns the foot
    /// by its tilt, before any skinned part reads the bones (NPCs; a creature whose mesh comes first shows it a frame
    /// later, like its animation). ActorAnimation::updateFootIk sets lifts and tilts.
    class FootIkController : public SceneUtil::NodeCallback<FootIkController>
    {
    public:
        struct Plant
        {
            osg::Vec3f mWorld;
            osg::Vec3f mFootLocal;
        };

        struct Leg
        {
            osg::ref_ptr<osg::MatrixTransform> mThigh;
            osg::ref_ptr<osg::MatrixTransform> mCalf;
            osg::ref_ptr<osg::MatrixTransform> mFoot;
            osg::ref_ptr<osg::MatrixTransform> mToe; // may be null
            osg::Vec3f mBendHint{ 0.f, 1.f, 0.f }; // the way the knee bends when the leg is nearly straight
            bool mFront = false; // a front leg (upper arm, forearm, hand)
            float mLift = 0.f;
            float mLiftTarget = 0.f; // mLift eases towards it
            float mClearance = 0.f; // the swing's share of lift, also above a predicted edge
            osg::Vec2f mSlide; // model space: a locked foot held where it planted
            std::optional<Plant> mPlant;
            osg::Quat mTilt;
            osg::Vec3f mAnimatedAnkle; // model space, before the last solve
            bool mAnimatedValid = false; // mAnimatedAnkle comes from a frame the bones were posed
            float mRestHeight = 1e9f; // the lowest the animated ankle goes, slowly forgotten
            osg::Vec3f mHipOffset; // the hip drop last put on the thigh (its parent's frame)
            osg::Vec3f mHipWritten; // the thigh's position as last written
        };

        FootIkController(const osg::Node* modelRoot, const std::vector<Leg>& legs);

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

        std::vector<Leg>& getLegs() { return mLegs; }
        void setActive(bool active) { mActive = active; }
        bool isActive() const { return mActive; }
        float getHipDrop() const { return mHipDrop; }
        /// Take over another controller's leg state (lifts, holds, tilts, what was learnt of the animation) when it is
        /// rebuilt on the same bones: a fresh one dropped the feet to the bare animation for a frame, several times a
        /// second in a fight (QA trace 2026-11-26).
        void takeOver(const FootIkController& previous);
        /// First person: the body's drop goes on the hips (thighs) alone, so the upper body (arms, weapon) stays.
        void setHipDrop(float drop) { mHipDrop = drop; }

        /// Model-space matrix of a bone (the product of its and its parents' matrices up to the model root).
        static osg::Matrix modelMatrix(const osg::Node* node, const osg::Node* modelRoot);

        /// A bone's matrix in an ancestor's frame (the product of its and its parents' matrices below the ancestor;
        /// identity for the ancestor itself).
        static osg::Matrix chainMatrix(const osg::Node* node, const osg::Node* ancestor);

    private:
        osg::Vec2f plantedSlide(const Leg& leg) const;
        const osg::Node* mModelRoot;
        std::vector<Leg> mLegs;
        bool mActive = false;
        float mHipDrop = 0.f;
    };
}

#endif
