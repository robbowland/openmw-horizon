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

        bool active(const DetailClip& clip, osgUtil::CullVisitor& cv)
        {
            return clip.isEnabled() && DetailClip::isMainCamera(cv);
        }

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
                if (active(*mClip, *cv))
                    traverse(node, cv);
            }

        private:
            const DetailClip* mClip; // owns the node carrying this callback
        };

        class ClipCallback : public SceneUtil::NodeCallback<ClipCallback, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            ClipCallback(DetailClip* clip, bool distanceCull)
                : mClip(clip)
                , mDistanceCull(distanceCull)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                if (!active(*mClip, *cv))
                {
                    traverse(node, cv);
                    return;
                }
                if (mDistanceCull && mClip->isBeyond(*cv, node->getBound()))
                    return;
                cv->pushStateSet(mClip->getClipStateSet());
                traverse(node, cv);
                cv->popStateSet();
            }

        private:
            osg::ref_ptr<DetailClip> mClip;
            bool mDistanceCull;
        };

        class ObjectCullCallback
            : public SceneUtil::NodeCallback<ObjectCullCallback, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            explicit ObjectCullCallback(DetailClip* clip)
                : mClip(clip)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                if (active(*mClip, *cv) && mClip->isBeyond(*cv, localBound(*node)))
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
        };

        class DrawableCullCallback : public osg::DrawableCullCallback
        {
        public:
            explicit DrawableCullCallback(DetailClip* clip)
                : mClip(clip)
            {
            }

            bool cull(osg::NodeVisitor* nv, osg::Drawable* drawable, osg::RenderInfo*) const override
            {
                osgUtil::CullVisitor* cv = nv->asCullVisitor();
                return cv && active(*mClip, *cv) && mClip->isBeyond(*cv, drawable->getBound());
            }

        private:
            osg::ref_ptr<DetailClip> mClip;
        };
    }

    DetailClip::DetailClip()
        : mNode(new osg::Group)
        , mClipPlane(new osg::ClipPlane(sClipPlaneIndex, 0.0, 0.0, 1.0, 0.0))
        , mClipStateSet(new osg::StateSet)
        , mDistance(0.f)
        , mEnabled(false)
    {
        mClipPlane->setDataVariance(osg::Object::DYNAMIC);

        // An absolute reference frame specifies the plane in eye space, where the shaders' gl_ClipVertex lives.
        osg::ref_ptr<osg::ClipNode> clipNode = new osg::ClipNode;
        clipNode->setReferenceFrame(osg::ClipNode::ABSOLUTE_RF);
        clipNode->addClipPlane(mClipPlane);
        clipNode->setCullingActive(false);

        mNode->setName("Detail Clip");
        mNode->setCullingActive(false);
        mNode->addCullCallback(new MainCameraOnlyCallback(this));
        mNode->addChild(clipNode);

        mClipStateSet->setMode(GL_CLIP_PLANE0 + sClipPlaneIndex, osg::StateAttribute::ON);
    }

    void DetailClip::set(float distance, bool enabled)
    {
        // Keep eye-space points with z >= -distance.
        mClipPlane->setClipPlane(0.0, 0.0, 1.0, distance);
        mDistance.store(distance, std::memory_order_relaxed);
        mEnabled.store(enabled, std::memory_order_relaxed);
    }

    osg::ref_ptr<osg::Callback> DetailClip::createCullCallback(bool distanceCull)
    {
        return new ClipCallback(this, distanceCull);
    }

    osg::ref_ptr<osg::Callback> DetailClip::createObjectCullCallback()
    {
        return new ObjectCullCallback(this);
    }

    osg::ref_ptr<osg::DrawableCullCallback> DetailClip::createDrawableCullCallback()
    {
        return new DrawableCullCallback(this);
    }

    bool DetailClip::isBeyond(osgUtil::CullVisitor& cv, const osg::BoundingSphere& bound) const
    {
        if (!bound.valid())
            return false;
        // Eye-space depth of the bound's centre: the far plane's test, not a radial one.
        const float depth = -(bound.center() * *cv.getModelViewMatrix()).z();
        return depth - bound.radius() > getDistance();
    }

    bool DetailClip::isMainCamera(osgUtil::CullVisitor& cv)
    {
        const osg::Camera* camera = cv.getCurrentCamera();
        return camera != nullptr && camera->getName() == Constants::SceneCamera;
    }
}
