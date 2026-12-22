#include "acoustics.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <tuple>
#include <string_view>
#include <vector>

#include <glm/geometric.hpp>

#include <components/debug/debuglog.hpp>
#include <components/misc/constants.hpp>
#include <components/misc/convert.hpp>
#include <components/misc/math.hpp>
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
        // how long traced paths count: the statistics fade with this time constant (Schissler and Manocha smooth the
        // late reverb over 1-3 s)
        constexpr float sMemory = 1.0f;
        constexpr float sEaseTime = 0.3f;
        constexpr float sJumpDistance = 300.0f;
        constexpr float sSpeedOfSound = 343.0f;
        // What the collision does not show absorbs too: people, small clutter, cloth. Added to built (not natural)
        // surfaces, doubled in small rooms, which are the fullest.
        constexpr float sFurnishing = 0.12f;

        // Steam Audio's material presets (absorption, then transmission, below 800 Hz, 800 Hz-8 kHz, above 8 kHz),
        // from its Unity package's material assets; Generic is its Default.
        constexpr Acoustics::Material sGeneric{ 0.10f, 0.20f, 0.30f, true, 0.100f, 0.050f, 0.030f };
        // dressed stone: Velothi, Vivec, temples
        constexpr Acoustics::Material sBrick{ 0.03f, 0.04f, 0.07f, true, 0.015f, 0.015f, 0.015f };
        // Imperial, Hlaalu, Redoran walls
        constexpr Acoustics::Material sPlaster{ 0.12f, 0.06f, 0.04f, true, 0.056f, 0.056f, 0.004f };
        // Nord halls, shacks, furniture
        constexpr Acoustics::Material sWood{ 0.11f, 0.07f, 0.06f, true, 0.070f, 0.014f, 0.005f };
        constexpr Acoustics::Material sMetal{ 0.20f, 0.07f, 0.06f, true, 0.200f, 0.025f, 0.010f }; // Dwemer
        constexpr Acoustics::Material sGlass{ 0.06f, 0.03f, 0.02f, true, 0.060f, 0.044f, 0.011f };
        // beds, rugs, drapes, tents
        constexpr Acoustics::Material sCarpet{ 0.24f, 0.69f, 0.73f, true, 0.020f, 0.005f, 0.003f };
        // caves, cliffs, boulders
        constexpr Acoustics::Material sRock{ 0.13f, 0.20f, 0.24f, false, 0.015f, 0.002f, 0.001f };
        // terrain (Steam Audio's gravel)
        constexpr Acoustics::Material sGround{ 0.60f, 0.70f, 0.80f, false, 0.031f, 0.012f, 0.008f };

        // rays from a blocked sound, the Fibonacci directions taken with this stride from a random start (half of it
        // for the first test from a place: a new sound has no earlier tests to average with), and the reflections
        // each path may have
        constexpr std::size_t sPathStride = 4;
        constexpr int sPathOrders = 2;
        // the diffuse rain's 1/d^2 is no estimate within the listener's own size; closer surfaces count as this far
        constexpr float sNearest = 100.0f;
        // a new sound within this distance of a recent test's sound and listener takes that test's result
        constexpr float sReuseDistance = 48.0f;
        constexpr float sReuseAge = 3.0f;
        // A few random rays find the ways round: one that happens to reach a surface by the listener would bring all
        // of the sound round. Each ray brings at most this share (path tracing's firefly clamp), and a new test from
        // about the same place as one within sMergeAge takes their mean, of up to sMergeCount tests.
        constexpr float sRayShare = 0.25f;
        constexpr float sMergeAge = 10.0f;
        constexpr float sMergeCount = 4.0f;
        // A probe hears the room about a sound with a burst of segments when it is made (the sound's own object not
        // counted); sounds within reach of it, with nothing between, are in its room. A room no sound was in for a
        // while is given to the next.
        constexpr int sProbeBurst = 256;
        // short paths: more of them, from more directions
        constexpr int sProbeOrder = 4;
        constexpr float sProbeReach = 256.0f;
        constexpr float sRoomRelease = 1.0f;
        // A path that hits something at once (a sound on a surface) is dropped. A probe with fewer first rays than
        // this, or with most of them hitting within sBuried (a sound inside something), says nothing.
        constexpr float sInside = 8.0f;
        constexpr double sProbeFirstRays = 8.0;
        constexpr float sBuried = 32.0f;

        // the material of a mesh, from words in its path (vanilla, Tamriel Data and OAAB naming)
        const Acoustics::Material* classify(std::string_view model)
        {
            const auto has = [&](std::initializer_list<std::string_view> words) {
                for (std::string_view word : words)
                    if (model.find(word) != std::string_view::npos)
                        return true;
                return false;
            };
            if (has({ "bed", "rug", "carpet", "tapestry", "banner", "curtain", "drape", "pillow", "cushion", "sack",
                    "bedroll", "yurt", "tent", "cloth", "hay", "straw", "fur_" }))
                return &sCarpet;
            if (has({ "glass", "window" }))
                return &sGlass;
            if (has({ "dwrv", "dwe_", "dwemer", "_dw_" }))
                return &sMetal;
            if (has({ "cave", "terrain_", "rock", "boulder", "cliff", "lava", "mud", "mold_", "grotto", "bm_ic",
                    "stalag", "sewer" }))
                return &sRock;
            if (has({ "nord", "wood", "furn_", "crate", "barrel", "shelf", "table", "bench", "chair", "plank",
                    "shack", "hut", "dock", "pier", "boat", "telvanni", "cupboard", "chest", "basket", "closet",
                    "drawer", "desk", "wardrobe", "ladder" })
                || (has({ "door" }) && !has({ "doorway", "doorf", "doorjam" })))
                return &sWood;
            if (has({ "velothi", "in_v_", "ex_v_", "vivec", "temple", "tomb", "daedric", "dae_", "stone", "brick",
                    "ruin", "stronghold", "strong_", "urn", "pillar", "column" }))
                return &sBrick;
            if (has({ "imp", "in_c_", "ex_c_", "hlaalu", "_h_", "redoran", "_r_", "plaster", "in_mh_", "ex_mh_" }))
                return &sPlaster;
            return &sGeneric;
        }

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

        // enough to send again
        bool changed(const EnvironmentReverb& sent, const EnvironmentReverb& reverb)
        {
            return differs(sent.mGain, reverb.mGain, 0.02f) || differs(sent.mDecayTime, reverb.mDecayTime, 0.02f)
                || differs(sent.mLateGain, reverb.mLateGain, 0.03f)
                || differs(sent.mReflectionsGain, reverb.mReflectionsGain, 0.03f)
                || differs(sent.mReflectionsDelay, reverb.mReflectionsDelay, 0.05f)
                || differs(sent.mGainHF, reverb.mGainHF, 0.03f);
        }

        // two rooms that sound the same: as long a decay, and as strong a tail (or both almost none)
        float unlike(const EnvironmentReverb& a, const EnvironmentReverb& b)
        {
            if (a.mLateGain < 0.1f && b.mLateGain < 0.1f)
                return 0.0f;
            return std::abs(std::log(a.mDecayTime / b.mDecayTime)) + std::abs(a.mLateGain - b.mLateGain);
        }
        constexpr float sAlike = 0.3f;

        // A sound you see in another room (indoors, the listener's room having a tail, farther than this) rings there
        // by the share of the surfaces round it that the listener does not see.
        constexpr float sSeenRoomDistance = 400.0f;
        constexpr float sSeenRoomLate = 0.5f;

        // Steam Audio's deviation model (DeviationModel::utdDeviation, after Tsingos et al. 2001's use of the Uniform
        // Theory of Diffraction): the level of a band of a sound that bends by angle round a wedge's edge. Its bands
        // are ours (below 800 Hz, 800 Hz-8 kHz, above 8 kHz), each at its middle frequency.
        float utdDeviation(float angle, float frequency)
        {
            using Complex = std::complex<float>;
            const float pi = static_cast<float>(osg::PI);
            const auto cot = [](float theta) { return 1.0f / std::tan(theta); };
            const auto nPlus = [&](float n, float x) { return x <= pi * (n - 1.0f) ? 0.0f : 1.0f; };
            const auto nMinus = [&](float n, float x) {
                if (x < pi * (1.0f - n))
                    return -1.0f;
                if (x <= pi * (1.0f + n))
                    return 0.0f;
                return 1.0f;
            };
            const auto a = [&](float n, float beta, float N) {
                const float cosine = std::cos(pi * n * N - 0.5f * beta);
                return 2.0f * cosine * cosine;
            };
            const auto transition = [&](float x) {
                const Complex e = std::polar(1.0f, 0.25f * pi * std::sqrt(x / (x + 1.4f)));
                if (x < 0.8f)
                    return std::sqrt(pi * x) * (1.0f - std::sqrt(x) / (0.7f * std::sqrt(x) + 1.2f)) * e;
                return (1.0f - 0.8f / ((x + 1.25f) * (x + 1.25f))) * e;
            };
            const float n = 2.0f;
            const float alphaI = 0.0f;
            const float alphaD = alphaI + pi + angle;
            const float L = 0.05f;
            const float k = 2.0f * pi * frequency / sSpeedOfSound;
            const Complex e = std::polar(1.0f, -0.25f * pi);
            const Complex d0 = e / (2.0f * n * std::sqrt(2.0f * pi * k));
            const std::array<float, 4> beta{ alphaD - alphaI, alphaD - alphaI, alphaD + alphaI, alphaD + alphaI };
            const std::array<float, 4> t{ cot((pi + beta[0]) / (2.0f * n)), cot((pi - beta[1]) / (2.0f * n)),
                cot((pi + beta[2]) / (2.0f * n)), cot((pi - beta[3]) / (2.0f * n)) };
            const std::array<float, 4> N{ nPlus(n, beta[0]), nMinus(n, beta[1]), nPlus(n, beta[2]), nMinus(n, beta[3]) };
            const std::array<float, 4> epsilon{ beta[0] - 2.0f * pi * n * N[0] + pi,
                -(beta[1] - 2.0f * pi * n * N[1] - pi), beta[2] - 2.0f * pi * n * N[2] + pi,
                -(beta[3] - 2.0f * pi * n * N[3] - pi) };
            Complex sum;
            for (std::size_t i = 0; i < 4; ++i)
            {
                if (std::isfinite(t[i]))
                    sum += t[i] * transition(k * L * a(n, beta[i], N[i]));
                else
                    sum += n * e
                        * (std::sqrt(2.0f * pi * k * L) * (epsilon[i] > 0.0f ? 1.0f : -1.0f)
                            - 2.0f * k * L * epsilon[i] * e);
            }
            return std::abs(d0 * sum);
        }

        // Steam Audio's EQ for a path bent by angle: each band against no bend, the loudest band 1 (the paths round
        // give the level already, so only the tilt is taken)
        std::array<float, 3> bendEq(float angle)
        {
            static constexpr std::array<float, 3> frequencies{ 400.0f, 4400.0f, 15000.0f };
            std::array<float, 3> eq;
            float loudest = 0.0f;
            for (std::size_t band = 0; band < 3; ++band)
            {
                eq[band] = utdDeviation(std::max(angle, 1e-4f), frequencies[band])
                    / utdDeviation(1e-4f, frequencies[band]);
                loudest = std::max(loudest, eq[band]);
            }
            for (float& gain : eq)
                gain = std::max(gain / std::max(loudest, 1e-6f), 0.0625f);
            return eq;
        }
    }

    void Acoustics::Statistics::fade(double factor)
    {
        mSegments *= factor;
        mEscapes *= factor;
        mLength *= factor;
        mFirstRays *= factor;
        mFirstEscapes *= factor;
        mFirstUp *= factor;
        mFirstUpEscapes *= factor;
        mFirstSide *= factor;
        mFirstSideEscapes *= factor;
        mFirstLength *= factor;
        mFirstWalls *= factor;
        mReflections *= factor;
        mAbsorbedLow *= factor;
        mAbsorbedMid *= factor;
        mAbsorbedHigh *= factor;
        mBuilt *= factor;
    }

    const Acoustics::Material& Acoustics::material(const MWWorld::Ptr& hit)
    {
        if (hit.isEmpty())
            return sGround;
        const ESM::RefId& id = hit.getCellRef().getRefId();
        auto found = mMaterials.find(id);
        if (found == mMaterials.end())
        {
            const std::string_view model = hit.getClass().getModel(hit).value();
            found = mMaterials.emplace(id, classify(model)).first;
            if (logEnabled())
            {
                const Material* m = found->second;
                const char* name = m == &sBrick ? "stone" : m == &sPlaster ? "plaster" : m == &sWood ? "wood"
                    : m == &sMetal ? "metal" : m == &sGlass ? "glass" : m == &sCarpet ? "cloth"
                    : m == &sRock ? "rock" : "generic";
                Log(Debug::Info) << "Acoustics: material " << name << " for " << model;
            }
        }
        return *found->second;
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
        mReverb.mGain = 0.0f;
        mTarget.mGain = 0.0f;
        mRoomProbe.fill(-1);
        mRoomQuiet.fill(1e9f);
    }

    float Acoustics::random()
    {
        // xorshift32: paths need spread, not quality
        mRandom ^= mRandom << 13;
        mRandom ^= mRandom >> 17;
        mRandom ^= mRandom << 5;
        return static_cast<float>(mRandom >> 8) / static_cast<float>(1u << 24);
    }

    void Acoustics::step(Place& place, const osg::Vec3f& origin, const std::vector<MWWorld::ConstPtr>* ignore)
    {
        if (!place.mPathActive)
        {
            place.mPathOrigin = origin;
            place.mPathDirection = mDirections[place.mNextPrimary];
            place.mNextPrimary = (place.mNextPrimary + 1) % sPrimaryCount;
            place.mPathOrder = 0;
            place.mPathActive = true;
        }

        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const osg::Vec3f end = place.mPathOrigin + place.mPathDirection * sRayLength;
        const MWPhysics::RayCastingResult hit = ignore ? rays->castRay(place.mPathOrigin, end, *ignore, {}, sMask)
                                                       : rays->castRay(place.mPathOrigin, end, sMask);
        const bool first = place.mPathOrder == 0;
        if (first && ignore && hit.mHit && (hit.mHitPos - place.mPathOrigin).length2() < sInside * sInside)
        {
            place.mPathActive = false;
            return;
        }
        Statistics& statistics = place.mStatistics;
        // overhead: rays more than 45 degrees up (lower ones see a town's walls, not what is overhead)
        const bool up = first && place.mPathDirection.z() > 0.707f;
        const bool side = first && std::abs(place.mPathDirection.z() - 0.085f) < 0.255f; // 10 below to 20 above level
        if (first)
            statistics.mFirstRays += 1.0;
        else
            statistics.mSegments += 1.0;
        if (up)
            statistics.mFirstUp += 1.0;
        if (side)
            statistics.mFirstSide += 1.0;

        if (!hit.mHit)
        {
            if (up)
                statistics.mFirstUpEscapes += 1.0;
            if (side)
                statistics.mFirstSideEscapes += 1.0;
            if (first)
                statistics.mFirstEscapes += 1.0;
            else
                statistics.mEscapes += 1.0;
            place.mPathActive = false;
            return;
        }

        const float distance = (hit.mHitPos - place.mPathOrigin).length() / Constants::UnitsPerMeter;
        const Material& surface = material(hit.mHitObject);
        statistics.mReflections += 1.0;
        statistics.mAbsorbedLow += surface.mLow;
        statistics.mAbsorbedMid += surface.mMid;
        statistics.mAbsorbedHigh += surface.mHigh;
        statistics.mBuilt += surface.mBuilt ? 1.0 : 0.0;
        if (first)
        {
            statistics.mFirstLength += distance;
            place.mFirstDistances[place.mFirstCount++ % place.mFirstDistances.size()] = distance;
            // a quarter of the rays point more than 60 degrees down, at the ground
            if (place.mPathDirection.z() > -0.5f)
            {
                statistics.mFirstWalls += 1.0;
                place.mWallDistances[place.mWallCount++ % place.mWallDistances.size()] = distance;
            }
        }
        else
            statistics.mLength += distance;

        if (++place.mPathOrder > place.mMaxOrder)
        {
            place.mPathActive = false;
            return;
        }

        // a diffuse reflection off the surface facing the path
        osg::Vec3f normal = hit.mHitNormal;
        if (normal * place.mPathDirection > 0.0f)
            normal = -normal;
        normal.normalize();
        place.mPathDirection = diffuse(normal);
        place.mPathOrigin = hit.mHitPos + normal * 2.0f;
    }

    osg::Vec3f Acoustics::diffuse(const osg::Vec3f& normal)
    {
        const osg::Vec3f helper = std::abs(normal.z()) < 0.9f ? osg::Vec3f(0, 0, 1) : osg::Vec3f(1, 0, 0);
        osg::Vec3f tangent = helper ^ normal;
        tangent.normalize();
        const osg::Vec3f bitangent = normal ^ tangent;
        const float u = random();
        const float angle = 2.0f * static_cast<float>(osg::PI) * random();
        const float r = std::sqrt(u);
        return tangent * (r * std::cos(angle)) + bitangent * (r * std::sin(angle)) + normal * std::sqrt(1.0f - u);
    }

    void Acoustics::tracePaths(const osg::Vec3f& listener, const osg::Vec3f& source, float distance,
        const std::vector<MWWorld::ConstPtr>& ignore, std::size_t stride, std::array<float, 3>& energy,
        osg::Vec3f& direction)
    {
        // Diffuse rain (Schroeder, Heinz): a ray carries 1/N of the sound's energy; a Lambertian surface it reaches
        // sends cos(theta) r^2 / d^2 of what it reflects to a listener of radius r at distance d, against
        // r^2 / (4 D^2) that the unblocked sound at distance D would give. Paths continue diffusely (cosine-weighted,
        // so each reflection only scales by what the surface does not absorb). The direction is Sound Physics
        // Remastered's: each surface's direction weighted by 1 / (length of its whole path)^2, in metres.
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const std::size_t count = sPrimaryCount / stride;
        const float scale = 4.0f * distance * distance / static_cast<float>(count);
        // more rays, each a smaller share
        const float share = sRayShare * static_cast<float>(stride) / static_cast<float>(sPathStride);
        const std::size_t start = static_cast<std::size_t>(random() * stride) % stride;
        for (std::size_t i = 0; i < count; ++i)
        {
            osg::Vec3f origin = source;
            osg::Vec3f ray = mDirections[start + i * stride];
            std::array<float, 3> carried{ 1.0f, 1.0f, 1.0f };
            float travelled = 0.0f;
            for (int order = 0; order < sPathOrders; ++order)
            {
                const MWPhysics::RayCastingResult hit = rays->castRay(origin, origin + ray * sRayLength, ignore, {}, sMask);
                if (!hit.mHit)
                    break;
                const Material& surface = material(hit.mHitObject);
                carried[0] *= 1.0f - surface.mLow;
                carried[1] *= 1.0f - surface.mMid;
                carried[2] *= 1.0f - surface.mHigh;
                osg::Vec3f normal = hit.mHitNormal;
                if (normal * ray > 0.0f)
                    normal = -normal;
                normal.normalize();
                const osg::Vec3f point = hit.mHitPos + normal * 2.0f;
                travelled += (hit.mHitPos - origin).length();
                osg::Vec3f toListener = listener - point;
                const float reach = toListener.normalize();
                const float cosine = normal * toListener;
                if (cosine > 0.0f && !rays->castRay(point, listener, sMask).mHit)
                {
                    const float near = std::max(reach, sNearest);
                    const float weight = std::min(scale * cosine / (near * near), share);
                    for (std::size_t band = 0; band < 3; ++band)
                        energy[band] += carried[band] * weight;
                    const float whole = (travelled + reach) / Constants::UnitsPerMeter;
                    direction -= toListener / (whole * whole);
                }
                origin = point;
                ray = diffuse(normal);
            }
        }
    }

    bool Acoustics::isElsewhere(const glm::vec3& listener) const
    {
        return !mHaveListener
            || (Misc::Convert::toOsg(listener) - mLastListener).length2() > sJumpDistance * sJumpDistance;
    }

    void Acoustics::update(const glm::vec3& listenerPosition, float duration)
    {
        const osg::Vec3f listener = Misc::Convert::toOsg(listenerPosition);
        for (Recent& recent : mRecent)
            recent.mAge += duration;
        for (Probe& probe : mProbes)
            probe.mUnused += duration;
        for (float& quiet : mRoomQuiet)
            quiet += duration;
        const float strength = Settings::sound().mEnvironmentReverb;
        if (strength <= 0.0f)
        {
            mReverb.mGain = mTarget.mGain = 0.0f;
            mHaveListener = false;
            return;
        }

        const bool jumped = isElsewhere(listenerPosition);
        mHaveListener = true;
        mLastListener = listener;
        if (jumped)
        {
            // another place (interiors share coordinates): forget its paths, probes, rooms and tests
            mListener = Place();
            for (Probe& probe : mProbes)
                probe = Probe();
            mRoomProbe.fill(-1);
            for (Recent& recent : mRecent)
                recent.mAge = 1e9f;
        }
        else
            mListener.mStatistics.fade(std::exp(-duration / sMemory));
        // paths start where the listener is now; one that started elsewhere still says what the place is like
        for (int count = jumped ? sSegmentsAfterJump : sSegmentsPerUpdate; count > 0; --count)
            step(mListener, listener);


        mTarget = fromPlace(mListener, strength, mOutdoors, &mEstimate);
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
            mReverb.mDecayLFRatio = lerp(mReverb.mDecayLFRatio, mTarget.mDecayLFRatio, t);
            mReverb.mReflectionsGain = lerp(mReverb.mReflectionsGain, mTarget.mReflectionsGain, t);
            mReverb.mReflectionsDelay = lerp(mReverb.mReflectionsDelay, mTarget.mReflectionsDelay, t);
            mReverb.mLateGain = lerp(mReverb.mLateGain, mTarget.mLateGain, t);
            mReverb.mLateDelay = lerp(mReverb.mLateDelay, mTarget.mLateDelay, t);
        }

        if (logEnabled() && (mLogTimer -= duration) <= 0.0f)
        {
            mLogTimer = 1.0f;
            Log(Debug::Info) << "Acoustics: free path " << mEstimate.mFreePath << " m escape " << mEstimate.mEscape
                             << " open " << mEstimate.mOpenness << " sky " << sky() << " shelter " << shelter() << " walls " << mEstimate.mWalled << " absorption " << mEstimate.mAbsorption << " decay " << mReverb.mDecayTime
                             << " s (HF x" << mReverb.mDecayHFRatio << ", LF x" << mReverb.mDecayLFRatio << ") late "
                             << mReverb.mLateGain
                             << " reflections " << mReverb.mReflectionsGain << " at " << mReverb.mReflectionsDelay
                             << " s";
        }
    }

    std::optional<EnvironmentReverb> Acoustics::takeReverbUpdate()
    {
        if (mSent && !mJumped && !changed(*mSent, mReverb))
            return std::nullopt;
        mJumped = false;
        mSent = mReverb;
        return mReverb;
    }

    float Acoustics::sky() const
    {
        const Statistics& s = mListener.mStatistics;
        return s.mFirstUp >= 4.0 ? static_cast<float>(s.mFirstUpEscapes / s.mFirstUp) : 1.f;
    }

    float Acoustics::shelter() const
    {
        const Statistics& s = mListener.mStatistics;
        const float sides = s.mFirstSide >= 4.0 ? static_cast<float>(s.mFirstSideEscapes / s.mFirstSide) : 1.f;
        return (1.f - sky()) * (1.f - sides);
    }

    EnvironmentReverb Acoustics::fromPlace(const Place& place, float strength, bool outdoors, Estimate* estimate)
    {
        const Statistics& s = place.mStatistics;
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

        // the mean absorption of what the paths hit, per band, plus the furnishing of built places (more in small
        // rooms, the fullest: up to twice below a 2 m mean free path)
        const double reflections = std::max(s.mReflections, 1e-6);
        const float built = static_cast<float>(s.mBuilt / reflections);
        const float furnishing
            = sFurnishing * built * (1.0f + std::clamp((6.0f - freePath) / 4.0f, 0.0f, 1.0f));
        const auto absorbed = [&](double sum, float fallback) {
            return s.mReflections > 1.0 ? std::min(static_cast<float>(sum / reflections) + furnishing, 0.95f)
                                        : fallback;
        };
        const float absorptionMid = absorbed(s.mAbsorbedMid, sGeneric.mMid);
        const float absorptionLow = absorbed(s.mAbsorbedLow, sGeneric.mLow);
        const float absorptionHigh = absorbed(s.mAbsorbedHigh, sGeneric.mHigh);
        // Eyring: T60 = 0.161 V / (-S ln(1 - a)) = 0.04025 l / -ln(energy kept per reflection), per band
        const auto eyring = [&](float absorption) {
            const float kept = std::max((1.0f - absorption) * (1.0f - escape), 1e-3f);
            return 0.04025f * freePath / -std::log(kept);
        };
        const float decay = eyring(absorptionMid);

        // first reflections: from a typical nearby wall or ceiling, not the nearest, and not the ground below: its
        // reflection reaches the listener with the sound, and timed as an echo off the ground at the listener's feet
        // it comb-filtered every sound in the open (5.6 ms in Seyda Neen's square, a tinny sound)
        float early = freePath;
        const std::size_t count = std::min(place.mWallCount, place.mWallDistances.size());
        if (count > 0)
        {
            std::array<float, 32> sorted = place.mWallDistances;
            std::sort(sorted.begin(), sorted.begin() + count);
            early = sorted[count / 4];
        }
        // how much of what the listener sees round and above it is walls and ceilings: all of it in a room
        const float walled = s.mFirstRays > 0.0
            ? std::min(1.0f, static_cast<float>(s.mFirstWalls / (0.75 * s.mFirstRays)))
            : 0.0f;

        const float closed = 1.0f - escape;
        EnvironmentReverb reverb;
        // at 1 a click two metres away in a room is about 5 dB clearer than its reverb (C50), as in real rooms
        reverb.mGain = std::min(1.0f, 0.6f * strength);
        reverb.mDecayTime = std::clamp(decay, 0.1f, 8.0f);
        // the reverberant field holds what stays three reflections (EFX's late reverb follows the early ones), and none
        // of it comes from the sky the listener sees: outdoors the share that escapes alone kept a street's tail 4 dB
        // under a room's (Balmora 0.76 against 1.2). Rooms (nothing escapes, nothing open) keep 1.2.
        reverb.mLateGain = 1.2f * closed * closed * closed * (1.0f - openness);
        // early reflections only a little above the late field: strong ones a few ms after a nearby voice comb-filter it
        // (a tinny, hollow sound across a shop counter); as strong as the walls round the listener
        reverb.mReflectionsGain = 0.05f + 0.25f * walled * walled;
        reverb.mReflectionsDelay = std::clamp(2.0f * early / sSpeedOfSound, 0.003f, 0.3f);
        reverb.mLateDelay = std::clamp(freePath / sSpeedOfSound, 0.005f, 0.1f);
        // furnished rooms swallow treble first: a warm, dense tail (a sparse one rings metallically in small rooms)
        reverb.mGainHF = 0.3f + 0.4f * closed;
        // treble and bass fade at their own rates (EFX ranges: 0.1-2.0)
        reverb.mDecayHFRatio = std::clamp(eyring(absorptionHigh) / std::max(decay, 1e-3f), 0.1f, 2.0f);
        reverb.mDecayLFRatio = std::clamp(eyring(absorptionLow) / std::max(decay, 1e-3f), 0.1f, 2.0f);
        reverb.mDensity = 1.0f;
        if (outdoors)
        {
            // under open sky the echoes keep [Sound] outdoor reverb of their level (a street's walls and the hills
            // gave a room's worth in the open), all of them under a roof, a bridge or an arcade
            const float sky = s.mFirstUp >= 4.0 ? static_cast<float>(s.mFirstUpEscapes / s.mFirstUp) : 1.0f;
            const float keep = lerp(1.0f, Settings::sound().mOutdoorReverb, sky);
            reverb.mLateGain *= keep;
            reverb.mReflectionsGain *= keep;
        }

        if (estimate)
            *estimate = Estimate{ freePath, escape, openness, absorptionMid, walled };
        return reverb;
    }

    Occlusion Acoustics::occlusion(
        const glm::vec3& listenerPosition, const glm::vec3& source, const MWWorld::ConstPtr& emitter, bool first)
    {
        Occlusion result;
        const osg::Vec3f listener = Misc::Convert::toOsg(listenerPosition);
        osg::Vec3f target = Misc::Convert::toOsg(source);
        if (!emitter.isEmpty() && emitter.getClass().isActor())
            target.z() += 64.0f;

        osg::Vec3f path = target - listener;
        const float length = path.length();
        // someone across a table or a counter is not behind a wall; only rays round them would clip the furniture
        if (length < 180.0f)
            return result;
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
        MWPhysics::RayCastingResult wall;
        for (const osg::Vec3f& offset : offsets)
        {
            osg::Vec3f to = target + offset - listener;
            const float distance = to.normalize();
            // stop short of the sound: the ground or wall it sits on is not in the way
            const float end = distance - std::min(64.0f, distance * 0.25f);
            const MWPhysics::RayCastingResult hit = rays->castRay(listener, listener + to * end, ignore, {}, sMask);
            if (hit.mHit)
            {
                if (blocked++ == 0)
                    wall = hit;
            }
        }
        result.mBlocked = blocked / 5.0f;
        if (blocked == 0)
        {
            // seen, but maybe in another room (a hall seen through a door)
            if (length >= sSeenRoomDistance && mReverb.mLateGain >= sSeenRoomLate)
            {
                result.mRoom = roomFor(target, ignore);
                if (result.mRoom >= 0)
                    result.mElsewhere = 1.0f - sharedShare(listener, target, ignore);
            }
            return result;
        }

        // Steam Audio's transmission with one ray: the first surface from the listener, by its material
        const Material& through = material(wall.mHitObject);
        const std::array<float, 3> transmission{ through.mThroughLow, through.mThroughMid, through.mThroughHigh };
        std::array<float, 3> around{ 0.0f, 0.0f, 0.0f };
        osg::Vec3f direction;
        tracePaths(listener, target, length, ignore, first ? sPathStride / 2 : sPathStride, around, direction);
        // what comes round bends round an edge and loses treble
        if (direction.length2() > 0.0f)
        {
            osg::Vec3f way = direction;
            way.normalize();
            const std::array<float, 3> eq = bendEq(bend(listener, target, way, ignore));
            for (std::size_t band = 0; band < 3; ++band)
                around[band] *= eq[band] * eq[band];
        }

        // Steam Audio's direct effect: the open share as it is, the blocked share by what passes (here through the
        // wall and round it, energies added)
        const float open = 1.0f - result.mBlocked;
        for (std::size_t band = 0; band < 3; ++band)
        {
            const float passes = std::min(1.0f, std::sqrt(transmission[band] * transmission[band] + around[band]));
            result.mGain[band] = open + result.mBlocked * passes;
        }
        // heard from the ways round (Sound Physics Remastered: the sound's own direction counts 1 where it is seen,
        // here by the share seen)
        osg::Vec3f heard = path / length * open + direction;
        if (direction.length2() > 0.0f && heard.normalize() > 1e-6f)
            result.mDirection = Misc::Convert::toGlm(heard);
        // a sound in another room reverberates there: as much of its reverb as of its way is blocked, or as of the
        // surfaces round it are out of the listener's sight, whichever is more
        result.mRoom = roomFor(target, ignore);
        if (result.mRoom >= 0)
            result.mElsewhere = result.mBlocked < 1.0f
                ? std::max(result.mBlocked, 1.0f - sharedShare(listener, target, ignore))
                : 1.0f;
        return result;
    }

    float Acoustics::bend(const osg::Vec3f& listener, const osg::Vec3f& source, const osg::Vec3f& way,
        const std::vector<MWWorld::ConstPtr>& ignore)
    {
        // The edge is about where a walk from the listener along the way round first sees the sound: the bend is the
        // angle there between coming from the listener and going on to the sound. Past the last point the walk can
        // reach without seeing it (more than one edge), the bend from there is a lower bound.
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const float distance = (source - listener).length();
        const MWPhysics::RayCastingResult hit = rays->castRay(listener, listener + way * distance, ignore, {}, sMask);
        const float reach = std::max((hit.mHit ? (hit.mHitPos - listener).length() : distance) - 16.0f, 16.0f);
        constexpr int steps = 6;
        osg::Vec3f edge;
        for (int step = 1; step <= steps; ++step)
        {
            edge = listener + way * (reach * static_cast<float>(step) / steps);
            if (!rays->castRay(edge, source, ignore, {}, sMask).mHit)
                break;
        }
        osg::Vec3f in = edge - listener;
        osg::Vec3f out = source - edge;
        if (in.normalize() < 1e-3f || out.normalize() < 1e-3f)
            return 0.0f;
        const float angle = std::acos(std::clamp(in * out, -1.0f, 1.0f));
        if (logEnabled())
            Log(Debug::Info) << "Acoustics: bend " << osg::RadiansToDegrees(angle) << " deg at " << edge.x() << ","
                             << edge.y() << "," << edge.z();
        return angle;
    }

    float Acoustics::sharedShare(
        const osg::Vec3f& listener, const osg::Vec3f& source, const std::vector<MWWorld::ConstPtr>& ignore)
    {
        // Sound Physics Remastered's shared airspace: of the surfaces round the sound, the share the listener sees
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const std::size_t count = sPrimaryCount / sPathStride;
        const std::size_t start = static_cast<std::size_t>(random() * sPathStride) % sPathStride;
        int hits = 0;
        int seen = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            const osg::Vec3f ray = mDirections[start + i * sPathStride];
            const MWPhysics::RayCastingResult hit = rays->castRay(source, source + ray * sRayLength, ignore, {}, sMask);
            if (!hit.mHit)
                continue;
            ++hits;
            osg::Vec3f normal = hit.mHitNormal;
            if (normal * ray > 0.0f)
                normal = -normal;
            normal.normalize();
            if (!rays->castRay(hit.mHitPos + normal * 2.0f, listener, sMask).mHit)
                ++seen;
        }
        return hits > 0 ? static_cast<float>(seen) / static_cast<float>(hits) : 1.0f;
    }

    int Acoustics::roomFor(const osg::Vec3f& source, const std::vector<MWWorld::ConstPtr>& ignore)
    {
        const float strength = Settings::sound().mEnvironmentReverb;
        if (strength <= 0.0f || !mHaveListener)
            return -1;
        // the nearest probe in the same place (within reach, nothing between)
        std::array<std::pair<float, std::size_t>, std::tuple_size_v<decltype(mProbes)>> near;
        std::size_t nearCount = 0;
        for (std::size_t i = 0; i < mProbes.size(); ++i)
        {
            const float distance2 = (mProbes[i].mPosition - source).length2();
            if (mProbes[i].mMade && distance2 < sProbeReach * sProbeReach)
                near[nearCount++] = { distance2, i };
        }
        std::sort(near.begin(), near.begin() + nearCount);
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        Probe* found = nullptr;
        for (std::size_t i = 0; i < nearCount && !found; ++i)
        {
            Probe& probe = mProbes[near[i].second];
            if (near[i].first < 1.0f || !rays->castRay(source, probe.mPosition, ignore, {}, sMask).mHit)
                found = &probe;
        }
        if (!found)
        {
            // a new probe in place of the one unused longest that no room has
            for (std::size_t i = 0; i < mProbes.size(); ++i)
            {
                if (std::find(mRoomProbe.begin(), mRoomProbe.end(), static_cast<int>(i)) != mRoomProbe.end())
                    continue;
                if (!found || (found->mMade && (!mProbes[i].mMade || mProbes[i].mUnused > found->mUnused)))
                    found = &mProbes[i];
            }
            if (!found)
                return -1;
            *found = Probe();
            found->mPosition = source;
            found->mPlace.mNextPrimary = static_cast<std::size_t>(random() * sPrimaryCount) % sPrimaryCount;
            found->mPlace.mMaxOrder = sProbeOrder;
            for (int count = 0; count < sProbeBurst; ++count)
                step(found->mPlace, source, &ignore);
            found->mMade = true;
            const Place& place = found->mPlace;
            const std::size_t firsts = std::min(place.mFirstCount, place.mFirstDistances.size());
            const std::size_t close = static_cast<std::size_t>(std::count_if(place.mFirstDistances.begin(),
                place.mFirstDistances.begin() + firsts,
                [](float distance) { return distance < sBuried / Constants::UnitsPerMeter; }));
            found->mValid = place.mStatistics.mFirstRays >= sProbeFirstRays && close * 2 < firsts;
            Estimate estimate;
            found->mReverb = fromPlace(place, strength, mOutdoors, &estimate);
            if (logEnabled())
                Log(Debug::Info) << "Acoustics: probe at " << source.x() << "," << source.y() << "," << source.z()
                                 << (found->mValid ? "" : " (buried)") << " first rays " << place.mStatistics.mFirstRays
                                 << " close " << close << "/" << firsts << " free path " << estimate.mFreePath
                                 << " m escape " << estimate.mEscape << " decay " << found->mReverb.mDecayTime
                                 << " s late " << found->mReverb.mLateGain;
        }
        found->mUnused = 0.0f;
        // a sound inside something says nothing; one behind a pillar is in the listener's room
        if (!found->mValid || unlike(found->mReverb, mReverb) < sAlike)
            return -1;
        return roomOf(static_cast<std::size_t>(found - mProbes.data()));
    }

    int Acoustics::roomOf(std::size_t probe)
    {
        for (std::size_t i = 0; i < sRooms; ++i)
            if (mRoomProbe[i] == static_cast<int>(probe))
                return static_cast<int>(i);
        // a free room, else the one no sound was in longest, if that was a while ago
        int free = -1;
        for (std::size_t i = 0; i < sRooms; ++i)
        {
            if (mRoomProbe[i] < 0)
            {
                free = static_cast<int>(i);
                break;
            }
            if (mRoomQuiet[i] > sRoomRelease && (free < 0 || mRoomQuiet[i] > mRoomQuiet[free]))
                free = static_cast<int>(i);
        }
        if (free >= 0)
        {
            mRoomProbe[free] = static_cast<int>(probe);
            mRoomQuiet[free] = 0.0f;
            mRoomHeard[free] = glm::vec3(0.0f);
            mRoomDirection[free] = glm::vec3(0.0f);
            mRoomSent[free].reset();
            for (Recent& recent : mRecent)
                if (recent.mOcclusion.mRoom == free)
                {
                    recent.mOcclusion.mRoom = -1;
                    recent.mOcclusion.mElsewhere = 0.0f;
                }
            if (logEnabled())
            {
                const Probe& p = mProbes[probe];
                Log(Debug::Info) << "Acoustics: room " << free << " at " << p.mPosition.x() << "," << p.mPosition.y()
                                 << "," << p.mPosition.z() << " decay " << p.mReverb.mDecayTime << " s late "
                                 << p.mReverb.mLateGain << " (listener's " << mReverb.mDecayTime << " s late "
                                 << mReverb.mLateGain << ")";
            }
            return free;
        }
        // every room has sounds: the one most like this
        int nearest = 0;
        float best = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < sRooms; ++i)
        {
            const float difference = unlike(mProbes[mRoomProbe[i]].mReverb, mProbes[probe].mReverb);
            if (difference < best)
            {
                best = difference;
                nearest = static_cast<int>(i);
            }
        }
        return nearest;
    }

    void Acoustics::hearRoom(int room, const glm::vec3& direction, float weight)
    {
        if (room < 0 || room >= static_cast<int>(sRooms) || mRoomProbe[room] < 0)
            return;
        mRoomQuiet[room] = 0.0f;
        mRoomHeard[room] += direction * weight;
    }

    std::optional<Acoustics::RoomUpdate> Acoustics::takeRoomUpdate(std::size_t room)
    {
        if (room >= sRooms || mRoomProbe[room] < 0)
            return std::nullopt;
        if (glm::dot(mRoomHeard[room], mRoomHeard[room]) > 1e-8f)
            mRoomDirection[room] = glm::normalize(mRoomHeard[room]);
        mRoomHeard[room] = glm::vec3(0.0f);
        RoomUpdate update{ mProbes[mRoomProbe[room]].mReverb, mRoomDirection[room] };
        // its first reflections stay round the sound; mostly its tail comes through
        update.mReverb.mReflectionsGain *= 0.5f;
        const std::optional<RoomUpdate>& sent = mRoomSent[room];
        // turned by more than about 8 degrees
        const bool had = sent && glm::dot(sent->mDirection, sent->mDirection) > 0.0f;
        const bool has = glm::dot(update.mDirection, update.mDirection) > 0.0f;
        const bool turned = sent && (had != has || (has && glm::dot(sent->mDirection, update.mDirection) < 0.99f));
        if (sent && !turned && !changed(sent->mReverb, update.mReverb))
            return std::nullopt;
        mRoomSent[room] = update;
        return update;
    }

    Occlusion Acoustics::startOcclusion(
        const glm::vec3& listener, const glm::vec3& source, const MWWorld::ConstPtr& emitter)
    {
        // footsteps, blows and voices come from the same places again and again: a recent result there is a better
        // start than one new estimate of the ways round
        for (const Recent& recent : mRecent)
            if (recent.mAge < sReuseAge && Misc::distance2(recent.mSource, source) < sReuseDistance * sReuseDistance
                && Misc::distance2(recent.mListener, listener) < sReuseDistance * sReuseDistance)
                return recent.mOcclusion;
        bool first = true;
        for (const Recent& recent : mRecent)
            if (recent.mAge < sMergeAge && Misc::distance2(recent.mSource, source) < sReuseDistance * sReuseDistance
                && Misc::distance2(recent.mListener, listener) < sReuseDistance * sReuseDistance)
                first = false;
        return remember(listener, source, occlusion(listener, source, emitter, first));
    }

    Occlusion Acoustics::remember(const glm::vec3& listener, const glm::vec3& source, const Occlusion& occlusion)
    {
        for (Recent& recent : mRecent)
            if (recent.mAge < sMergeAge && Misc::distance2(recent.mSource, source) < sReuseDistance * sReuseDistance
                && Misc::distance2(recent.mListener, listener) < sReuseDistance * sReuseDistance)
            {
                const float count = std::min(recent.mCount, sMergeCount - 1.0f);
                Occlusion& merged = recent.mOcclusion;
                for (std::size_t band = 0; band < 3; ++band)
                    merged.mGain[band] = (merged.mGain[band] * count + occlusion.mGain[band]) / (count + 1.0f);
                if (glm::dot(merged.mDirection, merged.mDirection) > 0.0f
                    && glm::dot(occlusion.mDirection, occlusion.mDirection) > 0.0f)
                    merged.mDirection = glm::normalize(merged.mDirection * count + occlusion.mDirection);
                else if (glm::dot(occlusion.mDirection, occlusion.mDirection) > 0.0f || occlusion.mBlocked == 0.0f)
                    merged.mDirection = occlusion.mDirection;
                merged.mBlocked = occlusion.mBlocked;
                merged.mRoom = occlusion.mRoom;
                merged.mElsewhere = occlusion.mElsewhere;
                recent.mCount = count + 1.0f;
                recent.mAge = 0.0f;
                return merged;
            }
        Recent& slot = *std::max_element(mRecent.begin(), mRecent.end(),
            [](const Recent& a, const Recent& b) { return a.mAge < b.mAge; });
        slot = Recent{ source, listener, occlusion, 0.0f, 1.0f };
        return occlusion;
    }
}
