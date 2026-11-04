#ifndef OPENMW_MWRENDER_DISTANTLIGHTS_H
#define OPENMW_MWRENDER_DISTANTLIGHTS_H

#include <vector>

#include <osg/Vec3f>
#include <osg/ref_ptr>

#include <components/vfs/pathutil.hpp>

namespace osg
{
    class Node;
}

namespace MWRender
{
    /// Distant lights ([Shaders] distant lights): a town at night seen from beyond the loaded cells, where object
    /// paging draws its windows with their night switch frozen on the unlit glass and its lamps not at all (lights are
    /// not paged). Each chunk of the landmark layer (MWRender::ObjectPaging) gets a glow point for each group of lit
    /// window panes (WindowLights::findNightPanes, in the glass's colour) and each lamp with a mesh (its light's
    /// colour), drawn as point sprites: from dusk to dawn, a window until its bedtime (WindowLights::placeHours).
    namespace DistantLights
    {
        struct Point
        {
            osg::Vec3f mPosition; // in the frame of the node the points go into
            osg::Vec3f mColour;
            float mSize = 0.f; // world units across
            float mBedtime = 48.f; // hours past noon of the night's first day; 48 never
            float mRising = 48.f;
        };

        bool enabled();

        /// The glow points of an object's lit window groups, in its own frame; empty for none. Cached by model.
        std::vector<Point> windowPoints(const VFS::Path::Normalized& model, const osg::Node& objectTemplate);

        /// A node drawing these points.
        osg::ref_ptr<osg::Node> createNode(const std::vector<Point>& points);

        /// Once a frame, from the main thread: the game hour.
        void update(float hour);
    }
}

#endif
