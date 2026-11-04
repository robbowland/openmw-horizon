#ifndef GAME_SOUND_ACOUSTICS_H
#define GAME_SOUND_ACOUSTICS_H

#include <array>
#include <cstdint>
#include <optional>

#include <osg/Vec3f>

#include "../mwworld/ptr.hpp"

#include "soundoutput.hpp"

namespace MWSound
{
    /// Hears the space around the listener with physics rays, after Schissler and Manocha's ray-parameterized
    /// reverberation (2018) and Kuttruff's diffuse-field theory: paths leave the listener and bounce diffusely off what
    /// they hit, a fixed number of ray segments each update. Over about a second of paths, the mean free path (the mean
    /// distance between two reflections) and the share of reflections that escape to the open give the decay by
    /// Eyring's formula, and with the distances of the first reflections the rest of the reverb. Occlusion follows
    /// Steam Audio's volumetric test: rays from the listener to points round the sound, the share blocked.
    class Acoustics
    {
    public:
        Acoustics();

        /// Traces the next segments and eases the reverb towards what they give. A jump of the listener (a door, a
        /// teleport) forgets the old place, traces a burst and takes the new reverb without easing.
        void update(const osg::Vec3f& listener, float duration);

        /// The reverb to send to the output when it changed enough since the last one sent.
        std::optional<EnvironmentReverb> takeReverbUpdate();

        /// Share of the way from the listener to the sound that is blocked: 0 in the open, 1 behind a wall.
        /// The emitter's own collision does not count; sounds of actors are aimed at their middle, not their feet.
        float occlusion(const osg::Vec3f& listener, const osg::Vec3f& source, const MWWorld::ConstPtr& emitter) const;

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
            void fade(double factor);
        };

        void step(const osg::Vec3f& listener);
        EnvironmentReverb fromStatistics(float strength) const;
        float random();

        std::array<osg::Vec3f, sPrimaryCount> mDirections;
        std::size_t mNextPrimary = 0;
        bool mPathActive = false;
        osg::Vec3f mPathOrigin;
        osg::Vec3f mPathDirection;
        int mPathOrder = 0;
        std::uint32_t mRandom = 0x9e3779b9u;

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
    };
}

#endif
