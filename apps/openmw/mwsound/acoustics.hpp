#ifndef GAME_SOUND_ACOUSTICS_H
#define GAME_SOUND_ACOUSTICS_H

#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include <components/esm/refid.hpp>

#include <glm/vec3.hpp>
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
    /// sound is heard from the energy-weighted direction of those surfaces, and loses treble by how sharply it bends
    /// round the edge (Steam Audio's deviation model, after the Uniform Theory of Diffraction). A sound in another room reverberates in
    /// that room, as EAX 4's multiple environments rendered the rooms next to the listener's: rays from about where it
    /// is (a probe, kept for other sounds nearby) give that room's reverb the same way, and the room's sound is panned
    /// towards where its sounds are heard from (EAX's reverb panning). A sound seen in another room (a hall through a
    /// door) rings there too, by the share of the surfaces round it that the listener does not see (Sound Physics
    /// Remastered's shared airspace).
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

        /// Whether the listener jumped since the last update (a door, a teleport, the start).
        bool isElsewhere(const glm::vec3& listener) const;

        /// Traces the next segments and eases the reverb towards what they give. A jump of the listener (a door, a
        /// teleport) forgets the old place, traces a burst and takes the new reverb without easing.
        void update(const glm::vec3& listener, float duration);

        /// Whether the listener is outdoors (an exterior or quasi-exterior cell): echoes under open sky are kept to
        /// [Sound] outdoor reverb of their level.
        void setOutdoors(bool outdoors) { mOutdoors = outdoors; }

        /// How much of the sky overhead the listener sees (the share of its rays more than 45 degrees above level that
        /// escape): 1 in the open, 0 under an awning or a roof. 1 before any are traced.
        float sky() const;
        /// How sheltered the listener is from the weather all round: covered overhead and closed in at the sides
        /// ((1 - sky) x the share of the rays round it, 10 below to 20 above level, that hit something). 0 in the open
        /// and under a small awning's open sides, more under a bridge, most in an arcade.
        float shelter() const;

        /// The reverb to send to the output when it changed enough since the last one sent.
        std::optional<EnvironmentReverb> takeReverbUpdate();

        /// What of a sound reaches the listener (see Occlusion). The emitter's own collision does not count; sounds of
        /// actors are aimed at their middle, not their feet. A blocked sound traces its paths round, which costs about
        /// 65 rays (twice that for the first test from a place).
        Occlusion occlusion(const glm::vec3& listener, const glm::vec3& source, const MWWorld::ConstPtr& emitter,
            bool first = false);
        /// The occlusion of a new sound: a recent test's from about the same place, else a new test (remembered).
        Occlusion startOcclusion(const glm::vec3& listener, const glm::vec3& source, const MWWorld::ConstPtr& emitter);
        /// Keeps a test's result for new sounds from about the same place, merged with the recent tests there; returns
        /// what is kept.
        Occlusion remember(const glm::vec3& listener, const glm::vec3& source, const Occlusion& occlusion);

        /// A playing sound reverberates in a room (an Occlusion's mRoom), heard from a direction (unit, from the
        /// listener) with a weight; keeps the room and gives it its direction.
        void hearRoom(int room, const glm::vec3& direction, float weight);
        struct RoomUpdate
        {
            EnvironmentReverb mReverb;
            glm::vec3 mDirection;
        };
        /// The reverb and direction of a room to send to the output when they changed enough since the last sent.
        std::optional<RoomUpdate> takeRoomUpdate(std::size_t room);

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
            double mFirstUp = 0.0; // of those, the ones more than 45 degrees above level, and of them the escapes
            double mFirstUpEscapes = 0.0;
            double mFirstSide = 0.0; // and those from 10 below to 20 above level (round, not the cover's edges)
            double mFirstSideEscapes = 0.0;
            double mFirstLength = 0.0;
            double mFirstWalls = 0.0; // of those, the ones that hit something not below the listener
            double mReflections = 0.0; // every hit, with the absorption of what it hit
            double mAbsorbedLow = 0.0;
            double mAbsorbedMid = 0.0;
            double mAbsorbedHigh = 0.0;
            double mBuilt = 0.0;
            void fade(double factor);
        };

        // what paths from one place have found, and the path being traced
        struct Place
        {
            Statistics mStatistics;
            // distances of the latest first reflections, for the reflections' delay
            std::array<float, 32> mFirstDistances{};
            std::size_t mFirstCount = 0;
            // and of the latest ones off walls and ceilings (not the ground below), for the reflections' delay
            std::array<float, 32> mWallDistances{};
            std::size_t mWallCount = 0;
            bool mPathActive = false;
            osg::Vec3f mPathOrigin;
            osg::Vec3f mPathDirection;
            int mPathOrder = 0;
            int mMaxOrder = 12; // reflections a path may have before a new one leaves
            std::size_t mNextPrimary = 0;
        };
        // what an estimate was made of, for the log
        struct Estimate
        {
            float mFreePath = 0.0f;
            float mEscape = 0.0f;
            float mOpenness = 0.0f;
            float mAbsorption = 0.0f;
            float mWalled = 0.0f;
        };
        // a place sounds were heard from, and the room it is in
        struct Probe
        {
            osg::Vec3f mPosition;
            Place mPlace;
            bool mMade = false;
            bool mValid = false;
            float mUnused = 0.0f; // seconds since a sound was in it
            EnvironmentReverb mReverb;
        };

        // traces the next segment of a path from origin; with objects to ignore (a probe's: the sound's own), a path
        // that hits something at once is dropped
        void step(Place& place, const osg::Vec3f& origin, const std::vector<MWWorld::ConstPtr>* ignore = nullptr);
        // a direction leaving a surface diffusely (Lambertian: cosine-weighted about its normal)
        osg::Vec3f diffuse(const osg::Vec3f& normal);
        // the energy (relative to the sound unblocked) that comes round from the sound to the listener by surfaces
        // the listener sees, in three bands, and the sum of their directions weighted by it
        void tracePaths(const osg::Vec3f& listener, const osg::Vec3f& source, float distance,
            const std::vector<MWWorld::ConstPtr>& ignore, std::size_t stride, std::array<float, 3>& energy,
            osg::Vec3f& direction);
        const Material& material(const MWWorld::Ptr& hit);
        static EnvironmentReverb fromPlace(
            const Place& place, float strength, bool outdoors, Estimate* estimate = nullptr);
        // the room a sound there is in (an output room), -1 for the listener's (or none found)
        int roomFor(const osg::Vec3f& source, const std::vector<MWWorld::ConstPtr>& ignore);
        // how far the way round (a unit vector from the listener) bends at its edge, radians
        float bend(const osg::Vec3f& listener, const osg::Vec3f& source, const osg::Vec3f& way,
            const std::vector<MWWorld::ConstPtr>& ignore);
        // of the surfaces round a sound, the share the listener sees
        float sharedShare(
            const osg::Vec3f& listener, const osg::Vec3f& source, const std::vector<MWWorld::ConstPtr>& ignore);
        int roomOf(std::size_t probe);
        float random();

        std::array<osg::Vec3f, sPrimaryCount> mDirections;
        std::uint32_t mRandom = 0x9e3779b9u;
        std::unordered_map<ESM::RefId, const Material*> mMaterials;

        struct Recent
        {
            glm::vec3 mSource{ 0.0f };
            glm::vec3 mListener{ 0.0f };
            Occlusion mOcclusion;
            float mAge = 1e9f; // since the last test
            float mCount = 0.0f; // tests merged
        };
        std::array<Recent, 32> mRecent;

        Place mListener;

        std::array<Probe, 48> mProbes;
        // the probe in each output room, -1 for none; seconds since a sound was in it; its direction (summed), and
        // what was last sent
        std::array<int, sRooms> mRoomProbe;
        std::array<float, sRooms> mRoomQuiet;
        std::array<glm::vec3, sRooms> mRoomHeard{};
        std::array<glm::vec3, sRooms> mRoomDirection{};
        std::array<std::optional<RoomUpdate>, sRooms> mRoomSent;

        bool mHaveListener = false;
        bool mOutdoors = false;
        osg::Vec3f mLastListener;
        EnvironmentReverb mTarget;
        EnvironmentReverb mReverb;
        std::optional<EnvironmentReverb> mSent;
        bool mJumped = false;
        float mLogTimer = 0.0f;
        Estimate mEstimate;
    };
}

#endif
