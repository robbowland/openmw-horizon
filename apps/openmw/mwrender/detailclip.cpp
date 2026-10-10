#include "detailclip.hpp"

#include <osg/ClipNode>
#include <osg/ClipPlane>
#include <osg/Drawable>
#include <osg/Transform>
#include <osgUtil/CullVisitor>

#include <components/misc/constants.hpp>
#include <components/sceneutil/nodecallback.hpp>

namespace MWRender
{
    namespace
    {
        // Plane 1 belongs to WaterAwareTransparentBin.
        constexpr unsigned int sClipPlaneIndex = 2;
        constexpr unsigned int sFarClipPlaneIndex = 3;

        class MainCameraOnlyCallback
            : public SceneUtil::NodeCallback<MainCameraOnlyCallback, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            explicit MainCameraOnlyCallback(const DetailClip* clip)
                : mClip(clip)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                if (mClip->isEnabled() && DetailClip::isMainCamera(*cv))
                    traverse(node, cv);
            }

        private:
            const DetailClip* mClip; // owns the node carrying this callback
        };

        class ClipCallback : public SceneUtil::NodeCallback<ClipCallback, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            ClipCallback(DetailClip* clip, bool distanceCull, DetailClip::Side side)
                : mClip(clip)
                , mDistanceCull(distanceCull)
                , mSide(side)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                const bool active = mClip->isEnabled() && DetailClip::isMainCamera(*cv);
                if (!active)
                {
                    // The landmark layer only exists beyond the detail distance of the main camera.
                    if (mSide == DetailClip::Side::Near)
                        traverse(node, cv);
                    return;
                }
                if (mDistanceCull && mClip->isOutside(*cv, node->getBound(), mSide))
                    return;
                cv->pushStateSet(mClip->getClipStateSet(mSide));
                traverse(node, cv);
                cv->popStateSet();
            }

        private:
            osg::ref_ptr<DetailClip> mClip;
            bool mDistanceCull;
            DetailClip::Side mSide;
        };

        class ObjectCullCallback
            : public SceneUtil::NodeCallback<ObjectCullCallback, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            ObjectCullCallback(DetailClip* clip, DetailClip::Side side)
                : mClip(clip)
                , mSide(side)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                if (mClip->isEnabled() && DetailClip::isMainCamera(*cv) && mClip->isOutside(*cv, localBound(*node), mSide))
                    return;
                traverse(node, cv);
            }

        private:
            // Callbacks on a transform run after its matrix has been pushed, but getBound() is in the parent's
            // coordinates; the children's bounds are in the coordinates of the current modelview.
            static osg::BoundingSphere localBound(osg::Node& node)
            {
                osg::Group* group = node.asTransform() ? node.asGroup() : nullptr;
                if (group == nullptr)
                    return node.getBound();
                osg::BoundingSphere bound;
                for (unsigned int i = 0; i < group->getNumChildren(); ++i)
                    bound.expandBy(group->getChild(i)->getBound());
                return bound;
            }

            osg::ref_ptr<DetailClip> mClip;
            DetailClip::Side mSide;
        };

        class DrawableCullCallback : public osg::DrawableCullCallback
        {
        public:
            DrawableCullCallback(DetailClip* clip, DetailClip::Side side)
                : mClip(clip)
                , mSide(side)
            {
            }

            bool cull(osg::NodeVisitor* nv, osg::Drawable* drawable, osg::RenderInfo*) const override
            {
                osgUtil::CullVisitor* cv = nv->asCullVisitor();
                return cv && mClip->isEnabled() && DetailClip::isMainCamera(*cv)
                    && mClip->isOutside(*cv, drawable->getBound(), mSide);
            }

        private:
            osg::ref_ptr<DetailClip> mClip;
            DetailClip::Side mSide;
        };
    }

    DetailClip::DetailClip()
        : mNode(new osg::Group)
        , mClipPlane(new osg::ClipPlane(sClipPlaneIndex, 0.0, 0.0, 1.0, 0.0))
        , mFarClipPlane(new osg::ClipPlane(sFarClipPlaneIndex, 0.0, 0.0, -1.0, 0.0))
        , mClipStateSet(new osg::StateSet)
        , mFarClipStateSet(new osg::StateSet)
        , mDistance(0.f)
        , mEnabled(false)
    {
        mClipPlane->setDataVariance(osg::Object::DYNAMIC);
        mFarClipPlane->setDataVariance(osg::Object::DYNAMIC);

        // An absolute reference frame specifies the plane in eye space, where the shaders' gl_ClipVertex lives.
        osg::ref_ptr<osg::ClipNode> clipNode = new osg::ClipNode;
        clipNode->setReferenceFrame(osg::ClipNode::ABSOLUTE_RF);
        clipNode->addClipPlane(mClipPlane);
        clipNode->addClipPlane(mFarClipPlane);
        clipNode->setCullingActive(false);

        mNode->setName("Detail Clip");
        mNode->setCullingActive(false);
        mNode->addCullCallback(new MainCameraOnlyCallback(this));
        mNode->addChild(clipNode);

        mClipStateSet->setMode(GL_CLIP_PLANE0 + sClipPlaneIndex, osg::StateAttribute::ON);
        mFarClipStateSet->setMode(GL_CLIP_PLANE0 + sFarClipPlaneIndex, osg::StateAttribute::ON);
    }

    void DetailClip::set(float distance, bool enabled)
    {
        // Near side keeps eye-space points with z >= -distance, the far side those with z <= -distance.
        mClipPlane->setClipPlane(0.0, 0.0, 1.0, distance);
        mFarClipPlane->setClipPlane(0.0, 0.0, -1.0, -distance);
        mDistance.store(distance, std::memory_order_relaxed);
        mEnabled.store(enabled, std::memory_order_relaxed);
    }

    osg::ref_ptr<osg::Callback> DetailClip::createCullCallback(bool distanceCull, Side side)
    {
        return new ClipCallback(this, distanceCull, side);
    }

    osg::ref_ptr<osg::Callback> DetailClip::createObjectCullCallback(Side side)
    {
        return new ObjectCullCallback(this, side);
    }

    osg::ref_ptr<osg::DrawableCullCallback> DetailClip::createDrawableCullCallback(Side side)
    {
        return new DrawableCullCallback(this, side);
    }

    bool DetailClip::isOutside(osgUtil::CullVisitor& cv, const osg::BoundingSphere& bound, Side side) const
    {
        if (!bound.valid())
            return false;
        // Eye-space depth of the bound's centre: the far plane's test, not a radial one.
        const float depth = -(bound.center() * *cv.getModelViewMatrix()).z();
        const float distance = getDistance();
        return side == Side::Near ? depth - bound.radius() > distance : depth + bound.radius() < distance;
    }

    bool DetailClip::isMainCamera(osgUtil::CullVisitor& cv)
    {
        const osg::Camera* camera = cv.getCurrentCamera();
        return camera != nullptr && camera->getName() == Constants::SceneCamera;
    }
}
