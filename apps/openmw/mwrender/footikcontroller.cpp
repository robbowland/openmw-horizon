#include "footikcontroller.hpp"

#include "footiksolver.hpp"

namespace MWRender
{
    FootIkController::FootIkController(const osg::Node* modelRoot, const std::vector<Leg>& legs)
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

        for (Leg& leg : mLegs)
        {
            if (leg.mLift < 0.01f && leg.mTilt.zeroRotation())
            {
                leg.mAnimatedAnkle = modelMatrix(leg.mFoot, mModelRoot).getTrans();
                leg.mAnimatedValid = true;
                continue;
            }
            // A horselink rides with the calf: the foot's place in the calf's frame goes through it.
            const osg::Matrix link = leg.mLink ? leg.mLink->getMatrix() : osg::Matrix();
            FootIk::LegPose pose{ leg.mThigh->getMatrix(), leg.mCalf->getMatrix(), leg.mFoot->getMatrix() * link };
            const osg::Matrix parent = modelMatrix(leg.mThigh->getParent(0), mModelRoot);
            leg.mAnimatedAnkle
                = FootIk::solveLeg(parent, pose, osg::Vec3f(0.f, 0.f, leg.mLift), leg.mTilt, leg.mBendHint);
            leg.mAnimatedValid = true;
            // Only the rotations change: each frame the keyframe controllers set them afresh from the animation.
            leg.mThigh->setMatrix(pose.mThigh);
            leg.mCalf->setMatrix(pose.mCalf);
            leg.mFoot->setMatrix(leg.mLink ? pose.mFoot * osg::Matrix::inverse(link) : pose.mFoot);
        }
    }
}
