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

        /// A foot is one piece: of its toes, the joint that all others hang from is enough.
        bool isToe(std::string_view bone)
        {
            return Misc::StringUtils::ciFind(bone, "Toe") != std::string_view::npos
                && !Misc::StringUtils::ciEndsWith(bone, "Toe0");
        }

        std::vector<BodyJoint> dropToes(std::span<const BodyJoint> joints)
        {
            std::vector<BodyJoint> kept;
            std::vector<std::size_t> places(joints.size(), LimpBody::sNone);
            for (std::size_t i = 0; i < joints.size(); ++i)
            {
                if (isToe(joints[i].mName))
                    continue;
                BodyJoint joint = joints[i];
                if (joint.mParent)
                    joint.mParent = places[*joint.mParent];
                places[i] = kept.size();
                kept.push_back(std::move(joint));
            }
            return kept;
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
            return limp;
        }

        osg::Matrix getWorldMatrix(const osg::Node* node)
        {
            osg::Matrix world;
            for (; node != nullptr && node->asCamera() == nullptr;
                node = node->getNumParents() > 0 ? node->getParent(0) : nullptr)
                if (const osg::Transform* transform = node->asTransform())
                {
                    osg::Matrix local;
                    transform->computeLocalToWorldMatrix(local, nullptr);
                    world.postMult(local);
                }
            return world;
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

    FallingBody::FallingBody(const osg::Group* modelRoot, std::span<const BodyJoint> joints,
        LimpBody::FindGround findGround, const BodyDrop& drop)
        : mModelRoot(modelRoot)
        , mBody(makeLimp(dropToes(joints)), std::move(findGround))
        , mDrop(drop)
    {
        for (const BodyJoint& joint : dropToes(joints))
        {
            // the scene keeps its nodes writable; the finder only reads them
            osg::Transform* transform = const_cast<osg::Node*>(joint.mNode)->asTransform();
            mBones.push_back({ LayerBone(transform->asMatrixTransform()), {}, {} });
        }
        mPose.resize(mBones.size());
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
            for (Bone& bone : mBones)
                bone.mLayer.write(bone.mResting);
            return;
        }

        readPose();
        mBody.follow(mPose, seconds);
        if (mDrop.mAtOnce)
        {
            mBody.letGo(0.f);
            mBody.settle();
        }
        else if (!mBody.isLimp() && seconds > 0.f && ++mFollowed == sFollowed)
        {
            mBody.letGo(mDrop.mSeconds);
            mBody.carry(mDrop.mVelocity);
            mBody.push(mDrop.mPush, mDrop.mPushedAt);
        }
        mBody.fall(seconds);
        if (mBody.isLimp())
            writePose();
        mLies = mBody.isAtRest();
    }

    void FallingBody::readPose()
    {
        const osg::Matrix world = getWorldMatrix(mModelRoot.get());
        const osg::Quat turn = getTurn(world);
        for (std::size_t i = 0; i < mBones.size(); ++i)
        {
            Bone& bone = mBones[i];
            bone.mDrawn = FootIkController::modelMatrix(bone.mLayer.mNode, mModelRoot.get());
            mPose[i] = osg::Matrix::rotate(getTurn(bone.mDrawn) * turn);
            mPose[i].setTrans(bone.mDrawn.getTrans() * world);
        }
    }

    void FallingBody::writePose()
    {
        const osg::Matrix world = getWorldMatrix(mModelRoot.get());
        const osg::Matrix toModel = osg::Matrix::inverse(world);
        const osg::Quat turn = getTurn(world);
        for (std::size_t i = 0; i < mBones.size(); ++i)
        {
            Bone& bone = mBones[i];
            osg::Matrix fallen = bone.mDrawn;
            fallen.setTrans(osg::Vec3d());
            fallen.postMultRotate(turn * mBody.getTurn(i) * turn.inverse());
            fallen.setTrans(osg::Vec3d(mBody.getPlace(i)) * toModel);
            const osg::Node* parent = bone.mLayer.mNode->getParent(0); // has fallen by now
            bone.mResting = fallen * osg::Matrix::inverse(FootIkController::modelMatrix(parent, mModelRoot.get()));
            bone.mLayer.write(bone.mResting);
        }
    }
}
