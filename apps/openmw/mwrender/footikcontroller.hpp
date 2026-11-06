#ifndef OPENMW_MWRENDER_FOOTIKCONTROLLER_H
#define OPENMW_MWRENDER_FOOTIKCONTROLLER_H

#include <array>

#include <osg/MatrixTransform>
#include <osg/Quat>
#include <osg/Vec3f>

#include <components/sceneutil/nodecallback.hpp>

namespace MWRender
{
    /// Feet on the ground they stand on (slopes, stairs). Runs on the root bone: it lets the animation pose the
    /// skeleton first (traversing the bones), then bends each leg so its ankle moves up by its lift and turns the foot
    /// by its tilt, before any skinned part reads the bones. ActorAnimation::updateFootIk sets lifts and tilts.
    class FootIkController : public SceneUtil::NodeCallback<FootIkController>
    {
    public:
        struct Leg
        {
            osg::ref_ptr<osg::MatrixTransform> mThigh;
            osg::ref_ptr<osg::MatrixTransform> mCalf;
            osg::ref_ptr<osg::MatrixTransform> mFoot;
            osg::ref_ptr<osg::MatrixTransform> mToe; // may be null
            float mLift = 0.f;
            osg::Quat mTilt;
            osg::Vec3f mAnimatedAnkle; // model space, before the last solve
        };

        FootIkController(const osg::Node* modelRoot, const std::array<Leg, 2>& legs);

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

        std::array<Leg, 2>& getLegs() { return mLegs; }
        void setActive(bool active) { mActive = active; }

        /// Model-space matrix of a bone (the product of its and its parents' matrices up to the model root).
        static osg::Matrix modelMatrix(const osg::Node* node, const osg::Node* modelRoot);

    private:
        const osg::Node* mModelRoot;
        std::array<Leg, 2> mLegs;
        bool mActive = false;
    };
}

#endif
