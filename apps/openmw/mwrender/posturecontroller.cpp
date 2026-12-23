#include "posturecontroller.hpp"

#include <algorithm>
#include <cmath>

#include <osg/FrameStamp>
#include <osg/NodeVisitor>

#include <components/misc/strings/lower.hpp>

#include "footikcontroller.hpp"

namespace MWRender
{
    namespace
    {
        // Moves each layer toward its target (about `seconds` to get there), forgets those eased out, and returns their
        // turns one after another.
        osg::Quat easeLayers(PostureState::Layers& layers, float dt)
        {
            osg::Quat total;
            for (auto it = layers.begin(); it != layers.end();)
            {
                PostureState::Turn& turn = it->second;
                const float tau = std::max(turn.mSeconds / 3.f, 1e-3f);
                turn.mCurrent.slerp(1.f - std::exp(-dt / tau), turn.mCurrent, turn.mTarget);
                if (turn.mReleased && std::abs(turn.mCurrent.w()) > 1.0 - 1e-9)
                {
                    it = layers.erase(it);
                    continue;
                }
                total = total * turn.mCurrent;
                ++it;
            }
            return total;
        }
    }

    bool PostureState::setTurn(
        std::string_view bone, const std::optional<osg::Vec3f>& degrees, float seconds, std::string_view layer)
    {
        const auto [entry, isNew] = mBones.try_emplace(Misc::StringUtils::lowerCase(bone));
        Layers& layers = entry->second;
        auto found = layers.find(layer);
        if (found == layers.end())
        {
            if (!degrees)
                return isNew;
            found = layers.try_emplace(std::string(layer)).first;
        }
        Turn& turn = found->second;
        turn.mSeconds = std::max(seconds, 0.f);
        turn.mReleased = !degrees;
        turn.mTarget = osg::Quat();
        if (degrees)
        {
            const osg::Vec3f r = *degrees * static_cast<float>(osg::PI / 180.0);
            turn.mTarget = osg::Quat(r.x(), osg::Vec3f(1.f, 0.f, 0.f), r.y(), osg::Vec3f(0.f, 1.f, 0.f), r.z(),
                osg::Vec3f(0.f, 0.f, 1.f));
        }
        if (turn.mSeconds <= 0.f)
            turn.mCurrent = turn.mTarget;
        return isNew;
    }

    PostureController::PostureController(const osg::Node* modelRoot, std::shared_ptr<PostureState> state,
        const std::map<std::string, osg::ref_ptr<osg::MatrixTransform>>& bones)
        : mModelRoot(modelRoot)
        , mState(std::move(state))
    {
        for (const auto& [name, node] : bones)
        {
            Bone bone;
            bone.mLayers = &mState->mBones.find(name)->second;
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
            if (bone.mLayers->empty() && !bone.mHasWritten)
                continue;
            const osg::Quat turn = easeLayers(*bone.mLayers, dt);

            // the animation's pose this frame: a bone no clip poses keeps what was written, so start from its base
            osg::Matrix local = bone.mNode->getMatrix();
            if (bone.mHasWritten && local == bone.mWritten)
                local = bone.mBase;
            else
                bone.mBase = local;

            osg::Quat::value_type angle;
            osg::Vec3f axis;
            turn.getRotate(angle, axis);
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
            model = model * osg::Matrix::rotate(turn);
            model.setTrans(at);
            const osg::Matrix written = model * osg::Matrix::inverse(parent);
            bone.mNode->setMatrix(written);
            bone.mWritten = written;
            bone.mHasWritten = true;
        }
    }
}
