#include "fallingbody.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include <osg/NodeVisitor>
#include <osg/Transform>

#include <components/misc/strings/algorithm.hpp>

#include "footikcontroller.hpp"

namespace MWRender
{
    namespace
    {
        // How far a joint may leave the pose of its death, by the end of the bone's name; radians.
        constexpr std::array<std::pair<std::string_view, float>, 9> sBends{ {
            { "Spine", 0.3f },
            { "Spine1", 0.3f },
            { "Spine2", 0.3f },
            { "Neck", 0.5f },
            { "Clavicle", 0.2f },
            { "UpperArm", 0.9f },
            { "Thigh", 0.8f },
            { "Forearm", 1.2f },
            { "Calf", 1.2f },
        } };
        constexpr float sBend = 0.45f; // tails, hands, feet, and bones with names of their own
        constexpr int sFollowed = 3; // frames of the clip that tell how the limbs move in it

        bool isHinge(std::string_view bone)
        {
            return Misc::StringUtils::ciFind(bone, "Bip01") != std::string_view::npos
                && (Misc::StringUtils::ciEndsWith(bone, "Calf") || Misc::StringUtils::ciEndsWith(bone, "Forearm"));
        }

        std::vector<LimpBody::Joint> makeLimp(std::span<const BodyJoint> joints)
        {
            std::vector<LimpBody::Joint> limp;
            for (const BodyJoint& joint : joints)
            {
                const auto known = std::ranges::find_if(
                    sBends, [&](const auto& bend) { return Misc::StringUtils::ciEndsWith(joint.mName, bend.first); });
                // a skeleton in several pieces holds together all the same
                const std::size_t parent = joint.mParent.value_or(limp.empty() ? LimpBody::sNone : 0);
                limp.push_back({ parent, joint.mGirth, known == sBends.end() ? sBend : known->second,
                    joint.mParent && isHinge(joint.mName) });
            }
            for (std::size_t i = 0; i < joints.size(); ++i)
                if (joints[i].mTip)
                    limp.push_back({ i, joints[i].mGirth, sBend, false });
            return limp;
        }

        /// From the space of a node to that of one above it, or to the world.
        osg::Matrix getMatrix(const osg::Node* node, const osg::Node* above = nullptr)
        {
            osg::Matrix matrix;
            for (; node != nullptr && node != above && node->asCamera() == nullptr;
                node = node->getNumParents() > 0 ? node->getParent(0) : nullptr)
                if (const osg::Transform* transform = node->asTransform())
                {
                    osg::Matrix local;
                    transform->computeLocalToWorldMatrix(local, nullptr);
                    matrix.postMult(local);
                }
            return matrix;
        }

        osg::Quat getTurn(osg::Matrix matrix)
        {
            for (int row = 0; row < 3; ++row)
            {
                osg::Vec3d axis(matrix(row, 0), matrix(row, 1), matrix(row, 2));
                axis.normalize();
                for (int i = 0; i < 3; ++i)
                    matrix(row, i) = axis[i];
            }
            return matrix.getRotate();
        }
    }

    FallingBody::FallingBody(const osg::Group* actor, const osg::Group* modelRoot, std::span<const BodyJoint> joints,
        LimpBody::FindGround findGround, const BodyDrop& drop)
        : mActor(actor)
        , mModelRoot(modelRoot)
        , mBody(makeLimp(joints), std::move(findGround))
        , mDrop(drop)
        , mLies(!drop.mPose.empty())
    {
        for (const BodyJoint& joint : joints)
        {
            const auto lies = drop.mPose.find(joint.mName);
            if (mLies && lies == drop.mPose.end())
                continue; // the model has changed since
            if (joint.mTip)
                mTips.push_back({ mBones.size(),
                    getTurn(getMatrix(joint.mNode)).inverse() * osg::Vec3d(*joint.mTip - joint.mPosition) });
            // the scene keeps its nodes writable; the finder only reads them
            osg::Transform* transform = const_cast<osg::Node*>(joint.mNode)->asTransform();
            mBones.push_back({ LayerBone(transform->asMatrixTransform()), {}, mLies ? lies->second : osg::Matrix() });
        }
        mPose.resize(mBones.size() + mTips.size());
    }

    void FallingBody::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        for (Bone& bone : mBones)
            bone.mLayer.restore();
        traverse(node, nv); // the death goes on

        const double now = nv->getFrameStamp() ? nv->getFrameStamp()->getSimulationTime() : 0.0;
        const float seconds = mLastTime < 0.0 ? 0.f : static_cast<float>(std::clamp(now - mLastTime, 0.0, 0.1));
        mLastTime = now;
        if (mLies)
        {
            writePose();
            return;
        }

        readPose();
        mBody.follow(mPose, seconds);
        if (!mBody.isLimp() && seconds > 0.f && ++mFollowed == sFollowed)
        {
            mBody.letGo(mDrop.mSeconds);
            mBody.carry(mDrop.mVelocity);
            mBody.push(mDrop.mPush, mDrop.mPushedAt);
        }
        mBody.fall(seconds);
        if (mBody.isLimp())
        {
            layDown();
            writePose();
        }
        mLies = mBody.isAtRest();
    }

    BodyPose FallingBody::getRestingPose() const
    {
        BodyPose pose;
        if (mLies)
            for (const Bone& bone : mBones)
                pose.emplace(bone.mLayer.mNode->getName(), bone.mFallen);
        return pose;
    }

    void FallingBody::readPose()
    {
        const osg::Matrix world = getMatrix(mModelRoot.get());
        const osg::Quat turn = getTurn(world);
        for (std::size_t i = 0; i < mBones.size(); ++i)
        {
            Bone& bone = mBones[i];
            bone.mDrawn = FootIkController::modelMatrix(bone.mLayer.mNode, mModelRoot.get());
            mPose[i] = osg::Matrix::rotate(getTurn(bone.mDrawn) * turn);
            mPose[i].setTrans(bone.mDrawn.getTrans() * world);
        }
        for (std::size_t i = 0; i < mTips.size(); ++i)
        {
            osg::Matrix& pose = mPose[mBones.size() + i];
            pose = mPose[mTips[i].mBone];
            pose.preMultTranslate(mTips[i].mOffset);
        }
    }

    void FallingBody::layDown()
    {
        const osg::Matrix world = getMatrix(mModelRoot.get());
        const osg::Matrix toModel = osg::Matrix::inverse(world);
        const osg::Matrix toActor = getMatrix(mModelRoot.get(), mActor.get());
        const osg::Quat turn = getTurn(world);
        for (std::size_t i = 0; i < mBones.size(); ++i)
        {
            osg::Matrix fallen = mBones[i].mDrawn;
            fallen.setTrans(osg::Vec3d());
            fallen.postMultRotate(turn * mBody.getTurn(i) * turn.inverse());
            fallen.setTrans(osg::Vec3d(mBody.getPlace(i)) * toModel);
            mBones[i].mFallen = fallen * toActor;
        }
    }

    void FallingBody::writePose()
    {
        for (Bone& bone : mBones) // a parent has its own pose by now
            bone.mLayer.write(
                bone.mFallen * osg::Matrix::inverse(getMatrix(bone.mLayer.mNode->getParent(0), mActor.get())));
    }
}
