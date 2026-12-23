#include "apps/openmw/mwmechanics/weaponpath.hpp"
#include "apps/openmw/mwphysics/raycasting.hpp"

#include <gtest/gtest.h>

#include <cmath>

namespace
{
    /// A wall across the x axis, `mHalfWidth` to either side.
    struct Wall : MWPhysics::RayCastingInterface
    {
        float mAt;
        float mHalfWidth;

        Wall(float at, float halfWidth)
            : mAt(at)
            , mHalfWidth(halfWidth)
        {
        }

        MWPhysics::RayCastingResult castRay(const osg::Vec3f& from, const osg::Vec3f& to,
            const std::vector<MWWorld::ConstPtr>&, const std::vector<MWWorld::Ptr>&, int, int) const override
        {
            MWPhysics::RayCastingResult result;
            if (from.x() >= mAt || to.x() <= mAt)
                return result;
            const osg::Vec3f position = from + (to - from) * ((mAt - from.x()) / (to.x() - from.x()));
            if (std::abs(position.y()) > mHalfWidth)
                return result;
            result.mHit = true;
            result.mHitPos = position;
            result.mHitNormal = osg::Vec3f(-1, 0, 0);
            return result;
        }

        MWPhysics::RayCastingResult castSphere(const osg::Vec3f&, const osg::Vec3f&, float, int, int) const override
        {
            return {};
        }

        bool getLineOfSight(const MWWorld::ConstPtr&, const MWWorld::ConstPtr&) const override { return true; }
    };

    MWMechanics::WeaponLine swungTo(float degrees)
    {
        const float angle = degrees * 3.14159265f / 180;
        return { osg::Vec3f(), osg::Vec3f(60 * std::cos(angle), 60 * std::sin(angle), 0) };
    }

    TEST(MWMechanicsWeaponPathTest, aSwingIntoAWallTellsWhereOnTheWeapon)
    {
        const Wall wall(30, 1000);
        MWMechanics::WeaponPath path;
        EXPECT_FALSE(path.follow(swungTo(-80), {}, wall));

        const auto contact = path.follow(swungTo(-50), {}, wall);

        ASSERT_TRUE(contact);
        EXPECT_FLOAT_EQ(contact->mPosition.x(), 30);
        EXPECT_GT(contact->mAlong, 0.75f);
        EXPECT_LT(contact->mAlong, 1.f);
        EXPECT_LT(contact->mMotion * contact->mNormal, -0.5f) << "the weapon goes into the wall";
    }

    TEST(MWMechanicsWeaponPathTest, aPostPassedBetweenTwoFramesIsFound)
    {
        const Wall post(40, 8);
        MWMechanics::WeaponPath path;
        ASSERT_FALSE(path.follow(swungTo(-40), {}, post));
        ASSERT_FALSE(MWMechanics::WeaponPath().follow(swungTo(40), {}, post)) << "neither end is in the post";

        EXPECT_TRUE(path.follow(swungTo(40), {}, post));
    }

    TEST(MWMechanicsWeaponPathTest, aNewSwingStartsAfresh)
    {
        const Wall post(40, 8);
        MWMechanics::WeaponPath path;
        path.follow(swungTo(-40), {}, post);
        path.reset();

        EXPECT_FALSE(path.follow(swungTo(40), {}, post));
    }
}
