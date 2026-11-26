#include "posturecontroller.hpp"

#include <algorithm>
#include <cmath>

#include <osg/FrameStamp>
#include <osg/NodeVisitor>

#include "footikcontroller.hpp"

namespace MWRender
{
    PostureController::PostureController(const osg::Node* modelRoot, std::shared_ptr<PostureState> state,
        const std::map<std::string, osg::ref_ptr<osg::MatrixTransform>>& bones)
        : mModelRoot(modelRoot)
        , mState(std::move(state))
    {
        for (const auto& [name, node] : bones)
        {
            Bone bone;
            bone.mName = name;
            bone.mNode = node;
            for (const osg::Node* n = node.get(); n != nullptr && n != modelRoot;
                 n = n->getNumParents() > 0 ? n->getParent(0) : nullptr)
                ++bone.mDepth;
            mBones.push_back(bone);
        }
        std::sort(mBones.begin(), mBones.end(), [](const Bone& a, const Bone& b) { return a.mDepth < b.mDepth; });
    }

    void PostureController::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        traverse(node, nv);

        const double now = nv->getFrameStamp() ? nv->getFrameStamp()->getSimulationTime() : 0.0;
        const float dt = mLastTime < 0.0 ? 0.f : static_cast<float>(std::clamp(now - mLastTime, 0.0, 0.25));
        mLastTime = now;

        for (Bone& bone : mBones)
        {
            auto found = mState->mTurns.find(bone.mName);
            if (found == mState->mTurns.end())
                continue;
            PostureState::Turn& turn = found->second;
            // eased toward the target: about `seconds` to get there
            const float tau = std::max(turn.mSeconds / 3.f, 1e-3f);
            turn.mCurrent.slerp(1.f - std::exp(-dt / tau), turn.mCurrent, turn.mTarget);

            // the animation's pose this frame: a bone no clip poses keeps what was written, so start from its base
            osg::Matrix local = bone.mNode->getMatrix();
            if (bone.mHasWritten && local == bone.mWritten)
                local = bone.mBase;
            else
                bone.mBase = local;

            osg::Quat::value_type angle;
            osg::Vec3f axis;
            turn.mCurrent.getRotate(angle, axis);
            if (std::abs(angle) < 1e-4)
            {
                if (bone.mHasWritten)
                {
                    bone.mNode->setMatrix(local);
                    bone.mHasWritten = false;
                }
                continue;
            }
            // turned in model space about its own pivot (row vectors: the bone's matrix, then its parent's)
            const osg::Matrix parent = FootIkController::modelMatrix(bone.mNode->getParent(0), mModelRoot);
            osg::Matrix model = local * parent;
            const osg::Vec3f at = model.getTrans();
            model.setTrans(osg::Vec3f());
            model = model * osg::Matrix::rotate(turn.mCurrent);
            model.setTrans(at);
            const osg::Matrix written = model * osg::Matrix::inverse(parent);
            bone.mNode->setMatrix(written);
            bone.mWritten = written;
            bone.mHasWritten = true;
        }
    }
}
