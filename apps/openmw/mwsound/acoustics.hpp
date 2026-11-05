#ifndef GAME_SOUND_ACOUSTICS_H
#define GAME_SOUND_ACOUSTICS_H

#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include <components/esm/refid.hpp>

#include <osg/Vec3f>

#include "../mwworld/ptr.hpp"

#include "sound.hpp"
#include "soundoutput.hpp"

namespace MWSound
{
    /// Hears the space around the listener with physics rays, after Schissler and Manocha's ray-parameterized
    /// reverberation (2018) and Kuttruff's diffuse-field theory: paths leave the listener and bounce diffusely off what
    /// they hit, a fixed number of ray segments each update. Over about a second of paths, the mean free path (the mean
    /// distance between two reflections) and the share of reflections that escape to the open give the decay by
    /// Eyring's formula, and with the distances of the first reflections the rest of the reverb. Each reflection
    /// absorbs by what it hit (Steam Audio's material presets in three bands, the material read from the mesh), so
    /// a Velothi hall rings, a cave less, a bedroom of rugs and drapes hardly at all, and treble and bass fade at their
    /// own rates. Occlusion follows Steam Audio's volumetric test (rays from the listener to points round the sound,
    /// the share blocked) and its transmission (what is blocked passes through the first surface by its material).
    /// What comes round by an opening follows Sound Physics Remastered: rays leave the sound, and each surface they
    /// reach that the listener sees brings some of it round (the diffuse rain of ray-traced room acoustics); the
    /// sound is heard from the energy-weighted direction of those surfaces.
    class Acoustics
    {
    public:
        // absorption of a surface and transmission through it in three bands (Steam Audio: below 800 Hz,
        // 800 Hz-8 kHz, above 8 kHz)
        struct Material
        {
            float mLow;
            float mMid;
            float mHigh;
            bool mBuilt; // made by people (furnished rooms hold more than the collision shows)
            float mThroughLow;
            float mThroughMid;
            float mThroughHigh;
        };

        Acoustics();

        /// Traces the next segments and eases the reverb towards what they give. A jump of the listener (a door, a
        /// teleport) forgets the old place, traces a burst and takes the new reverb without easing.
        void update(const osg::Vec3f& listener, float duration);

        /// The reverb to send to the output when it changed enough since the last one sent.
        std::optional<EnvironmentReverb> takeReverbUpdate();

        /// What of a sound reaches the listener (see Occlusion). The emitter's own collision does not count; sounds of
        /// actors are aimed at their middle, not their feet. A blocked sound traces its paths round, which costs about
        /// 65 rays.
        Occlusion occlusion(const osg::Vec3f& listener, const osg::Vec3f& source, const MWWorld::ConstPtr& emitter);
        /// The occlusion of a new sound: a recent test's from about the same place, else a new test.
        Occlusion startOcclusion(const osg::Vec3f& listener, const osg::Vec3f& source, const MWWorld::ConstPtr& emitter);
        /// Keeps a test's result (a sound's eased target) for new sounds from about the same place.
        void remember(const osg::Vec3f& listener, const osg::Vec3f& source, const Occlusion& occlusion);

        /// OPENMW_ACOUSTICS_LOG: the room each second and each new sound's occlusion
        static bool logging();

    private:
        static constexpr std::size_t sPrimaryCount = 64;

        // sums over the recent paths, fading with time
        struct Statistics
        {
            double mSegments = 0.0; // wall-to-wall segments traced (after the first reflection)
            double mEscapes = 0.0; // of those, the ones that hit nothing
            double mLength = 0.0; // total length of those that hit, metres
            double mFirstRays = 0.0; // rays from the listener
            double mFirstEscapes = 0.0;
            double mFirstLength = 0.0;
            double mReflections = 0.0; // every hit, with the absorption of what it hit
            double mAbsorbedLow = 0.0;
            double mAbsorbedMid = 0.0;
            double mAbsorbedHigh = 0.0;
            double mBuilt = 0.0;
            void fade(double factor);
        };

        void step(const osg::Vec3f& listener);
        // a direction leaving a surface diffusely (Lambertian: cosine-weighted about its normal)
        osg::Vec3f diffuse(const osg::Vec3f& normal);
        // the energy (relative to the sound unblocked) that comes round from the sound to the listener by surfaces
        // the listener sees, in three bands, and the sum of their directions weighted by it
        void tracePaths(const osg::Vec3f& listener, const osg::Vec3f& source, float distance,
            const std::vector<MWWorld::ConstPtr>& ignore, std::array<float, 3>& energy, osg::Vec3f& direction);
        const Material& material(const MWWorld::Ptr& hit);
        EnvironmentReverb fromStatistics(float strength) const;
        float random();

        std::array<osg::Vec3f, sPrimaryCount> mDirections;
        std::size_t mNextPrimary = 0;
        bool mPathActive = false;
        osg::Vec3f mPathOrigin;
        osg::Vec3f mPathDirection;
        int mPathOrder = 0;
        std::uint32_t mRandom = 0x9e3779b9u;
        std::unordered_map<ESM::RefId, const Material*> mMaterials;

        struct Recent
        {
            osg::Vec3f mSource;
            osg::Vec3f mListener;
            Occlusion mOcclusion;
            float mAge = 1e9f;
        };
        std::array<Recent, 32> mRecent;

        Statistics mStatistics;
        // distances of the latest first reflections, for the reflections' delay
        std::array<float, 32> mFirstDistances;
        std::size_t mFirstCount = 0;

        bool mHaveListener = false;
        osg::Vec3f mLastListener;
        EnvironmentReverb mTarget;
        EnvironmentReverb mReverb;
        std::optional<EnvironmentReverb> mSent;
        bool mJumped = false;
        float mLogTimer = 0.0f;
        float mFreePath = 0.0f;
        float mEscape = 0.0f;
        float mOpenness = 0.0f;
        float mAbsorption = 0.0f;
    };
}

#endif
