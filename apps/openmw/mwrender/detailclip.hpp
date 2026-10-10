#ifndef OPENMW_MWRENDER_DETAILCLIP_H
#define OPENMW_MWRENDER_DETAILCLIP_H

#include <osg/ref_ptr>
#include <osg/BoundingSphere>
#include <osg/Referenced>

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
    /// detail distance at which objects end. Nodes carrying a Near callback are clipped in eye space at
    /// the detail distance, the way the projection's far plane clipped them before, and skipped entirely
    /// when they lie beyond it. Only the main scene camera is affected; shadow, reflection and map cameras
    /// render those nodes unchanged. Far callbacks mark the landmark layer, which renders only beyond the
    /// detail distance (the complementary half-space) and only for the main camera, so landmarks continue
    /// seamlessly where the detailed objects end, wherever the detail distance currently is.
    class DetailClip : public osg::Referenced
    {
    public:
        enum class Side
        {
            Near,
            Far,
        };

        DetailClip();

        /// Positions the clip plane; must be attached under the scene root.
        osg::Group* getNode() { return mNode; }

        /// @param distance axial distance at which objects end
        /// @param enabled false while the detail distance reaches the far clip
        void set(float distance, bool enabled);

        float getDistance() const { return mDistance.load(std::memory_order_relaxed); }
        bool isEnabled() const { return mEnabled.load(std::memory_order_relaxed); }

        osg::StateSet* getClipStateSet(Side side) { return side == Side::Near ? mClipStateSet : mFarClipStateSet; }

        /// @param distanceCull also skip the node when its bound lies entirely on the other side
        osg::ref_ptr<osg::Callback> createCullCallback(bool distanceCull, Side side = Side::Near);

        /// Culling only, for objects below a node that carries a createCullCallback() callback: skips the
        /// node (or drawable) when its bound lies entirely on the other side, as the far plane culled it before.
        osg::ref_ptr<osg::Callback> createObjectCullCallback(Side side = Side::Near);
        osg::ref_ptr<osg::DrawableCullCallback> createDrawableCullCallback(Side side = Side::Near);

        /// @return true when a bound, given in the coordinates of the current modelview, lies entirely on the
        /// other side of the detail distance for this camera.
        bool isOutside(osgUtil::CullVisitor& cv, const osg::BoundingSphere& bound, Side side) const;

        static bool isMainCamera(osgUtil::CullVisitor& cv);

    private:
        osg::ref_ptr<osg::Group> mNode;
        osg::ref_ptr<osg::ClipPlane> mClipPlane;
        osg::ref_ptr<osg::ClipPlane> mFarClipPlane;
        osg::ref_ptr<osg::StateSet> mClipStateSet;
        osg::ref_ptr<osg::StateSet> mFarClipStateSet;
        std::atomic<float> mDistance;
        std::atomic<bool> mEnabled;
    };
}

#endif
