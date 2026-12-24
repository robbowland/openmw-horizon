#include "apps/openmw/mwrender/limpbody.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    using MWRender::LimpBody;

    constexpr float sFrame = 1.f / 60.f;

    std::optional<LimpBody::Ground> meet(
        const osg::Vec3f& from, const osg::Vec3f& to, const osg::Vec3f& place, const osg::Vec3f& normal)
    {
        const float above = (from - place) * normal, below = (to - place) * normal;
        if (above < 0.f || below > 0.f)
            return std::nullopt;
        return LimpBody::Ground{ from + (to - from) * (above / (above - below)), normal };
    }

    LimpBody::FindGround plane(const osg::Vec3f& place, const osg::Vec3f& normal)
    {
        return [=](const osg::Vec3f& from, const osg::Vec3f& to) { return meet(from, to, place, normal); };
    }

    std::optional<LimpBody::Ground> findNothing(const osg::Vec3f&, const osg::Vec3f&)
    {
        return std::nullopt;
    }

    /// A trunk that stands on two legs, in three joints each. A bone's own x axis goes along it, as in the game.
    struct Person
    {
        std::vector<LimpBody::Joint> mJoints{ { LimpBody::sNone, 11.f, 0.3f, false }, { 0, 10.f, 0.3f, false },
            { 0, 8.f, 0.8f, false }, { 2, 6.f, 1.2f, true }, { 3, 5.f, 0.5f, false }, { 0, 8.f, 0.8f, false },
            { 5, 6.f, 1.2f, true }, { 6, 5.f, 0.5f, false } };
        std::vector<osg::Matrix> mPose;

        explicit Person(const osg::Vec3f& at = {})
        {
            constexpr float sKnee = -0.2f;
            const osg::Quat down(osg::PI_2, osg::Vec3f(0, 1, 0)); // x down, z to the right; it faces y
            const osg::Quat calf = osg::Quat(sKnee, osg::Vec3f(0, 0, 1)) * down;
            const auto bone = [&](const osg::Quat& turn, const osg::Vec3f& place) {
                osg::Matrix matrix = osg::Matrix::rotate(turn);
                matrix.setTrans(at + place);
                mPose.push_back(matrix);
            };
            const osg::Vec3f shank = calf * osg::Vec3f(35, 0, 0);
            bone({}, { 0, 0, 80 });
            bone({}, { 0, 0, 125 });
            for (const float side : { -8.f, 8.f })
            {
                bone(down, { side, 0, 75 });
                bone(calf, osg::Vec3f(side, 0, 75) + down * osg::Vec3f(33, 0, 0));
                bone(calf, osg::Vec3f(side, 0, 75) + down * osg::Vec3f(33, 0, 0) + shank);
            }
        }

        LimpBody drop(LimpBody::FindGround ground, float seconds = 0.4f) const
        {
            LimpBody body(mJoints, std::move(ground));
            body.follow(mPose, 0.f);
            body.follow(mPose, sFrame);
            body.letGo(seconds);
            return body;
        }

        float getKnee(const LimpBody& body, std::size_t calf) const
        {
            const osg::Quat turn = mPose[calf].getRotate() * body.getTurn(calf)
                * (mPose[calf - 1].getRotate() * body.getTurn(calf - 1)).inverse();
            return std::remainder(2 * std::atan2(turn.z(), turn.w()), 2 * osg::PI);
        }
    };

    void fall(LimpBody& body, float seconds)
    {
        for (float time = 0.f; time < seconds; time += sFrame)
            body.fall(sFrame);
    }

    TEST(MWRenderLimpBodyTest, untilLetGoItKeepsTheClipsPose)
    {
        const Person person;
        LimpBody body(person.mJoints, plane({}, { 0, 0, 1 }));
        body.follow(person.mPose, sFrame);
        fall(body, 1.f);
        EXPECT_FALSE(body.isLimp());
        EXPECT_EQ(body.getPlace(1), osg::Vec3f(0, 0, 125));
    }

    TEST(MWRenderLimpBodyTest, comesToRestOnTheGround)
    {
        const Person person;
        LimpBody body = person.drop(plane({}, { 0, 0, 1 }));
        body.push({ 0, -150, 0 }, { 0, 0, 115 });
        fall(body, 5.f);
        ASSERT_TRUE(body.isAtRest());
        for (std::size_t i = 0; i < person.mJoints.size(); ++i)
        {
            EXPECT_GE(body.getPlace(i).z(), person.mJoints[i].mGirth - 1.f) << i;
            EXPECT_LE(body.getPlace(i).z(), 40.f) << i;
        }
        EXPECT_LT(body.getPlace(1).y(), -30.f) << "the way it was pushed";
    }

    TEST(MWRenderLimpBodyTest, liesAlongASlope)
    {
        osg::Vec3f up(0, -0.4f, 1);
        up.normalize();
        const Person person;
        LimpBody body = person.drop(plane({}, up));
        fall(body, 7.f);
        ASSERT_TRUE(body.isAtRest());
        for (std::size_t i = 0; i < person.mJoints.size(); ++i)
        {
            EXPECT_GE(body.getPlace(i) * up, person.mJoints[i].mGirth - 1.f) << i;
            EXPECT_LE(body.getPlace(i) * up, 40.f) << i;
        }
    }

    TEST(MWRenderLimpBodyTest, bonesKeepTheirLength)
    {
        const Person person;
        LimpBody body = person.drop(plane({}, { 0, 0, 1 }));
        body.push({ 400, 0, 0 }, { 0, 0, 40 });
        for (int i = 0; i < 180; ++i)
        {
            body.fall(sFrame);
            const float thigh = (body.getPlace(3) - body.getPlace(2)).length();
            EXPECT_NEAR(thigh, 33.f, 1.f);
        }
    }

    TEST(MWRenderLimpBodyTest, kneesNeverBendForward)
    {
        for (const osg::Vec3f& push : { osg::Vec3f(0, -500, 0), osg::Vec3f(0, 500, 0), osg::Vec3f(500, 0, 0) })
            for (const float height : { 8.f, 42.f, 110.f })
            {
                const Person person;
                LimpBody body = person.drop(plane({}, { 0, 0, 1 }));
                body.push(push, { 0, 0, height });
                for (int i = 0; i < 180; ++i)
                {
                    body.fall(sFrame);
                    for (const std::size_t calf : { 3u, 6u })
                    {
                        EXPECT_LT(person.getKnee(body, calf), 0.f);
                        EXPECT_GT(person.getKnee(body, calf), -2.7f);
                    }
                }
            }
    }

    TEST(MWRenderLimpBodyTest, musclesDoNotMakeItSpinInTheAir)
    {
        const Person person;
        LimpBody body = person.drop(findNothing, 1.f);
        // the clip goes on: it swings one leg up ahead
        const auto kick = [&](float angle) {
            std::vector<osg::Matrix> pose = person.mPose;
            const osg::Vec3f hip = pose[2].getTrans();
            const osg::Quat up(angle, osg::Vec3f(1, 0, 0));
            for (const std::size_t joint : { 2u, 3u, 4u })
            {
                const osg::Vec3f place = hip + up * (pose[joint].getTrans() - hip);
                pose[joint] = osg::Matrix::rotate(pose[joint].getRotate() * up);
                pose[joint].setTrans(place);
            }
            return pose;
        };

        float moved = 0.f;
        for (int frame = 0; frame < 30; ++frame)
        {
            std::vector<osg::Vec3f> before;
            for (std::size_t i = 0; i < person.mJoints.size(); ++i)
                before.push_back(body.getPlace(i));
            body.follow(kick(0.04f * frame), sFrame);
            body.fall(sFrame);

            osg::Vec3f middle, step;
            float weight = 0.f;
            const auto weigh = [&](std::size_t i) { return person.mJoints[i].mGirth * person.mJoints[i].mGirth; };
            for (std::size_t i = 0; i < before.size(); ++i)
            {
                middle += before[i] * weigh(i);
                step += (body.getPlace(i) - before[i]) * weigh(i);
                weight += weigh(i);
            }
            middle /= weight;
            step /= weight;
            osg::Vec3f spin;
            float inertia = 0.f;
            for (std::size_t i = 0; i < before.size(); ++i)
            {
                const osg::Vec3f arm = before[i] - middle, own = body.getPlace(i) - before[i] - step;
                spin += (arm ^ own) * weigh(i);
                inertia += arm.length2() * weigh(i);
                moved = std::max(moved, own.length());
            }
            EXPECT_LT(spin.length() / inertia, 0.002f) << frame; // radians in this frame
            EXPECT_NEAR(step.x(), 0.f, 0.01f) << frame;
            EXPECT_NEAR(step.y(), 0.f, 0.01f) << frame;
        }
        EXPECT_GT(moved, 0.5f) << "the muscles did pull";
    }

    TEST(MWRenderLimpBodyTest, liesStillSoonHoweverItWasStruck)
    {
        const Person person;
        for (const float side : { -1.f, 0.f, 1.f })
            for (const float ahead : { -1.f, 1.f })
                for (const float speed : { 60.f, 150.f, 300.f })
                {
                    LimpBody body = person.drop(plane({}, { 0, 0, 1 }), 0.6f);
                    body.push(osg::Vec3f(side, ahead, 0) * speed, { 0, 0, 110 });
                    fall(body, 3.5f);
                    EXPECT_TRUE(body.isAtRest()) << side << ' ' << ahead << ' ' << speed;
                }
    }

    TEST(MWRenderLimpBodyTest, noBoneIsWrungLikeACloth)
    {
        Person person;
        for (int i = 0; i < 3; ++i) // a tail
        {
            person.mJoints.push_back({ i == 0 ? 0 : person.mJoints.size() - 1, 4.f, 0.5f, false });
            person.mPose.push_back(osg::Matrix::translate(0, -25.f * (i + 1), 75));
        }
        const auto getTwist = [&](const LimpBody& body, std::size_t joint, std::size_t next) {
            osg::Vec3f along = person.mPose[next].getTrans() - person.mPose[joint].getTrans();
            along.normalize();
            const osg::Quat bent = body.getTurn(joint) * body.getTurn(person.mJoints[joint].mParent).inverse();
            const double about = osg::Vec3f(bent.x(), bent.y(), bent.z()) * along;
            return std::abs(std::remainder(2 * std::atan2(about, bent.w()), 2 * osg::PI));
        };
        for (const float side : { -1.f, 0.f, 1.f })
            for (const float ahead : { -1.f, 1.f })
            {
                LimpBody body = person.drop(plane({}, { 0, 0, 1 }), 0.3f);
                body.push(osg::Vec3f(side, ahead, 0) * 200.f, { 0, 0, 110 });
                for (int frame = 0; frame < 240; ++frame)
                {
                    body.fall(sFrame);
                    for (const std::size_t thigh : { 2, 5 })
                        EXPECT_LT(getTwist(body, thigh, thigh + 1), 1.2) << side << ' ' << ahead << ' ' << frame;
                    for (const std::size_t tail : { 8, 9 })
                        EXPECT_LT(getTwist(body, tail, tail + 1), 0.4) << side << ' ' << ahead << ' ' << frame;
                }
            }
    }

    TEST(MWRenderLimpBodyTest, nothingInItAddsSpeed)
    {
        const auto stairs = [](const osg::Vec3f& from, const osg::Vec3f& to) -> std::optional<LimpBody::Ground> {
            for (int i = 10; i > -30; --i) // the highest first
                if (const auto tread = meet(from, to, { 0, 0, 12.f * i }, { 0, 0, 1 });
                    tread && tread->mPlace.y() < 24.f * (1 - i) && tread->mPlace.y() > -24.f * i)
                    return tread;
            return std::nullopt;
        };
        const Person person;
        for (const float side : { -1.f, 0.f, 1.f })
        {
            LimpBody body = person.drop(stairs, 0.3f);
            body.push({ 200.f * side, 200, 0 }, { 0, 0, 110 });
            // in units a second squared: of the movement, and of the height it can still fall
            const auto getEnergy = [&](const std::vector<osg::Vec3f>& before) {
                float weight = 0.f, energy = 0.f;
                for (std::size_t i = 0; i < before.size(); ++i)
                {
                    const float mass = person.mJoints[i].mGirth * person.mJoints[i].mGirth;
                    weight += mass;
                    energy += mass
                        * ((body.getPlace(i) - before[i]).length2() / (2 * sFrame * sFrame)
                            + 627.2f * body.getPlace(i).z());
                }
                return energy / weight;
            };
            float least = std::numeric_limits<float>::infinity();
            for (int frame = 0; frame < 240; ++frame)
            {
                std::vector<osg::Vec3f> before;
                for (std::size_t i = 0; i < person.mJoints.size(); ++i)
                    before.push_back(body.getPlace(i));
                body.fall(sFrame);
                const float energy = getEnergy(before);
                EXPECT_LT(energy, least + 4000.f) << side << ' ' << frame; // coming up out of a step takes a little
                least = std::min(least, energy);
            }
        }
    }

    TEST(MWRenderLimpBodyTest, aClipThatJumpsThrowsNobody)
    {
        const Person person, elsewhere({ 0, 0, 30 });
        LimpBody body(person.mJoints, findNothing);
        body.follow(person.mPose, 0.f);
        body.follow(person.mPose, sFrame);
        body.follow(elsewhere.mPose, sFrame);
        body.letGo(0.f);
        fall(body, 0.1f);
        EXPECT_LT(body.getPlace(0).z(), 110.f);
        EXPECT_GT(body.getPlace(0).z(), 105.f) << "half g t squared is 3 units";
    }

    TEST(MWRenderLimpBodyTest, whoRunsFallsOnwards)
    {
        const Person person;
        LimpBody standing = person.drop(plane({}, { 0, 0, 1 })), running = person.drop(plane({}, { 0, 0, 1 }));
        running.carry({ 0, 200, 0 });
        fall(standing, 4.f);
        fall(running, 4.f);
        const float further = running.getPlace(0).y() - standing.getPlace(0).y();
        EXPECT_GT(further, 15.f); // the ground holds it back: 35 units, were it a stone
        EXPECT_LT(further, 100.f);
    }

    TEST(MWRenderLimpBodyTest, doesNotFallThroughAWall)
    {
        const Person person;
        LimpBody body = person.drop([](const osg::Vec3f& from, const osg::Vec3f& to) {
            const auto wall = meet(from, to, { 0, -30, 0 }, { 0, 1, 0 });
            return wall ? wall : meet(from, to, {}, { 0, 0, 1 });
        });
        body.push({ 0, -400, 0 }, { 0, 0, 110 });
        fall(body, 4.f);
        for (std::size_t i = 0; i < person.mJoints.size(); ++i)
            EXPECT_GT(body.getPlace(i).y(), -30.f) << i;
    }
}
