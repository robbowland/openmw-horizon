#ifndef OPENMW_MWRENDER_DETAILCLIP_H
#define OPENMW_MWRENDER_DETAILCLIP_H

#include <osg/BoundingSphere>
#include <osg/Referenced>
#include <osg/ref_ptr>

#include <atomic>

namespace osg
{
    class Callback;
    class ClipPlane;
    class DrawableCullCallback;
    class Group;
    class StateSet;
}

namespace osgUtil
{
    class CullVisitor;
}

namespace MWRender
{
    /// Separates the main camera's far clip (the horizon, which terrain and water reach) from the
    /// detail distance at which objects end. Nodes carrying a callback from createCullCallback() are
    /// clipped in eye space at the detail distance, the way the projection's far plane clipped them
    /// before, and skipped entirely when they lie beyond it. Only the main scene camera is affected;
    /// shadow, reflection and map cameras render those nodes unchanged.
    class DetailClip : public osg::Referenced
    {
    public:
        DetailClip();

        /// Positions the clip plane; must be attached under the scene root.
        osg::Group* getNode() { return mNode; }

        /// @param distance axial distance at which objects end
        /// @param enabled false while the detail distance reaches the far clip
        void set(float distance, bool enabled);

        float getDistance() const { return mDistance.load(std::memory_order_relaxed); }
        bool isEnabled() const { return mEnabled.load(std::memory_order_relaxed); }

        osg::StateSet* getClipStateSet() { return mClipStateSet; }

        /// @param distanceCull also skip the node when its bound lies entirely beyond the detail distance
        osg::ref_ptr<osg::Callback> createCullCallback(bool distanceCull);

        /// Culling only, for objects below a node that carries a createCullCallback() callback: skips the
        /// node (or drawable) when its bound lies entirely beyond the detail distance, as the far plane did.
        osg::ref_ptr<osg::Callback> createObjectCullCallback();
        osg::ref_ptr<osg::DrawableCullCallback> createDrawableCullCallback();

        /// @return true when a bound, given in the coordinates of the current modelview, lies entirely beyond
        /// the detail distance.
        bool isBeyond(osgUtil::CullVisitor& cv, const osg::BoundingSphere& bound) const;

        static bool isMainCamera(osgUtil::CullVisitor& cv);

    private:
        osg::ref_ptr<osg::Group> mNode;
        osg::ref_ptr<osg::ClipPlane> mClipPlane;
        osg::ref_ptr<osg::StateSet> mClipStateSet;
        std::atomic<float> mDistance;
        std::atomic<bool> mEnabled;
    };
}

#endif
