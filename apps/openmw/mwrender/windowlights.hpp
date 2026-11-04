#ifndef OPENMW_MWRENDER_WINDOWLIGHTS_H
#define OPENMW_MWRENDER_WINDOWLIGHTS_H

#include <string_view>

#include <osg/Vec3f>

namespace osg
{
    class Group;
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

        /// Adds night lights to an exterior object whose mesh has a NightDaySwitch ([Shaders] night window light): a
        /// warm light a little outside each group of the panes of its night child, on at night within reach of the
        /// camera.
        void addNightWindowLights(osg::Group* objectRoot, std::string_view label);

        /// The name of the night window lights' sources (lamp shadows leave them out).
        constexpr std::string_view sNightWindowLightName = "NightWindowLight";
    }
}

#endif
