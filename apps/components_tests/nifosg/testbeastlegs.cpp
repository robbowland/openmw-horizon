#include <components/nifosg/beastlegs.hpp>
#include <components/nifosg/controller.hpp>
#include <components/sceneutil/keyframe.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <string>

namespace
{
    struct Bone
    {
        std::string mName;
        osg::Quat mRotation;
        osg::Vec3f mOffset;
    };

    // The standing legs of Morrowind's own skeletons, on a trunk that only lifts them.
    const Bone sTrunk[] = {
        { "Bip01", osg::Quat(0, 0, 0.7071, 0.7071), osg::Vec3f(0, 1.2f, 74.853f) },
        { "Bip01 Pelvis", osg::Quat(-0.5, -0.5, -0.5, 0.5), osg::Vec3f(1.713f, 0, 0) },
        { "Bip01 Spine", osg::Quat(0, 0, 0.0527, 0.9986), osg::Vec3f(7.613f, 0, 0) },
    };
    const Bone sPersonLegs[] = {
        { "Bip01 L Thigh", osg::Quat(0.008, 0.9986, 0.0523, 0.0051), osg::Vec3f(-7.383f, 0.097f, 6.613f) },
        { "Bip01 L Calf", osg::Quat(0, 0, -0.0006, 1), osg::Vec3f(32.448f, 0, 0) },
        { "Bip01 L Foot", osg::Quat(-0.048, 0.0032, 0.0108, 0.9988), osg::Vec3f(37.357f, 0, 0) },
        { "Bip01 R Thigh", osg::Quat(0.1045, 0.9901, -0.0879, 0.0312), osg::Vec3f(-7.832f, 0.46f, -6.613f) },
        { "Bip01 R Calf", osg::Quat(0, 0, -0.1148, 0.9934), osg::Vec3f(32.448f, 0, 0) },
        { "Bip01 R Foot", osg::Quat(0.0053, 0.025, 0.0254, 0.9994), osg::Vec3f(37.357f, 0, 0) },
    };
    const Bone sBeastLegs[] = {
        { "Bip01 L Thigh", osg::Quat(0.3349, 0.9356, 0.0774, -0.0802), osg::Vec3f(-7.57f, 0.808f, 6.619f) },
        { "Bip01 L Calf", osg::Quat(0, 0, -0.5514, 0.8343), osg::Vec3f(32.629f, 0, 0) },
        { "Bip01 L Foot", osg::Quat(0.0005, 0.0232, -0.039, 0.999), osg::Vec3f(37.137f, 0, 0) },
        { "Bip01 L Toe0", osg::Quat(-0.1644, -0.0681, 0.8844, 0.4314), osg::Vec3f(6.397f, 20.301f, 0) },
        { "Bip01 R Thigh", osg::Quat(0.3349, 0.9356, -0.0774, 0.0802), osg::Vec3f(-7.57f, 0.808f, -6.619f) },
        { "Bip01 R Calf", osg::Quat(0, 0, -0.5514, 0.8343), osg::Vec3f(32.629f, 0, 0) },
        { "Bip01 R Foot", osg::Quat(-0.0005, -0.0232, -0.039, 0.999), osg::Vec3f(37.137f, 0, 0) },
        { "Bip01 R Toe0", osg::Quat(0.093, 0.096, 0.8889, 0.4381), osg::Vec3f(6.397f, 20.301f, 0) },
    };

    template <std::size_t size>
    void add(SceneUtil::KeyframeHolder& clip, const Bone (&bones)[size])
    {
        for (const Bone& bone : bones)
        {
            auto rotations = std::make_shared<Nif::QuaternionKeyMap>();
            rotations->mKeys = { { 0.f, Nif::KeyT<osg::Quat>(bone.mRotation) } };
            auto translations = std::make_shared<Nif::Vector3KeyMap>();
            translations->mKeys = { { 0.f, { bone.mOffset, {}, {} } } };
            clip.mKeyframeControllers.emplace(bone.mName, new NifOsg::KeyframeController(rotations, translations));
        }
    }

    template <std::size_t size>
    SceneUtil::KeyframeHolder makeSkeletonClips(const Bone (&legs)[size])
    {
        SceneUtil::KeyframeHolder clips;
        clips.mTextKeys.emplace(0.f, "idle: start");
        add(clips, sTrunk);
        add(clips, legs);
        return clips;
    }

    osg::Vec3d getPosition(const SceneUtil::KeyframeHolder& clip, const std::string& side, const std::string& bone)
    {
        osg::Quat rotation;
        osg::Vec3d position;
        const auto place = [&](const std::string& name) {
            const auto& track = dynamic_cast<const NifOsg::KeyframeController&>(*clip.mKeyframeControllers.at(name));
            const auto local = track.getTransformation(0);
            position += rotation * osg::Vec3d(*local.mTranslation);
            rotation = *local.mRotation * rotation;
        };
        for (const Bone& trunk : sTrunk)
            place(trunk.mName);
        for (const std::string joint : { "Thigh", "Calf", "Foot", "Toe0" })
        {
            place("Bip01 " + side + " " + joint);
            if (joint == bone)
                break;
        }
        return position;
    }

    TEST(NifOsgBeastLegsTest, aBeastStandsOnItsToesInAPersonsClip)
    {
        const SceneUtil::KeyframeHolder person = makeSkeletonClips(sPersonLegs);
        const SceneUtil::KeyframeHolder beast = makeSkeletonClips(sBeastLegs);
        ASSERT_TRUE(NifOsg::isPosedOnPerson(person));
        EXPECT_FALSE(NifOsg::isPosedOnPerson(beast));

        const auto converted = NifOsg::putOnBeast(person, person, beast);

        for (const std::string side : { "L", "R" })
        {
            const double sole = getPosition(person, side, "Foot").z() - 7;
            const osg::Vec3d hip = getPosition(*converted, side, "Thigh");
            const osg::Vec3d knee = getPosition(*converted, side, "Calf");
            const osg::Vec3d hock = getPosition(*converted, side, "Foot");
            const osg::Vec3d toes = getPosition(*converted, side, "Toe0");
            EXPECT_NEAR(toes.z(), sole, 0.5) << side;
            EXPECT_NEAR(hock.z() - toes.z(), 17.2, 1.5) << side;
            EXPECT_GT(toes.y(), hock.y() + 8) << side;
            EXPECT_GT(knee.y(), (hip.y() + hock.y()) / 2 + 8) << side << ": the knee bends forward";
        }
    }

    TEST(NifOsgBeastLegsTest, aJumpInTheClipStaysAJump)
    {
        const SceneUtil::KeyframeHolder person = makeSkeletonClips(sPersonLegs);
        const auto getHip = [&](bool jumps) {
            SceneUtil::KeyframeHolder clip = person;
            auto turns = std::make_shared<Nif::QuaternionKeyMap>();
            const Nif::KeyT<osg::Quat> straight(osg::Quat(0, 0, 0, 1));
            const Nif::KeyT<osg::Quat> bent(osg::Quat(0, 0, -0.6, 0.8));
            turns->mKeys = { { 0.f, straight }, { 1.f, straight }, { jumps ? 1.f : 2.f, bent }, { 2.f, bent } };
            clip.mKeyframeControllers["Bip01 L Calf"] = new NifOsg::KeyframeController(turns, nullptr);
            const auto converted = NifOsg::putOnBeast(clip, person, makeSkeletonClips(sBeastLegs));
            const auto& hip = *converted->mKeyframeControllers.at("Bip01 L Thigh");
            return dynamic_cast<const NifOsg::KeyframeController&>(hip);
        };
        const auto turned = [](const NifOsg::KeyframeController& hip, float time) {
            const osg::Quat before = *hip.getTransformation(1).mRotation;
            return std::abs((*hip.getTransformation(time).mRotation * before.inverse()).w()) < 0.999;
        };

        EXPECT_TRUE(turned(getHip(true), 1.001f));
        EXPECT_FALSE(turned(getHip(false), 1.001f));
    }

    TEST(NifOsgBeastLegsTest, aClipWithoutATrunkKeepsItsTracks)
    {
        const SceneUtil::KeyframeHolder person = makeSkeletonClips(sPersonLegs);
        SceneUtil::KeyframeHolder legs;
        add(legs, sPersonLegs);

        const auto converted = NifOsg::putOnBeast(legs, person, makeSkeletonClips(sBeastLegs));

        EXPECT_EQ(converted->mKeyframeControllers.size(), std::size(sBeastLegs));
        EXPECT_FALSE(converted->mKeyframeControllers.contains("Bip01"));
    }
}
