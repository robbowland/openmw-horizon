#include "acoustics.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include <components/debug/debuglog.hpp>
#include <components/misc/constants.hpp>
#include <components/settings/values.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwphysics/raycasting.hpp"
#include "../mwworld/class.hpp"

namespace MWSound
{
    namespace
    {
        constexpr int sMask = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap
            | MWPhysics::CollisionType_Door;
        // ~50 m: beyond this a surface adds no reverb worth hearing
        constexpr float sRayLength = 3500.0f;
        // rays per update (30 a second): a full sweep about every 0.13 s
        constexpr std::size_t sRaysPerUpdate = 8;
        constexpr float sJumpDistance = 300.0f;
        constexpr float sEaseTime = 0.5f;
        constexpr float sSpeedOfSound = 343.0f;

        bool logEnabled()
        {
            static const bool enabled = std::getenv("OPENMW_ACOUSTICS_LOG") != nullptr;
            return enabled;
        }

        float lerp(float a, float b, float t)
        {
            return a + (b - a) * t;
        }

        bool differs(float a, float b, float tolerance)
        {
            return std::abs(a - b) > tolerance * std::max(std::abs(a), std::abs(b));
        }
    }

    Acoustics::Acoustics()
    {
        // evenly spread over the sphere (Fibonacci lattice)
        const float golden = static_cast<float>(osg::PI) * (3.0f - std::sqrt(5.0f));
        for (std::size_t i = 0; i < sRayCount; ++i)
        {
            const float z = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / sRayCount;
            const float radius = std::sqrt(1.0f - z * z);
            const float angle = golden * static_cast<float>(i);
            mDirections[i] = osg::Vec3f(std::cos(angle) * radius, std::sin(angle) * radius, z);
        }
        mHits.fill(-1.0f);
        mReverb.mGain = 0.0f;
        mTarget.mGain = 0.0f;
    }

    void Acoustics::update(const osg::Vec3f& listener, float duration)
    {
        const float strength = Settings::sound().mEnvironmentReverb;
        if (strength <= 0.0f)
        {
            mReverb.mGain = mTarget.mGain = 0.0f;
            mHaveSweep = false;
            return;
        }

        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const bool jumped = !mHaveSweep || (listener - mLastListener).length2() > sJumpDistance * sJumpDistance;
        mLastListener = listener;
        if (jumped)
            mNextRay = 0;

        for (std::size_t count = jumped ? sRayCount : sRaysPerUpdate; count > 0; --count)
        {
            const osg::Vec3f& direction = mDirections[mNextRay];
            const MWPhysics::RayCastingResult hit = rays->castRay(listener, listener + direction * sRayLength, sMask);
            mHits[mNextRay] = hit.mHit ? (hit.mHitPos - listener).length() : -1.0f;
            if (++mNextRay == sRayCount)
            {
                mNextRay = 0;
                mTarget = fromSweep(strength);
                mHaveSweep = true;
            }
        }

        if (jumped)
        {
            mReverb = mTarget;
            mJumped = true;
        }
        else
        {
            const float t = 1.0f - std::exp(-duration / sEaseTime);
            mReverb.mDensity = lerp(mReverb.mDensity, mTarget.mDensity, t);
            mReverb.mGain = lerp(mReverb.mGain, mTarget.mGain, t);
            mReverb.mGainHF = lerp(mReverb.mGainHF, mTarget.mGainHF, t);
            mReverb.mDecayTime = lerp(mReverb.mDecayTime, mTarget.mDecayTime, t);
            mReverb.mDecayHFRatio = lerp(mReverb.mDecayHFRatio, mTarget.mDecayHFRatio, t);
            mReverb.mReflectionsGain = lerp(mReverb.mReflectionsGain, mTarget.mReflectionsGain, t);
            mReverb.mReflectionsDelay = lerp(mReverb.mReflectionsDelay, mTarget.mReflectionsDelay, t);
            mReverb.mLateGain = lerp(mReverb.mLateGain, mTarget.mLateGain, t);
            mReverb.mLateDelay = lerp(mReverb.mLateDelay, mTarget.mLateDelay, t);
        }

        if (logEnabled() && (mLogTimer -= duration) <= 0.0f)
        {
            mLogTimer = 1.0f;
            Log(Debug::Info) << "Acoustics: enclosure " << mEnclosure << " size " << mSize << " m decay "
                             << mReverb.mDecayTime << " s late " << mReverb.mLateGain << " reflections "
                             << mReverb.mReflectionsGain << " at " << mReverb.mReflectionsDelay << " s";
        }
    }

    std::optional<EnvironmentReverb> Acoustics::takeReverbUpdate()
    {
        const bool changed = !mSent || mJumped || differs(mSent->mGain, mReverb.mGain, 0.02f)
            || differs(mSent->mDecayTime, mReverb.mDecayTime, 0.02f)
            || differs(mSent->mLateGain, mReverb.mLateGain, 0.03f)
            || differs(mSent->mReflectionsGain, mReverb.mReflectionsGain, 0.03f)
            || differs(mSent->mReflectionsDelay, mReverb.mReflectionsDelay, 0.05f)
            || differs(mSent->mGainHF, mReverb.mGainHF, 0.03f);
        if (!changed)
            return std::nullopt;
        mJumped = false;
        mSent = mReverb;
        return mReverb;
    }

    EnvironmentReverb Acoustics::fromSweep(float strength) const
    {
        int walls = 0, wallHits = 0, roof = 0, roofHits = 0, hits = 0;
        float sum = 0.0f;
        float nearest = sRayLength;
        for (std::size_t i = 0; i < sRayCount; ++i)
        {
            const float z = mDirections[i].z();
            const float distance = mHits[i];
            if (distance >= 0.0f)
            {
                ++hits;
                sum += distance;
            }
            // rays at or above the horizon: the ground under the listener alone makes no room
            if (z > -0.25f)
            {
                ++walls;
                if (distance >= 0.0f)
                {
                    ++wallHits;
                    nearest = std::min(nearest, distance);
                }
            }
            if (z > 0.5f)
            {
                ++roof;
                if (distance >= 0.0f)
                    ++roofHits;
            }
        }

        const float enclosure = 0.5f * static_cast<float>(wallHits) / std::max(walls, 1)
            + 0.5f * static_cast<float>(roofHits) / std::max(roof, 1);
        const float size = (hits > 0 ? sum / hits : sRayLength) / Constants::UnitsPerMeter;
        // rays that escape are absorbed: an open place keeps little sound
        const float absorption = 0.25f + 0.75f * (1.0f - enclosure);

        EnvironmentReverb reverb;
        reverb.mGain = std::min(1.0f, 0.3162f * strength);
        // Sabine's decay for a sphere of the mean distance (V/S = r/3)
        reverb.mDecayTime = std::clamp(0.0537f * std::max(size, 1.5f) / absorption, 0.25f, 7.0f);
        reverb.mLateGain = 0.05f + 1.2f * enclosure * enclosure;
        reverb.mReflectionsGain = 0.05f + 0.45f * enclosure;
        reverb.mReflectionsDelay
            = std::clamp(2.0f * nearest / Constants::UnitsPerMeter / sSpeedOfSound, 0.003f, 0.3f);
        reverb.mLateDelay = std::clamp(size / sSpeedOfSound, 0.005f, 0.1f);
        reverb.mGainHF = 0.4f + 0.5f * enclosure;
        reverb.mDensity = std::clamp(size / 6.0f, 0.3f, 1.0f);

        const_cast<Acoustics*>(this)->mEnclosure = enclosure;
        const_cast<Acoustics*>(this)->mSize = size;
        return reverb;
    }

    float Acoustics::occlusion(
        const osg::Vec3f& listener, const osg::Vec3f& source, const MWWorld::ConstPtr& emitter) const
    {
        osg::Vec3f target = source;
        if (!emitter.isEmpty() && emitter.getClass().isActor())
            target.z() += 64.0f;

        osg::Vec3f path = target - listener;
        const float length = path.length();
        if (length < 100.0f)
            return 0.0f;
        path /= length;
        osg::Vec3f side = path ^ osg::Vec3f(0.0f, 0.0f, 1.0f);
        if (side.length2() < 1e-4f)
            side = osg::Vec3f(1.0f, 0.0f, 0.0f);
        side.normalize();

        std::vector<MWWorld::ConstPtr> ignore;
        if (!emitter.isEmpty())
            ignore.push_back(emitter);

        // a ray to the sound and one past each side of it: a corner blocks some of the way
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const osg::Vec3f offsets[] = { osg::Vec3f(), side * 60.0f, side * -60.0f };
        int blocked = 0;
        for (const osg::Vec3f& offset : offsets)
        {
            osg::Vec3f to = target + offset - listener;
            const float distance = to.normalize();
            // stop short of the sound: the ground or wall it sits on is not in the way
            const float end = distance - std::min(64.0f, distance * 0.25f);
            if (rays->castRay(listener, listener + to * end, ignore, {}, sMask).mHit)
                ++blocked;
        }
        return blocked / 3.0f;
    }
}
