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

    osg::Matrix FootIkController::chainMatrix(const osg::Node* node, const osg::Node* ancestor)
    {
        return modelMatrix(node, ancestor);
    }

    void FootIkController::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        // The bones below take their animated pose first.
        traverse(node, nv);
        if (!mActive)
            return;

        for (Leg& leg : mLegs)
        {
            if (leg.mLift < 0.01f && leg.mSlide.length2() < 1e-4f && leg.mTilt.zeroRotation())
            {
                leg.mAnimatedAnkle = modelMatrix(leg.mFoot, mModelRoot).getTrans();
                leg.mAnimatedValid = true;
                continue;
            }
            // Bones between the joints (a guar's horselink, twist bones) ride as animated: the calf is solved in the
            // thigh's frame and the foot in the calf's, through them.
            const osg::Matrix calfLinks = chainMatrix(leg.mCalf->getParent(0), leg.mThigh);
            const osg::Matrix footLinks = chainMatrix(leg.mFoot->getParent(0), leg.mCalf);
            FootIk::LegPose pose{ leg.mThigh->getMatrix(), leg.mCalf->getMatrix() * calfLinks,
                leg.mFoot->getMatrix() * footLinks };
            const osg::Matrix parent = modelMatrix(leg.mThigh->getParent(0), mModelRoot);
            leg.mAnimatedAnkle
                = FootIk::solveLeg(parent, pose, osg::Vec3f(leg.mSlide.x(), leg.mSlide.y(), leg.mLift), leg.mTilt,
                    leg.mBendHint);
            leg.mAnimatedValid = true;
            // Only the rotations change: each frame the keyframe controllers set them afresh from the animation.
            leg.mThigh->setMatrix(pose.mThigh);
            leg.mCalf->setMatrix(pose.mCalf * osg::Matrix::inverse(calfLinks));
            leg.mFoot->setMatrix(pose.mFoot * osg::Matrix::inverse(footLinks));
        }
    }
}
