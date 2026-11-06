#include "footikcontroller.hpp"

#include "footiksolver.hpp"

namespace MWRender
{
    FootIkController::FootIkController(const osg::Node* modelRoot, const std::array<Leg, 2>& legs)
        : mModelRoot(modelRoot)
        , mLegs(legs)
    {
    }

    osg::Matrix FootIkController::modelMatrix(const osg::Node* node, const osg::Node* modelRoot)
    {
        osg::Matrix matrix;
        while (node != nullptr && node != modelRoot)
        {
            if (const osg::Transform* transform = node->asTransform())
                if (const osg::MatrixTransform* matrixTransform = transform->asMatrixTransform())
                    matrix.postMult(matrixTransform->getMatrix());
            node = node->getNumParents() > 0 ? node->getParent(0) : nullptr;
        }
        return matrix;
    }

    void FootIkController::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        // The bones below take their animated pose first.
        traverse(node, nv);
        if (!mActive)
            return;

        // Morrowind models face +Y; a straight leg bends its knee forward.
        const osg::Vec3f forward(0.f, 1.f, 0.f);
        for (Leg& leg : mLegs)
        {
            if (leg.mLift < 0.01f && leg.mTilt.zeroRotation())
            {
                leg.mAnimatedAnkle = modelMatrix(leg.mFoot, mModelRoot).getTrans();
                continue;
            }
            FootIk::LegPose pose{ leg.mThigh->getMatrix(), leg.mCalf->getMatrix(), leg.mFoot->getMatrix() };
            const osg::Matrix parent = modelMatrix(leg.mThigh->getParent(0), mModelRoot);
            leg.mAnimatedAnkle = FootIk::solveLeg(parent, pose, osg::Vec3f(0.f, 0.f, leg.mLift), leg.mTilt, forward);
            // Only the rotations change: each frame the keyframe controllers set them afresh from the animation.
            leg.mThigh->setMatrix(pose.mThigh);
            leg.mCalf->setMatrix(pose.mCalf);
            leg.mFoot->setMatrix(pose.mFoot);
        }
    }
}
