#ifndef OPENMW_MWRENDER_WINDOWLIGHTS_H
#define OPENMW_MWRENDER_WINDOWLIGHTS_H

#include <string_view>

#include <osg/Vec3f>
#include <osg/Vec4f>

namespace osg
{
    class Group;
}

namespace MWRender
{
    /// Daylight through interior windows ([Shaders] window light), after Glow in the Dahrk's MWSE interior lights: a
    /// light at each window of a mesh with a NightDaySwitch (its AttachLight node, else a quarter of the way from the
    /// object's centre towards the glass of its interior-day child), coloured each frame by the weather outside.
    namespace WindowLights
    {
        /// The colour of every window light this frame (the outside sun colour, the weather's brightness, the dawn and
        /// dusk ramp and the setting); a light is off while it is black. Set by WeatherManager while indoors.
        void setDaylight(const osg::Vec4f& colour);

        /// Adds a window light to an interior object whose mesh has a NightDaySwitch with an interior-day child; the
        /// label names the object in the log. Of objects at the same place (a script's copy of a window) only one
        /// light shines.
        void addWindowLight(osg::Group* objectRoot, const osg::Vec3f& position, std::string_view label);
    }
}

#endif
