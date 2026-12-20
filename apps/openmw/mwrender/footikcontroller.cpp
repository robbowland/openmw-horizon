#include "footikcontroller.hpp"

#include "footiksolver.hpp"

namespace MWRender
{
    FootIkController::FootIkController(const osg::Node* modelRoot, const std::vector<Leg>& legs)
        : mModelRoot(modelRoot)
        , mLegs(legs)
    {
    }

    void FootIkController::takeOver(const FootIkController& previous)
    {
        mActive = previous.mActive;
        mHipDrop = previous.mHipDrop;
        if (previous.mLegs.size() != mLegs.size())
            return;
        for (std::size_t i = 0; i < mLegs.size(); ++i)
        {
            Leg& leg = mLegs[i];
            const Leg& old = previous.mLegs[i];
            if (old.mFront != leg.mFront)
                continue;
            // the same leg (legs come left, right, hind before front): a skeleton rebuilt with new bones keeps them
            leg.mLift = old.mLift;
            leg.mLiftTarget = old.mLiftTarget;
            leg.mClearance = old.mClearance;
            leg.mSlide = old.mSlide;
            leg.mPlant = old.mPlant;
            leg.mTilt = old.mTilt;
            leg.mAnimatedAnkle = old.mAnimatedAnkle;
            leg.mAnimatedValid = old.mAnimatedValid;
            leg.mRestHeight = old.mRestHeight;
            // the hip drop sits on the thigh bone itself
            if (old.mThigh == leg.mThigh)
            {
                leg.mHipOffset = old.mHipOffset;
                leg.mHipWritten = old.mHipWritten;
            }
        }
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

    osg::Vec2f FootIkController::plantedSlide(const Leg& leg) const
    {
        // The parent and the animated ankle both moved since mechanics sampled the lock.
        const auto paths = mModelRoot->getParentalNodePaths();
        if (paths.empty())
            return leg.mSlide;
        const auto foot = modelMatrix(leg.mFoot, mModelRoot);
        const auto target = leg.mPlant->mWorld * osg::Matrix::inverse(osg::computeLocalToWorld(paths[0]));
        const osg::Vec3f pull = target - leg.mPlant->mFootLocal * foot;
        const osg::Vec2f held(pull.x(), pull.y());
        // Hand back to the existing release spring as the heel rises, before toe-off.
        const float rise = foot.getTrans().z() - leg.mRestHeight;
        const float t = std::clamp((rise - 1.f) / 5.f, 0.f, 1.f);
        return held + (leg.mSlide - held) * (t * t * (3.f - 2.f * t));
    }

    void FootIkController::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        // The bones below take their animated pose first.
        traverse(node, nv);
        const float hipDrop = mActive ? mHipDrop : 0.f;
        for (Leg& leg : mLegs)
        {
            // The hip drop (first person): the thigh lowered in model space. A thigh without translation keys keeps
            // what was written last frame: that offset comes off first.
            osg::Matrix thighMatrix = leg.mThigh->getMatrix();
            osg::Vec3f thighAt = thighMatrix.getTrans();
            if (leg.mHipOffset.length2() > 0.f && (thighAt - leg.mHipWritten).length2() < 1e-6f)
                thighAt -= leg.mHipOffset;
            leg.mHipOffset = osg::Vec3f();
            if (hipDrop != 0.f)
                leg.mHipOffset = osg::Matrix::transform3x3(osg::Vec3f(0.f, 0.f, hipDrop),
                    osg::Matrix::inverse(modelMatrix(leg.mThigh->getParent(0), mModelRoot)));
            if (thighAt + leg.mHipOffset != thighMatrix.getTrans())
            {
                thighMatrix.setTrans(thighAt + leg.mHipOffset);
                leg.mThigh->setMatrix(thighMatrix);
            }
            leg.mHipWritten = thighMatrix.getTrans();
        }
        if (!mActive)
            return;

        for (Leg& leg : mLegs)
        {
            const osg::Vec2f slide = leg.mPlant ? plantedSlide(leg) : leg.mSlide;
            if (hipDrop == 0.f && leg.mLift < 0.01f && slide.length2() < 1e-4f && leg.mTilt.zeroRotation())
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
                = FootIk::solveLeg(parent, pose, osg::Vec3f(slide.x(), slide.y(), leg.mLift), leg.mTilt,
                      leg.mBendHint)
                - osg::Vec3f(0.f, 0.f, hipDrop);
            leg.mAnimatedValid = true;
            // Only the rotations change: each frame the keyframe controllers set them afresh from the animation.
            leg.mThigh->setMatrix(pose.mThigh);
            leg.mHipWritten = pose.mThigh.getTrans();
            leg.mCalf->setMatrix(pose.mCalf * osg::Matrix::inverse(calfLinks));
            leg.mFoot->setMatrix(pose.mFoot * osg::Matrix::inverse(footLinks));
        }
    }
}
