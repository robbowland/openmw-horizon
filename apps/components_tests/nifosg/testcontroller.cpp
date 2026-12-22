#include <components/nifosg/controller.hpp>
#include <components/sceneutil/morphgeometry.hpp>
#include <gtest/gtest.h>
#include <memory>
#include <osg/FrameStamp>
#include <osg/StateSet>

TEST(NifOsgUVControllerTest, updatesEveryTextureUnit)
{
    Nif::NiUVData data;
    data.mKeyList[0] = std::make_shared<Nif::FloatKeyMap>();
    data.mKeyList[0]->mKeys = { { 0.f, { 0.5f, 0.f, 0.f } } };
    osg::ref_ptr<NifOsg::UVController> controller = new NifOsg::UVController(&data, { 0, 3, 7 });
    controller->setSource(std::make_shared<SceneUtil::FrameTimeSource>());
    osg::ref_ptr<osg::StateSet> stateset = new osg::StateSet;
    controller->setDefaults(stateset);
    osg::NodeVisitor visitor;
    visitor.setFrameStamp(new osg::FrameStamp);
    controller->apply(stateset, &visitor);
    for (const char* name : { "texMat0", "texMat3", "texMat7" })
    {
        osg::Matrixf matrix;
        ASSERT_TRUE(stateset->getUniform(name)->get(matrix)) << name;
        EXPECT_EQ(matrix, osg::Matrixf::translate(-0.5f, 0.f, 0.f)) << name;
    }
}

// A large mod list keeps tens of millions of these in memory.
static_assert(sizeof(Nif::QuaternionKeyMap::MapType::value_type) == 5 * sizeof(float));

TEST(NifOsgQuaternionInterpolatorTest, keysKeepTheRotationOfTheFileAndTurnEvenlyBetweenThem)
{
    const osg::Quat start(0.f, 0.f, 0.f, 1.f);
    const osg::Quat stop(0.6f, 0.f, 0.f, 0.8f);
    auto keys = std::make_shared<Nif::QuaternionKeyMap>();
    keys->mInterpolationType = Nif::InterpolationType_Linear;
    keys->mKeys = { { 1.f, Nif::KeyT<osg::Quat>(start) }, { 2.f, Nif::KeyT<osg::Quat>(stop) } };
    const NifOsg::QuaternionInterpolator interpolator(keys);

    EXPECT_EQ(interpolator.interpKey(0.f), start);
    EXPECT_EQ(interpolator.interpKey(2.f), stop);
    osg::Quat half;
    half.slerp(0.5, start, stop);
    EXPECT_EQ(interpolator.interpKey(1.5f), half);
}

namespace
{
    struct FixedSource : SceneUtil::ControllerSource
    {
        float mValue = 0.f;
        float getValue(osg::NodeVisitor*) override { return mValue; }
    };

    std::shared_ptr<Nif::FloatKeyMap> morphKeys(const std::vector<std::pair<float, float>>& keys)
    {
        auto map = std::make_shared<Nif::FloatKeyMap>();
        for (const auto& [time, value] : keys)
            map->mKeys.push_back({ time, { value, 0.f, 0.f } });
        return map;
    }

    // a head's layout: the base, the eyelids (keyed in the blink range, 1.4-2), the mouth (the talk range, 0-1.333),
    // and a target that never rises above 0
    struct NifOsgGeomMorpherControllerTest : testing::Test
    {
        Nif::NiMorphData mData;
        Nif::NiGeomMorpherController mNif;
        osg::ref_ptr<NifOsg::GeomMorpherController> mController;
        osg::ref_ptr<SceneUtil::MorphGeometry> mGeometry = new SceneUtil::MorphGeometry;
        std::shared_ptr<FixedSource> mTime = std::make_shared<FixedSource>();
        osg::NodeVisitor mVisitor;

        NifOsgGeomMorpherControllerTest()
        {
            mData.mMorphs.resize(4);
            mData.mMorphs[0].mKeyFrames = morphKeys({ { 0.f, 0.f } });
            mData.mMorphs[1].mKeyFrames = morphKeys({ { 1.4f, 0.f }, { 1.7f, 1.f }, { 2.f, 0.f } });
            mData.mMorphs[2].mKeyFrames = morphKeys({ { 0.f, 0.f }, { 1.333f, 1.f }, { 1.4f, 0.f } });
            mData.mMorphs[3].mKeyFrames = morphKeys({ { 0.f, 0.f }, { 2.f, 0.f } });
            mNif.mData = Nif::NiMorphDataPtr(&mData);
            mController = new NifOsg::GeomMorpherController(&mNif);
            mController->setSource(mTime);
            for (int i = 0; i < 4; ++i)
                mGeometry->addMorphTarget(new osg::Vec3Array(1), 0.f);
        }

        float weightAt(float time, unsigned target)
        {
            mTime->mValue = time;
            (*mController)(mGeometry.get(), &mVisitor);
            return mGeometry->getMorphTarget(target).getWeight();
        }
    };

    TEST_F(NifOsgGeomMorpherControllerTest, meanWeightsAreHowFarEachTargetMovesInAStretch)
    {
        const std::vector<float> talk = mController->getMeanWeights(0.f, 1.333f);
        const std::vector<float> blink = mController->getMeanWeights(1.4f, 2.f);
        ASSERT_EQ(talk.size(), 4u);
        ASSERT_EQ(blink.size(), 4u);
        EXPECT_EQ(talk[0], 0.f); // the base
        EXPECT_EQ(blink[0], 0.f);
        EXPECT_NEAR(talk[1], 0.f, 1e-5f); // the eyelids: still before their first key
        EXPECT_NEAR(blink[1], 0.5f, 1e-4f); // up and down again
        EXPECT_NEAR(talk[2], 0.5f, 1e-4f); // the mouth opens over the talk range
        EXPECT_NEAR(blink[2], 0.f, 1e-5f); // and is shut after its last key
        EXPECT_EQ(talk[3], 0.f);
        EXPECT_EQ(blink[3], 0.f);
    }

    TEST_F(NifOsgGeomMorpherControllerTest, addedWeightsSumWithTheKeyedOnesClampedToOne)
    {
        auto added = std::make_shared<std::vector<float>>(std::vector<float>{ 0.45f, 0.35f });
        mController->setAddedWeights(added, { std::nullopt, 0, 1, std::nullopt });
        EXPECT_FLOAT_EQ(weightAt(2.f, 1), 0.45f); // not blinking: the eyelids at the added weight
        EXPECT_FLOAT_EQ(weightAt(2.f, 3), 0.f); // no channel: nothing added
        EXPECT_FLOAT_EQ(weightAt(1.7f, 1), 1.f); // mid-blink: 1 + 0.45, clamped
        EXPECT_NEAR(weightAt(0.6665f, 2), 0.85f, 1e-5f); // the mouth half open by speech, plus 0.35
        (*added)[1] = 0.f; // the owner changes a weight in place
        EXPECT_NEAR(weightAt(0.6665f, 2), 0.5f, 1e-5f);
    }

    TEST_F(NifOsgGeomMorpherControllerTest, aCopyStartsWithoutAddedWeights)
    {
        mController->setAddedWeights(std::make_shared<std::vector<float>>(1, 0.5f), { std::nullopt, 0 });
        mController = new NifOsg::GeomMorpherController(*mController, osg::CopyOp::SHALLOW_COPY);
        EXPECT_FLOAT_EQ(weightAt(2.f, 1), 0.f);
    }
}
