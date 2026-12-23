#include "drawnfacesintersector.hpp"

#include <osg/Drawable>
#include <osg/FrontFace>
#include <osgUtil/IntersectionVisitor>

namespace SceneUtil
{
    namespace
    {
        /// Whether a state's value from further down the path replaces the one from above.
        bool replaces(osg::StateAttribute::OverrideValue value, osg::StateAttribute::OverrideValue above)
        {
            return !(above & osg::StateAttribute::OVERRIDE) || value & osg::StateAttribute::PROTECTED;
        }

        struct FaceState
        {
            osg::StateAttribute::GLModeValue mCulling = osg::StateAttribute::OFF;
            osg::StateAttribute::OverrideValue mWindingValue = osg::StateAttribute::ON;
            osg::FrontFace::Mode mWinding = osg::FrontFace::COUNTER_CLOCKWISE;
        };

        FaceState getFaceState(const osg::NodePath& path)
        {
            FaceState result;
            for (const osg::Node* node : path)
            {
                const osg::StateSet* stateSet = node->getStateSet();
                if (stateSet == nullptr)
                    continue;
                const osg::StateAttribute::GLModeValue culling = stateSet->getMode(GL_CULL_FACE);
                if (!(culling & osg::StateAttribute::INHERIT) && replaces(culling, result.mCulling))
                    result.mCulling = culling;
                const osg::StateSet::RefAttributePair* winding = stateSet->getAttributePair(osg::StateAttribute::FRONTFACE);
                if (winding != nullptr && replaces(winding->second, result.mWindingValue))
                {
                    result.mWindingValue = winding->second;
                    result.mWinding = static_cast<const osg::FrontFace&>(*winding->first).getMode();
                }
            }
            return result;
        }

        bool isMirroring(const osg::Matrix& matrix)
        {
            const osg::Vec3d x(matrix(0, 0), matrix(0, 1), matrix(0, 2));
            const osg::Vec3d y(matrix(1, 0), matrix(1, 1), matrix(1, 2));
            const osg::Vec3d z(matrix(2, 0), matrix(2, 1), matrix(2, 2));
            return (x ^ y) * z < 0;
        }
    }

    osgUtil::Intersector* DrawnFacesIntersector::clone(osgUtil::IntersectionVisitor& visitor)
    {
        const osg::Matrix toModel = getTransformation(visitor, getCoordinateFrame());
        osg::ref_ptr<DrawnFacesIntersector> result(
            new DrawnFacesIntersector(MODEL, _start * toModel, _end * toModel, this, getIntersectionLimit()));
        result->setPrecisionHint(getPrecisionHint());
        return result.release();
    }

    void DrawnFacesIntersector::intersect(osgUtil::IntersectionVisitor& visitor, osg::Drawable* drawable)
    {
        const osg::ref_ptr<LineSegmentIntersector> faces(new LineSegmentIntersector(_start, _end));
        faces->setPrecisionHint(getPrecisionHint());
        faces->intersect(visitor, drawable);
        if (!faces->containsIntersections())
            return;

        const FaceState state = getFaceState(visitor.getNodePath());
        const bool culls = state.mCulling & osg::StateAttribute::ON;
        const bool turned = (visitor.getModelMatrix() != nullptr && isMirroring(*visitor.getModelMatrix()))
            != (state.mWinding == osg::FrontFace::CLOCKWISE);
        for (Intersection face : faces->getIntersections())
        {
            const bool away = osg::Vec3d(face.localIntersectionNormal) * (_end - _start) > 0;
            if (culls && away != turned)
                continue;
            if (away)
                face.localIntersectionNormal = -face.localIntersectionNormal;
            insertIntersection(face);
        }
    }
}
