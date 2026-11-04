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
        // ~50 m: a ray that reaches nothing within it has left the place
        constexpr float sRayLength = 3500.0f;
        // ray segments per update (30 a second), and after a jump
        constexpr int sSegmentsPerUpdate = 32;
        constexpr int sSegmentsAfterJump = 192;
        // reflections a path may have before a new one leaves the listener
        constexpr int sMaxOrder = 12;
        // how long traced paths count: the statistics fade with this time constant (Schissler and Manocha smooth the
        // late reverb over 1-3 s)
        constexpr float sMemory = 1.0f;
        constexpr float sEaseTime = 0.3f;
        constexpr float sJumpDistance = 300.0f;
        constexpr float sSpeedOfSound = 343.0f;
        // energy a surface absorbs per reflection: Morrowind's places are plaster, stone and wood, with furniture
        constexpr float sAbsorption = 0.16f;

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

    void Acoustics::Statistics::fade(double factor)
    {
        mSegments *= factor;
        mEscapes *= factor;
        mLength *= factor;
        mFirstRays *= factor;
        mFirstEscapes *= factor;
        mFirstLength *= factor;
    }

    bool Acoustics::logging()
    {
        return logEnabled();
    }

    Acoustics::Acoustics()
    {
        // evenly spread over the sphere (Fibonacci lattice)
        const float golden = static_cast<float>(osg::PI) * (3.0f - std::sqrt(5.0f));
        for (std::size_t i = 0; i < sPrimaryCount; ++i)
        {
            const float z = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / sPrimaryCount;
            const float radius = std::sqrt(1.0f - z * z);
            const float angle = golden * static_cast<float>(i);
            mDirections[i] = osg::Vec3f(std::cos(angle) * radius, std::sin(angle) * radius, z);
        }
        mFirstDistances.fill(0.0f);
        mReverb.mGain = 0.0f;
        mTarget.mGain = 0.0f;
    }

    float Acoustics::random()
    {
        // xorshift32: paths need spread, not quality
        mRandom ^= mRandom << 13;
        mRandom ^= mRandom >> 17;
        mRandom ^= mRandom << 5;
        return static_cast<float>(mRandom >> 8) / static_cast<float>(1u << 24);
    }

    void Acoustics::step(const osg::Vec3f& listener)
    {
        if (!mPathActive)
        {
            mPathOrigin = listener;
            mPathDirection = mDirections[mNextPrimary];
            mNextPrimary = (mNextPrimary + 1) % sPrimaryCount;
            mPathOrder = 0;
            mPathActive = true;
        }

        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const MWPhysics::RayCastingResult hit
            = rays->castRay(mPathOrigin, mPathOrigin + mPathDirection * sRayLength, sMask);
        const bool first = mPathOrder == 0;
        if (first)
            mStatistics.mFirstRays += 1.0;
        else
            mStatistics.mSegments += 1.0;

        if (!hit.mHit)
        {
            if (first)
                mStatistics.mFirstEscapes += 1.0;
            else
                mStatistics.mEscapes += 1.0;
            mPathActive = false;
            return;
        }

        const float distance = (hit.mHitPos - mPathOrigin).length() / Constants::UnitsPerMeter;
        if (first)
        {
            mStatistics.mFirstLength += distance;
            mFirstDistances[mFirstCount++ % mFirstDistances.size()] = distance;
        }
        else
            mStatistics.mLength += distance;

        if (++mPathOrder > sMaxOrder)
        {
            mPathActive = false;
            return;
        }

        // a diffuse (Lambertian) reflection: cosine-weighted about the surface facing the path
        osg::Vec3f normal = hit.mHitNormal;
        if (normal * mPathDirection > 0.0f)
            normal = -normal;
        normal.normalize();
        const osg::Vec3f helper = std::abs(normal.z()) < 0.9f ? osg::Vec3f(0, 0, 1) : osg::Vec3f(1, 0, 0);
        osg::Vec3f tangent = helper ^ normal;
        tangent.normalize();
        const osg::Vec3f bitangent = normal ^ tangent;
        const float u = random();
        const float angle = 2.0f * static_cast<float>(osg::PI) * random();
        const float r = std::sqrt(u);
        mPathDirection = tangent * (r * std::cos(angle)) + bitangent * (r * std::sin(angle)) + normal * std::sqrt(1.0f - u);
        mPathOrigin = hit.mHitPos + normal * 2.0f;
    }

    void Acoustics::update(const osg::Vec3f& listener, float duration)
    {
        const float strength = Settings::sound().mEnvironmentReverb;
        if (strength <= 0.0f)
        {
            mReverb.mGain = mTarget.mGain = 0.0f;
            mHaveListener = false;
            return;
        }

        const bool jumped = !mHaveListener || (listener - mLastListener).length2() > sJumpDistance * sJumpDistance;
        mHaveListener = true;
        mLastListener = listener;
        if (jumped)
        {
            mStatistics = Statistics();
            mFirstCount = 0;
            mPathActive = false;
        }
        else
            mStatistics.fade(std::exp(-duration / sMemory));
        // paths start where the listener is now; one that started elsewhere still says what the place is like
        for (int count = jumped ? sSegmentsAfterJump : sSegmentsPerUpdate; count > 0; --count)
            step(listener);

        mTarget = fromStatistics(strength);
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
            Log(Debug::Info) << "Acoustics: free path " << mFreePath << " m escape " << mEscape << " open "
                             << mOpenness << " decay " << mReverb.mDecayTime << " s late " << mReverb.mLateGain
                             << " reflections " << mReverb.mReflectionsGain << " at " << mReverb.mReflectionsDelay
                             << " s";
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

    EnvironmentReverb Acoustics::fromStatistics(float strength) const
    {
        const Statistics& s = mStatistics;
        const double hits = s.mSegments - s.mEscapes;
        const double firstHits = s.mFirstRays - s.mFirstEscapes;
        // share of reflections whose sound leaves the place, and of the listener's own view that is open
        const float escape = s.mSegments > 1.0 ? static_cast<float>(s.mEscapes / s.mSegments) : 1.0f;
        const float openness = s.mFirstRays > 0.0 ? static_cast<float>(s.mFirstEscapes / s.mFirstRays) : 1.0f;
        // the mean free path (4V/S in a diffuse room) from wall-to-wall segments; in the open, where few paths bounce
        // twice, from the listener's own rays
        float freePath = 1.0f;
        if (hits > 2.0)
            freePath = static_cast<float>(s.mLength / hits);
        else if (firstHits > 0.0)
            freePath = static_cast<float>(s.mFirstLength / firstHits);

        // small rooms are full: shelves, goods, beds and cloth absorb more of their sound (up to twice the surfaces' share
        // below a 2 m mean free path)
        const float absorption = sAbsorption * (1.0f + std::clamp((6.0f - freePath) / 4.0f, 0.0f, 1.0f));
        // Eyring: T60 = 0.161 V / (-S ln(1 - a)) = 0.04025 l / -ln(energy kept per reflection)
        const float kept = std::max((1.0f - absorption) * (1.0f - escape), 1e-3f);
        const float decay = 0.04025f * freePath / -std::log(kept);

        // first reflections: from a typical nearby surface, not the nearest
        float early = freePath;
        const std::size_t count = std::min(mFirstCount, mFirstDistances.size());
        if (count > 0)
        {
            std::array<float, 32> sorted = mFirstDistances;
            std::sort(sorted.begin(), sorted.begin() + count);
            early = sorted[count / 4];
        }

        const float closed = 1.0f - escape;
        EnvironmentReverb reverb;
        // at 1 a click two metres away in a room is about 5 dB clearer than its reverb (C50), as in real rooms
        reverb.mGain = std::min(1.0f, 0.6f * strength);
        reverb.mDecayTime = std::clamp(decay, 0.1f, 8.0f);
        // the reverberant field holds what does not escape
        reverb.mLateGain = 1.2f * closed * closed;
        // early reflections only a little above the late field: strong ones a few ms after a nearby voice comb-filter it
        // (a tinny, hollow sound across a shop counter)
        reverb.mReflectionsGain = 0.05f + 0.25f * (1.0f - openness) * (1.0f - openness);
        reverb.mReflectionsDelay = std::clamp(2.0f * early / sSpeedOfSound, 0.003f, 0.3f);
        reverb.mLateDelay = std::clamp(freePath / sSpeedOfSound, 0.005f, 0.1f);
        // furnished rooms swallow treble first: a warm, dense tail (a sparse one rings metallically in small rooms)
        reverb.mGainHF = 0.3f + 0.4f * closed;
        reverb.mDecayHFRatio = 0.6f;
        reverb.mDensity = 1.0f;

        auto* self = const_cast<Acoustics*>(this);
        self->mFreePath = freePath;
        self->mEscape = escape;
        self->mOpenness = openness;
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
        // someone across a table or a counter is not behind a wall; only rays round them would clip the furniture
        if (length < 180.0f)
            return 0.0f;
        path /= length;
        osg::Vec3f side = path ^ osg::Vec3f(0.0f, 0.0f, 1.0f);
        if (side.length2() < 1e-4f)
            side = osg::Vec3f(1.0f, 0.0f, 0.0f);
        side.normalize();

        std::vector<MWWorld::ConstPtr> ignore;
        if (!emitter.isEmpty())
            ignore.push_back(emitter);

        // Steam Audio's volumetric occlusion: rays to the sound and to points round it (a sphere of 48 across the path),
        // so a corner blocks part of the way
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const osg::Vec3f up = side ^ path;
        const osg::Vec3f offsets[] = { osg::Vec3f(), side * 48.0f, side * -48.0f, up * 48.0f, up * -48.0f };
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
        return blocked / 5.0f;
    }
}
