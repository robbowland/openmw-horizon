#include "apps/openmw/mwrender/bodyflesh.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include <osg/Geometry>
#include <osg/MatrixTransform>

#include <components/sceneutil/riggeometry.hpp>
#include <components/sceneutil/visitor.hpp>

namespace
{
    osg::ref_ptr<osg::MatrixTransform> addBone(osg::Group& parent, std::string_view name, const osg::Vec3f& offset)
    {
        osg::ref_ptr<osg::MatrixTransform> bone = new osg::MatrixTransform(osg::Matrix::translate(offset));
        bone->setName(std::string(name));
        parent.addChild(bone);
        return bone;
    }

    /// The corners and edges of a box.
    std::vector<osg::Vec3f> makeBox(const osg::Vec3f& from, const osg::Vec3f& to)
    {
        std::vector<osg::Vec3f> box;
        for (const float x : { from.x(), to.x() })
            for (const float y : { from.y(), to.y() })
                for (const float z : { from.z(), to.z() })
                    for (int i = 0; i < 4; ++i)
                        box.emplace_back(x, y, z);
        return box;
    }

    osg::ref_ptr<osg::Geometry> makeMesh(const std::vector<osg::Vec3f>& points)
    {
        osg::ref_ptr<osg::Geometry> mesh = new osg::Geometry;
        mesh->setVertexArray(new osg::Vec3Array(points.begin(), points.end()));
        return mesh;
    }

    /// An alit: it walks on its arms, and the legs its skeleton was made with are stubs inside the trunk. Bones lie
    /// along x.
    struct Alit
    {
        osg::ref_ptr<osg::Group> mModel = new osg::Group;
        osg::ref_ptr<osg::MatrixTransform> mPelvis = addBone(*mModel, "Bip01 Pelvis", { 0, 0, 50 });
        osg::ref_ptr<osg::MatrixTransform> mThigh = addBone(*mPelvis, "Bip01 L Thigh", { -2, 0, 0 });
        osg::ref_ptr<osg::MatrixTransform> mCalf = addBone(*mThigh, "Bip01 L Calf", { -2, 0, 0 });
        osg::ref_ptr<osg::MatrixTransform> mArm = addBone(*mPelvis, "Bip01 L UpperArm", { 20, 0, 0 });
        osg::ref_ptr<osg::MatrixTransform> mHand = addBone(*mArm, "Bip01 L Hand", { 30, 0, 0 });
        osg::ref_ptr<osg::MatrixTransform> mFinger = addBone(*mHand, "Bip01 L Finger0", { 5, 0, 0 });
        std::vector<osg::Vec3f> mVertices;
        std::vector<SceneUtil::RigGeometry::BoneInfo> mBones;
        std::vector<SceneUtil::RigGeometry::BoneWeights> mWeights;

        Alit()
        {
            cover(*mPelvis, { 0, 0, 50 }, { -5, -12, -12 }, { 20, 12, 12 });
            cover(*mArm, { 20, 0, 50 }, { 0, -6, -4 }, { 30, 6, 4 });
            cover(*mFinger, { 55, 0, 50 }, { 0, -4, -2 }, { 15, 4, 2 });
            osg::ref_ptr<SceneUtil::RigGeometry> skin = new SceneUtil::RigGeometry;
            skin->setSourceGeometry(makeMesh(mVertices));
            skin->setBoneInfo(std::move(mBones));
            skin->setInfluences(mWeights);
            mModel->addChild(skin);
        }

        void cover(const osg::Node& bone, const osg::Vec3f& place, const osg::Vec3f& from, const osg::Vec3f& to)
        {
            for (const osg::Vec3f& point : makeBox(from, to))
            {
                mVertices.push_back(place + point);
                mWeights.push_back({ { mBones.size(), 1.f } });
            }
            mBones.push_back({ bone.getName(), {}, osg::Matrixf::translate(-place) });
        }

        std::vector<MWRender::BodyJoint> findJoints() const
        {
            SceneUtil::NodeMap bones;
            SceneUtil::NodeMapVisitor visitor(bones);
            mModel->accept(visitor);
            return MWRender::findBodyJoints(
                std::vector<std::pair<std::string_view, const osg::Node*>>(bones.begin(), bones.end()),
                MWRender::measureFlesh(*mModel));
        }
    };

    TEST(MWRenderBodyFleshTest, aLimbIsAsThickAsItsSkinWhereItIsThinnest)
    {
        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*Alit().mModel);

        ASSERT_TRUE(flesh.contains("Bip01 L UpperArm"));
        EXPECT_NEAR(flesh.at("Bip01 L UpperArm").mGirth, 4, 0.1f);
        EXPECT_FALSE(flesh.at("Bip01 L UpperArm").mTip) << "it ends at the hand";
    }

    TEST(MWRenderBodyFleshTest, aBoneWithoutFleshOnItOrBeyondItIsNoJoint)
    {
        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*Alit().mModel);

        EXPECT_EQ(flesh.size(), 3);
        EXPECT_FALSE(flesh.contains("Bip01 L Thigh"));
        EXPECT_FALSE(flesh.contains("Bip01 L Calf"));
    }

    TEST(MWRenderBodyFleshTest, aLimbGoesOnToTheEndOfItsFlesh)
    {
        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*Alit().mModel);

        const MWRender::Flesh& hand = flesh.at("Bip01 L Hand");
        EXPECT_NEAR(hand.mGirth, 2, 0.1f);
        ASSERT_TRUE(hand.mTip);
        EXPECT_NEAR(hand.mTip->x(), 5 + 15 - 2, 0.1f) << "as far as the fingers, less the flesh round it";
    }

    TEST(MWRenderBodyFleshTest, fleshThatHangsBesideTheNextJointsHasAnEndToo)
    {
        Alit kwama;
        kwama.mPelvis->addChild(makeMesh(makeBox({ -80, -5, -5 }, { -10, 5, 5 })));

        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*kwama.mModel);

        ASSERT_TRUE(flesh.at("Bip01 Pelvis").mTip);
        EXPECT_LT(flesh.at("Bip01 Pelvis").mTip->x(), -60);
    }

    TEST(MWRenderBodyFleshTest, aPieceThatHangsFromABoneIsItsFlesh)
    {
        Alit golem;
        golem.mCalf->addChild(makeMesh(makeBox({ 0, -3, -3 }, { 25, 3, 3 })));

        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*golem.mModel);

        ASSERT_TRUE(flesh.contains("Bip01 L Calf"));
        EXPECT_NEAR(flesh.at("Bip01 L Calf").mGirth, 3, 0.1f);
        EXPECT_TRUE(flesh.contains("Bip01 L Thigh")) << "the calf hangs from it";
        EXPECT_FALSE(flesh.at("Bip01 L Thigh").mTip);
    }

    TEST(MWRenderBodyFleshTest, aWeaponAndTheBoxesOfTheSkeletonAreNoFlesh)
    {
        Alit armed;
        addBone(*armed.mHand, "Weapon Bone", {})->addChild(makeMesh(makeBox({ 0, -1, -1 }, { 90, 1, 1 })));
        const auto box = makeMesh(makeBox({ 0, -9, -9 }, { 9, 9, 9 }));
        box->setName("Tri Bip01 L Calf 0");
        armed.mCalf->addChild(box);

        const MWRender::BodyFlesh flesh = MWRender::measureFlesh(*armed.mModel);

        EXPECT_LT(flesh.at("Bip01 L Hand").mTip->x(), 20);
        EXPECT_FALSE(flesh.contains("Bip01 L Calf"));
    }

    TEST(MWRenderBodyFleshTest, theJointsOfALargerCreatureHaveMoreFlesh)
    {
        Alit alit;
        osg::ref_ptr<osg::MatrixTransform> placed
            = new osg::MatrixTransform(osg::Matrix::scale(2, 2, 2) * osg::Matrix::translate(1000, 0, 0));
        placed->addChild(alit.mModel);

        const std::vector<MWRender::BodyJoint> joints = alit.findJoints();

        ASSERT_EQ(joints.size(), 3);
        const auto hand = std::ranges::find(joints, "Bip01 L Hand", &MWRender::BodyJoint::mName);
        ASSERT_NE(hand, joints.end());
        EXPECT_NEAR(hand->mGirth, 4, 0.2f);
        EXPECT_NEAR(hand->mPosition.x(), 1100, 0.1f);
        EXPECT_NEAR(hand->mTip->x(), 1136, 0.2f);
    }

    TEST(MWRenderBodyFleshTest, aModelWithoutMeshesTellsNothing)
    {
        osg::ref_ptr<osg::Group> model = new osg::Group;
        addBone(*addBone(*model, "Bip01 Pelvis", {}), "Bip01 Spine", { 5, 0, 0 });

        EXPECT_TRUE(MWRender::measureFlesh(*model).empty());
    }
}
