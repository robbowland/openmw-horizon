#include "beastlegs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <osg/Math>
#include <osg/Quat>
#include <osg/Vec3d>

#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/keyframe.hpp>

#include "controller.hpp"

namespace
{
    // Lengths are in units, angles in radians. A foot's own axes: x down the shin, y ahead, z across.
    const osg::Vec3d sUp(0, 0, 1);
    constexpr double sAnkleHeight = 7; // a person's ankle over the sole
    constexpr double sToesAhead = 13; // ... behind the tip of the toes
    constexpr double sBallAhead = 8; // ... behind the ball of the foot
    constexpr double sApart = 4; // a beast stands wider: its hocks 26 apart, a person's ankles 17
    const double sMostHeelUp
        = osg::DegreesToRadians(35.0); // a foot tipped further than this no longer lifts the hock more
    const double sMostToesUp = osg::DegreesToRadians(12.0);
    constexpr double sHanging = 8; // a sole this high off the ground lets the toes hang as the person's do
    // Hip to hock, of the leg's length: eased from the first, never past the second. A leg at full stretch snaps its
    // knee.
    constexpr double sReachEased = 0.94;
    constexpr double sReachMost = 0.985;
    constexpr double sKneeOut = 0.15; // a knee points at least this much outward
    constexpr double sKneeWindow = 0.07; // seconds either side that a knee's direction is averaged over
    constexpr double sBearingWindow = 0.08; // ... and whether the leg bears: a body leaves the ground in one frame

    constexpr std::array<std::string_view, 3> sTrunk{ "Bip01", "Bip01 Pelvis", "Bip01 Spine" };

    enum Joint
    {
        Thigh,
        Calf,
        Foot,
        Toes,
    };

    struct Side
    {
        double mOutward; // along the hips, left to right
        std::array<std::string_view, 4> mBones;
    };

    const std::array<Side, 2> sSides{
        Side{ -1, { "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 L Toe0" } },
        Side{ 1, { "Bip01 R Thigh", "Bip01 R Calf", "Bip01 R Foot", "Bip01 R Toe0" } },
    };

    /// `inner` turned by `outer`.
    osg::Quat turn(const osg::Quat& outer, const osg::Quat& inner)
    {
        return inner * outer;
    }

    osg::Quat blend(const osg::Quat& from, const osg::Quat& to, double share)
    {
        osg::Quat result;
        result.slerp(share, from, to);
        return result;
    }

    osg::Vec3d unit(osg::Vec3d v)
    {
        v.normalize();
        return v;
    }

    osg::Vec3d without(const osg::Vec3d& v, const osg::Vec3d& axis)
    {
        return v - axis * (v * axis);
    }

    double smooth(double x)
    {
        x = std::clamp(x, 0.0, 1.0);
        return x * x * (3 - 2 * x);
    }

    /// `value` up to `start`, then eased so it never passes `most`.
    double soften(double value, double start, double most)
    {
        return value <= start ? value : start + (most - start) * (1 - std::exp(-(value - start) / (most - start)));
    }

    struct Placed
    {
        osg::Quat mRotation;
        osg::Vec3d mPosition;

        Placed child(const Placed& local) const
        {
            return { turn(mRotation, local.mRotation), mPosition + mRotation * local.mPosition };
        }
    };

    const NifOsg::KeyframeController* findTrack(const SceneUtil::KeyframeHolder& clip, std::string_view bone)
    {
        for (const auto& [name, controller] : clip.mKeyframeControllers)
            if (Misc::StringUtils::ciEqual(name, bone))
                return dynamic_cast<const NifOsg::KeyframeController*>(controller.get());
        return nullptr;
    }

    /// A bone's place against its parent. What a clip leaves out (one played over a walk has no trunk, another no
    /// offsets) is as in the skeleton's idle.
    class Track
    {
    public:
        Track(const SceneUtil::KeyframeHolder& clip, const SceneUtil::KeyframeHolder& skeleton, float idle,
            std::string_view bone)
        {
            if (const auto* own = findTrack(skeleton, bone))
                mRest = own->getTransformation(idle);
            // A copy: reading a track moves its place in the keys, and other threads read the clip.
            if (const auto* track = findTrack(clip, bone))
                mTrack = new NifOsg::KeyframeController(*track, osg::CopyOp::SHALLOW_COPY);
        }

        Placed at(float time) const
        {
            const auto now = mTrack ? mTrack->getTransformation(time) : SceneUtil::KeyframeController::KfTransform{};
            return { now.mRotation.value_or(mRest.mRotation.value_or(osg::Quat())),
                now.mTranslation.value_or(mRest.mTranslation.value_or(osg::Vec3f())) };
        }

        void addKeyTimes(std::vector<float>& times) const
        {
            if (mTrack)
                mTrack->addKeyTimes(times);
        }

    private:
        SceneUtil::KeyframeController::KfTransform mRest;
        osg::ref_ptr<const NifOsg::KeyframeController> mTrack;
    };

    struct Leg
    {
        std::array<Track, 3> mTracks;
    };

    class Body
    {
    public:
        Body(const SceneUtil::KeyframeHolder& clip, const SceneUtil::KeyframeHolder& skeleton, float idle)
            : mTrunk{ track(clip, skeleton, idle, sTrunk[0]), track(clip, skeleton, idle, sTrunk[1]),
                track(clip, skeleton, idle, sTrunk[2]) }
            , mLegs{ leg(clip, skeleton, idle, sSides[0]), leg(clip, skeleton, idle, sSides[1]) }
        {
        }

        Placed spine(float time) const
        {
            return mTrunk[0].at(time).child(mTrunk[1].at(time)).child(mTrunk[2].at(time));
        }

        const Leg& leg(std::size_t side) const { return mLegs[side]; }

        std::vector<float> getKeyTimes() const
        {
            std::vector<float> times;
            for (const Track& bone : mTrunk)
                bone.addKeyTimes(times);
            for (const Leg& leg : mLegs)
                for (const Track& bone : leg.mTracks)
                    bone.addKeyTimes(times);
            std::sort(times.begin(), times.end());
            times.erase(
                std::unique(times.begin(), times.end(), [](float a, float b) { return b - a < 1e-5f; }), times.end());
            return times;
        }

    private:
        static Track track(const SceneUtil::KeyframeHolder& clip, const SceneUtil::KeyframeHolder& skeleton, float idle,
            std::string_view bone)
        {
            return Track(clip, skeleton, idle, bone);
        }

        static Leg leg(const SceneUtil::KeyframeHolder& clip, const SceneUtil::KeyframeHolder& skeleton, float idle,
            const Side& side)
        {
            return { { track(clip, skeleton, idle, side.mBones[Thigh]), track(clip, skeleton, idle, side.mBones[Calf]),
                track(clip, skeleton, idle, side.mBones[Foot]) } };
        }

        std::array<Track, 3> mTrunk;
        std::array<Leg, 2> mLegs;
    };

    /// A flat foot whose toes point the way of `heading`.
    osg::Quat flat(const osg::Vec3d& heading)
    {
        const osg::Vec3d ahead = unit(osg::Vec3d(heading.x(), heading.y(), 0));
        const osg::Vec3d down = -sUp;
        const osg::Vec3d across = down ^ ahead;
        osg::Matrixd axes(down.x(), down.y(), down.z(), 0, ahead.x(), ahead.y(), ahead.z(), 0, across.x(), across.y(),
            across.z(), 0, 0, 0, 0, 1);
        return axes.getRotate();
    }

    /// A leg of the beast as it stands idle.
    struct RestingLeg
    {
        std::array<osg::Vec3d, 4> mOffsets;
        // against a flat person's foot in the toes' place
        osg::Quat mMetatarsal;
        osg::Quat mToes;

        double length() const { return mOffsets[Calf].x() + mOffsets[Foot].x(); }
    };

    RestingLeg getRestingLeg(const SceneUtil::KeyframeHolder& beast, float idle, const Side& side)
    {
        const auto at = [&](std::string_view bone) { return Track(beast, beast, idle, bone).at(idle); };
        RestingLeg result;
        Placed placed = at(sTrunk[0]).child(at(sTrunk[1])).child(at(sTrunk[2]));
        std::array<osg::Quat, 4> turns;
        for (int joint = Thigh; joint <= Toes; ++joint)
        {
            const Placed local = at(side.mBones[joint]);
            result.mOffsets[joint] = local.mPosition;
            placed = placed.child(local);
            turns[joint] = placed.mRotation;
        }
        const osg::Quat ground = flat(turns[Toes] * osg::Vec3d(1, 0, 0)).inverse();
        result.mMetatarsal = turn(ground, turns[Foot]);
        result.mToes = turn(ground, turns[Toes]);
        return result;
    }

    /// The person's leg at one moment.
    struct Pose
    {
        std::array<osg::Quat, 3> mLocal;
        osg::Vec3d mHip;
        osg::Vec3d mKnee;
        Placed mAnkle;
        osg::Vec3d mRight; // along the hips, level

        /// How far the foot stands on its sole, 0 to 1: 0 for one lying on its side, its heel or its toes.
        double standing() const { return smooth((-(mAnkle.mRotation * osg::Vec3d(1, 0, 0)).z() - 0.35) / 0.35); }

        /// The foot's lowest point: its toes, or its heel under the ankle.
        double sole() const
        {
            const osg::Vec3d toes = mAnkle.mPosition + mAnkle.mRotation * osg::Vec3d(0, sToesAhead, 0);
            return std::min(toes.z(), mAnkle.mPosition.z() - sAnkleHeight);
        }

        /// How far the leg bears the body, 0 to 1: 0 for one lying down or in the air above it.
        double bearing(double length) const
        {
            return smooth(((mHip.z() - mAnkle.mPosition.z()) / length - 0.40) / 0.40);
        }

        /// The way the knee bends, with a little ahead and out for a leg that is nearly straight.
        osg::Vec3d kneeAim(double outward) const
        {
            const osg::Vec3d out = mRight * outward;
            const osg::Vec3d ahead(-mRight.y(), mRight.x(), 0);
            const osg::Vec3d aim = mKnee - (mHip + mAnkle.mPosition) * 0.5 + ahead * 2 + out * 1.5;
            return unit(aim * out < 0 ? without(aim, out) : aim);
        }
    };

    std::array<Pose, 2> getPoses(const Body& body, float time)
    {
        std::array<Pose, 2> result;
        const Placed spine = body.spine(time);
        for (std::size_t side = 0; side < result.size(); ++side)
        {
            std::array<Placed, 3> placed;
            for (int joint = Thigh; joint <= Foot; ++joint)
            {
                const Placed local = body.leg(side).mTracks[joint].at(time);
                result[side].mLocal[joint] = local.mRotation;
                placed[joint] = (joint == Thigh ? spine : placed[joint - 1]).child(local);
            }
            result[side].mHip = placed[Thigh].mPosition;
            result[side].mKnee = placed[Calf].mPosition;
            result[side].mAnkle = placed[Foot];
        }
        const osg::Vec3d hips = result[1].mHip - result[0].mHip;
        result[0].mRight = result[1].mRight = unit(osg::Vec3d(hips.x(), hips.y(), 0));
        return result;
    }

    /// The hock and toes that stand for a person's foot.
    struct BeastFoot
    {
        Placed mHock;
        osg::Quat mToes;
    };

    /// The hock swung about the toes toward the hip before the knee straightens.
    Placed bringWithinReach(const osg::Vec3d& hip, const Placed& hock, const osg::Vec3d& toes, double length)
    {
        const osg::Vec3d fromHip = hock.mPosition - hip;
        const double distance = fromHip.length();
        const double want = soften(distance, sReachEased * length, sReachMost * length);
        if (want >= distance - 1e-6)
            return hock;
        const osg::Vec3d was = unit(hock.mPosition - toes);
        const osg::Vec3d toHip = unit(hip - toes);
        const double bone = (hock.mPosition - toes).length();
        const double far = (hip - toes).length();
        osg::Vec3d now;
        if (far >= want + bone) // out of reach even at full stretch: the toes give way
            now = unit(hip + fromHip * (want / distance) - toes);
        else
        {
            const double cosine = (bone * bone + far * far - want * want) / (2 * bone * far);
            now = toHip * cosine + unit(without(was, toHip)) * std::sqrt(std::max(0.0, 1 - cosine * cosine));
        }
        osg::Quat swing;
        swing.makeRotate(was, now);
        const osg::Vec3d position = far >= want + bone ? hip + fromHip * (want / distance) : toes + now * bone;
        return { turn(swing, hock.mRotation), position };
    }

    BeastFoot getBeastFoot(const RestingLeg& rest, const Pose& person, double outward, const osg::Vec3d& hip)
    {
        const osg::Quat& foot = person.mAnkle.mRotation;
        osg::Vec3d toes = person.mAnkle.mPosition + foot * osg::Vec3d(sAnkleHeight, sBallAhead, outward * sApart);
        osg::Quat metatarsal = foot;
        osg::Quat ground = foot;
        if (const double standing = person.standing(); standing > 0)
        {
            // On its feet: the toes on the ground where the sole is, whatever part of the sole that is.
            const double sole = person.sole();
            toes.z() += standing * (sole - toes.z());
            const osg::Vec3d ahead = foot * osg::Vec3d(0, 1, 0);
            const osg::Quat level = flat(ahead);
            const double pitch = std::asin(std::clamp(ahead.z(), -1.0, 1.0));
            const double tipped = pitch > 0 ? soften(pitch, sMostToesUp / 2, sMostToesUp)
                                            : -soften(-pitch, sMostHeelUp / 2, sMostHeelUp);
            metatarsal = blend(foot, turn(osg::Quat(tipped, level * osg::Vec3d(0, 0, 1)), level), standing);
            ground = blend(foot, level, standing * (1 - smooth(sole / sHanging)));
        }
        metatarsal = turn(metatarsal, rest.mMetatarsal);
        const Placed hock{ metatarsal, toes - metatarsal * rest.mOffsets[Toes] };
        return { bringWithinReach(hip, hock, toes, rest.length()), turn(ground, rest.mToes) };
    }

    /// The leg's turns against their parents that put the hock where it belongs, bending only about the knee's hinge.
    std::array<osg::Quat, 3> reach(
        const RestingLeg& rest, const Placed& hip, const Placed& hock, const osg::Vec3d& aim, const osg::Vec3d& outward)
    {
        const osg::Vec3d toHock = hock.mPosition - hip.mPosition;
        const osg::Vec3d line = unit(toHock);
        const double thigh = rest.mOffsets[Calf].length();
        const double shin = rest.mOffsets[Foot].length();
        const double cosine = (toHock.length2() - thigh * thigh - shin * shin) / (2 * thigh * shin);
        const osg::Quat bend(-std::acos(std::clamp(cosine, -1.0, 1.0)), osg::Vec3d(0, 0, 1));

        osg::Quat swing;
        swing.makeRotate(unit(rest.mOffsets[Calf] + bend * rest.mOffsets[Foot]), line);
        const osg::Vec3d knee = unit(without(swing * rest.mOffsets[Calf], line));
        osg::Vec3d toward = unit(without(aim, line));
        const osg::Vec3d out = unit(without(outward, line));
        toward = unit(toward + out * std::max(0.0, sKneeOut - toward * out));
        const osg::Quat roll(std::atan2((knee ^ toward) * line, knee * toward), line);

        const osg::Quat thighTurn = turn(roll, swing);
        return { turn(hip.mRotation.inverse(), thighTurn), bend,
            turn(turn(thighTurn, bend).inverse(), hock.mRotation) };
    }

    /// Mean of `value` over the samples at most `window` seconds from sample `index`.
    template <class Function>
    auto average(const std::vector<float>& times, std::size_t index, double window, Function&& value)
    {
        const auto near = [&](std::size_t other) { return std::abs(times[other] - times[index]) <= window + 1e-6; };
        auto sum = value(index);
        int count = 1;
        for (std::size_t i = index; i > 0 && near(i - 1); --i, ++count)
            sum += value(i - 1);
        for (std::size_t i = index + 1; i < times.size() && near(i); ++i, ++count)
            sum += value(i);
        return sum / count;
    }

    float getIdleStart(const SceneUtil::KeyframeHolder& skeleton)
    {
        for (const auto& [time, text] : skeleton.mTextKeys)
            if (text == "idle: start")
                return time;
        throw std::runtime_error("a skeleton's clips have no idle");
    }

    osg::ref_ptr<NifOsg::KeyframeController> makeTrack(
        const std::vector<float>& times, const std::vector<osg::Quat>& turns, const osg::Vec3d& offset)
    {
        auto rotations = std::make_shared<Nif::QuaternionKeyMap>();
        rotations->mInterpolationType = Nif::InterpolationType_Linear;
        for (std::size_t i = 0; i < times.size(); ++i)
            rotations->mKeys.emplace_back(times[i], Nif::KeyT<osg::Quat>(turns[i]));
        auto translations = std::make_shared<Nif::Vector3KeyMap>();
        translations->mInterpolationType = Nif::InterpolationType_Linear;
        translations->mKeys.push_back({ times.front(), { osg::Vec3f(offset), {}, {} } });
        return new NifOsg::KeyframeController(std::move(rotations), std::move(translations));
    }
}

namespace NifOsg
{
    bool isPosedOnPerson(const SceneUtil::KeyframeHolder& clip)
    {
        return findTrack(clip, sSides[0].mBones[Foot]) != nullptr && findTrack(clip, sSides[0].mBones[Toes]) == nullptr;
    }

    std::shared_ptr<const SceneUtil::KeyframeHolder> putOnBeast(const SceneUtil::KeyframeHolder& clip,
        const SceneUtil::KeyframeHolder& person, const SceneUtil::KeyframeHolder& beast)
    {
        const float beastIdle = getIdleStart(beast);
        const Body source(clip, person, getIdleStart(person));
        const Body target(clip, beast, beastIdle);
        const std::vector<float> times = source.getKeyTimes();
        std::vector<std::array<Pose, 2>> poses;
        poses.reserve(times.size());
        for (const float time : times)
            poses.push_back(getPoses(source, time));

        auto result = std::make_shared<SceneUtil::KeyframeHolder>(clip);
        for (std::size_t side = 0; side < sSides.size(); ++side)
        {
            const double outward = sSides[side].mOutward;
            const RestingLeg rest = getRestingLeg(beast, beastIdle, sSides[side]);
            std::array<std::vector<osg::Quat>, 4> tracks;
            for (std::size_t i = 0; i < times.size(); ++i)
            {
                const Pose& pose = poses[i][side];
                Placed hip = target.spine(times[i]);
                hip.mPosition += hip.mRotation * rest.mOffsets[Thigh];
                const BeastFoot foot = getBeastFoot(rest, pose, outward, hip.mPosition);
                // A beast's knee is always well bent, a person's often nearly straight, where the way it bends swings
                // about: half the person's way, half straight ahead of the hips.
                const double kneeWindow
                    = std::min({ sKneeWindow, double(times[i] - times.front()), double(times.back() - times[i]) });
                const osg::Vec3d aim = unit(average(times, i, kneeWindow, [&](std::size_t other) {
                    return poses[other][side].kneeAim(outward);
                })) + osg::Vec3d(-pose.mRight.y(), pose.mRight.x(), 0);
                const auto solved = reach(rest, hip, foot.mHock, aim, pose.mRight * outward);

                const double bearing = average(times, i, sBearingWindow,
                    [&](std::size_t other) { return poses[other][side].bearing(rest.length()); });
                for (int joint = Thigh; joint <= Foot; ++joint)
                    tracks[joint].push_back(blend(pose.mLocal[joint], solved[joint], bearing));
                tracks[Toes].push_back(blend(turn(rest.mMetatarsal.inverse(), rest.mToes),
                    turn(foot.mHock.mRotation.inverse(), foot.mToes), bearing));
            }
            for (int joint = Thigh; joint <= Toes; ++joint)
            {
                const std::string_view bone = sSides[side].mBones[joint];
                std::erase_if(result->mKeyframeControllers,
                    [&](const auto& track) { return Misc::StringUtils::ciEqual(track.first, bone); });
                result->mKeyframeControllers.emplace(bone, makeTrack(times, tracks[joint], rest.mOffsets[joint]));
            }
        }
        return result;
    }
}
