#include "apps/openmw/mwrender/bodyparts.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <initializer_list>

#include <osg/MatrixTransform>

namespace
{
    struct Skeleton
    {
        std::vector<osg::ref_ptr<osg::MatrixTransform>> mBones;
        std::vector<std::pair<std::string_view, const osg::Node*>> mNodes;

        osg::MatrixTransform* add(std::string_view name, osg::MatrixTransform* parent, const osg::Vec3f& offset)
        {
            osg::ref_ptr<osg::MatrixTransform> bone = new osg::MatrixTransform(osg::Matrix::translate(offset));
            if (parent)
                parent->addChild(bone);
            mBones.push_back(bone);
            mNodes.emplace_back(name, bone.get());
            return bone;
        }

        std::vector<MWMechanics::BodyPart> find() const { return MWRender::findBodyParts(mNodes); }
    };

    const MWMechanics::BodyPart* get(const std::vector<MWMechanics::BodyPart>& parts, std::string_view bone)
    {
        const auto found = std::ranges::find(parts, bone, &MWMechanics::BodyPart::mBone);
        return found == parts.end() ? nullptr : &*found;
    }

    TEST(MWRenderBodyPartsTest, aPersonHasFleshFromJointToJoint)
    {
        Skeleton person;
        auto* root = person.add("Bip01", nullptr, { 1000, 0, 76 });
        auto* pelvis = person.add("Bip01 Pelvis", root, {});
        auto* spine = person.add("Bip01 Spine", pelvis, { 0, 0, 8 });
        auto* thigh = person.add("Bip01 L Thigh", spine, { -7, 0, -8 });
        auto* calf = person.add("Bip01 L Calf", thigh, { 0, 0, -32.4f });
        person.add("Left Knee", calf, {});
        auto* neck = person.add("Bip01 Neck", spine, { 0, 0, 30 });
        person.add("Bip01 Head", neck, { 0, 0, 5 });

        const auto parts = person.find();

        EXPECT_FALSE(get(parts, "Bip01")) << "the root has the place of the pelvis";
        EXPECT_FALSE(get(parts, "Left Knee")) << "armour hangs there";
        const auto* leg = get(parts, "Bip01 L Thigh");
        ASSERT_TRUE(leg);
        EXPECT_FLOAT_EQ(leg->mGirth, 8);
        EXPECT_EQ(leg->mFrom, osg::Vec3f(993, 0, 76));
        EXPECT_NEAR(leg->mTo.z(), 43.6f, 1e-3);
        const auto* head = get(parts, "Bip01 Head");
        ASSERT_TRUE(head);
        EXPECT_NEAR(head->mTo.z() - head->mFrom.z(), 8, 1e-3) << "the head goes on above its bone";
    }

    TEST(MWRenderBodyPartsTest, whatModsHangOnASkeletonHasNoFlesh)
    {
        Skeleton person;
        auto* chest = person.add("Bip01 Spine2", nullptr, { 0, 0, 100 });
        person.add("Bip01 Neck", chest, { 0, 0, 10 });
        auto* pack = person.add("Bip01 backpackWE", chest, { 0, 0, -113 });
        pack->setDescriptions({ "CustomBone" });
        person.add("Bip01 strap", pack, { 0, 0, 5 });

        const auto parts = person.find();

        ASSERT_EQ(parts.size(), 2);
        EXPECT_TRUE(get(parts, "Bip01 Neck"));
        EXPECT_FLOAT_EQ(get(parts, "Bip01 Spine2")->mTo.z(), 110);
    }

    TEST(MWRenderBodyPartsTest, aCreatureTwiceAsLargeHasTwiceTheFlesh)
    {
        Skeleton guar;
        auto* thigh = guar.add("Bip01 L Thigh", nullptr, {});
        guar.add("Bip01 L Calf", thigh, { 0, 0, -64.8f });

        const auto parts = guar.find();

        ASSERT_TRUE(get(parts, "Bip01 L Thigh"));
        EXPECT_FLOAT_EQ(get(parts, "Bip01 L Thigh")->mGirth, 16);
    }

    TEST(MWRenderBodyPartsTest, aCreatureWithItsOwnBonesHasFleshByTheirLength)
    {
        Skeleton crab;
        auto* body = crab.add("Body Bone", nullptr, { 0, 0, 20 });
        auto* leg = crab.add("Bone03", body, { 20, 0, 0 });
        crab.add("Tri Leg", leg, { 0, 0, -10 });

        const auto parts = crab.find();

        ASSERT_EQ(parts.size(), 2);
        ASSERT_TRUE(get(parts, "Body Bone"));
        EXPECT_FLOAT_EQ(get(parts, "Body Bone")->mGirth, 6);
        EXPECT_TRUE(get(parts, "Bone03"));
    }
}
