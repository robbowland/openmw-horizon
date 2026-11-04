#ifndef OPENMW_MWRENDER_WINDOWLIGHTS_H
#define OPENMW_MWRENDER_WINDOWLIGHTS_H

#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include <osg/BoundingBox>
#include <osg/Vec3f>

#include <components/esm/refid.hpp>

namespace osg
{
    class Group;
    class Node;
}

namespace MWRender
{
    /// Daylight through interior windows ([Shaders] window light), after Glow in the Dahrk's MWSE interior lights: a
    /// light at each window of a mesh with a NightDaySwitch (its AttachLight node, else a quarter of the way from the
    /// object's centre towards the glass of its interior-day child), coloured each frame by the weather outside, and
    /// the window's lit glass and rays tinted to match.
    namespace WindowLights
    {
        /// This frame's daylight: the outside sun colour, the dimmer (the weather's brightness times the dawn and dusk
        /// ramp, 0 at night) and the setting's strength. The lights shine sun * dimmer * strength and are off while
        /// that is black; the glass and rays take the sun colour and the dimmer. Set by WeatherManager while indoors.
        void setDaylight(const osg::Vec3f& sun, float dimmer, float strength);

        /// Adds a window light to an interior object whose mesh has a NightDaySwitch with an interior-day child; the
        /// label names the object in the log. Of objects at the same place (a script's copy of a window) only one
        /// light shines.
        void addWindowLight(osg::Group* objectRoot, const osg::Vec3f& position, std::string_view label);

        struct WindowSchedule;

        /// When an exterior window is lit at night ([Game] window bedtimes), by who is in its building: the interior
        /// behind the nearest door. Nobody: dark; a temple, a fort or a watch house with its guards: all night; a
        /// tavern: until 1:00-2:30; a guild hall or an office: 23:00-0:30; a shop: 21:30-23:00; a home: its household's
        /// bedtime, 21:00-1:00 (one in ten up all night), and some rise before dawn. Each window a little apart (its
        /// room). Until its building is known (see update()), the window's own bedtime from its place. Always lit
        /// without bedtimes.
        class NightHours
        {
        public:
            NightHours() = default;
            explicit NightHours(std::shared_ptr<WindowSchedule> schedule);

            bool lit(float hour) const;
            /// For the log: when it goes dark (hours past noon, 48: never), as known now.
            float bedtime() const;

        private:
            std::shared_ptr<WindowSchedule> mSchedule;
        };

        /// A window's own hours from its place (bedtime, rising; hours past noon, 48 never), as before its building is
        /// known; never dark without bedtimes.
        std::pair<float, float> placeHours(const osg::Vec3f& position);

        /// The hours of an exterior window at this place.
        NightHours nightHours(const osg::Vec3f& position, ESM::RefId worldspace);

        /// Once a frame: links a waiting window to its building, or counts the people of a building (each building
        /// again every game hour), one at a time.
        void update();

        /// Adds night lights to an exterior object whose mesh has a NightDaySwitch ([Shaders] night window light): a
        /// warm light a little outside each group of the panes of its night child that glow and are not shuttered, on
        /// at night while the window is lit and within reach of the camera.
        void addNightWindowLights(osg::Group* objectRoot, std::string_view label, const NightHours& hours);

        /// An object's lit window panes at night, in its own frame: its night child's glowing panes not behind a
        /// shutter, grouped (panes within 300 units together, the groups with the most panes first), and the colour of
        /// their lit glass (its textures at full brightness).
        struct NightPanes
        {
            osg::BoundingBox mObject;
            std::vector<osg::BoundingBox> mGroups;
            osg::Vec3f mColour;
            int mPanes = 0;
            int mShuttered = 0;
            int mUnlitShapes = 0;
            float mBrightest = 0.f;
        };
        NightPanes findNightPanes(osg::Node& objectRoot);

        /// The name of the night window lights' sources (lamp shadows leave them out).
        constexpr std::string_view sNightWindowLightName = "NightWindowLight";
    }
}

#endif
