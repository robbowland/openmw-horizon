#ifndef OPENMW_COMPONENTS_SCENEUTIL_DRAWNFACESINTERSECTOR_H
#define OPENMW_COMPONENTS_SCENEUTIL_DRAWNFACESINTERSECTOR_H

#include <osgUtil/LineSegmentIntersector>

namespace SceneUtil
{
    /// A line that meets only what is drawn: a culled face lets it through from behind, as the walls of a house do from
    /// inside. The normal of a two-sided face points to the side the line starts on.
    class DrawnFacesIntersector : public osgUtil::LineSegmentIntersector
    {
    public:
        using LineSegmentIntersector::LineSegmentIntersector;

        osgUtil::Intersector* clone(osgUtil::IntersectionVisitor& visitor) override;

        using LineSegmentIntersector::intersect;
        void intersect(osgUtil::IntersectionVisitor& visitor, osg::Drawable* drawable) override;
    };
}

#endif
