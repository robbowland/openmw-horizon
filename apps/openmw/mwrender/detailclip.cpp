#include "detailclip.hpp"

#include <osg/ClipNode>
#include <osg/ClipPlane>
#include <osgUtil/CullVisitor>

#include <components/misc/constants.hpp>
#include <components/sceneutil/nodecallback.hpp>

namespace MWRender
{
    namespace
    {
        // Plane 1 belongs to WaterAwareTransparentBin.
        constexpr unsigned int sClipPlaneIndex = 2;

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
            ClipCallback(DetailClip* clip, bool distanceCull)
                : mClip(clip)
                , mDistanceCull(distanceCull)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                if (!mClip->isEnabled() || !DetailClip::isMainCamera(*cv))
                {
                    traverse(node, cv);
                    return;
                }
                if (mDistanceCull)
                {
                    const osg::BoundingSphere& bound = node->getBound();
                    if (bound.valid())
                    {
                        // Eye-space depth of the bound's nearest point: the far plane's test, not a radial one.
                        const float depth = -(bound.center() * *cv->getModelViewMatrix()).z();
                        if (depth - bound.radius() > mClip->getDistance())
                            return;
                    }
                }
                cv->pushStateSet(mClip->getClipStateSet());
                traverse(node, cv);
                cv->popStateSet();
            }

        private:
            osg::ref_ptr<DetailClip> mClip;
            bool mDistanceCull;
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

    bool DetailClip::isMainCamera(osgUtil::CullVisitor& cv)
    {
        const osg::Camera* camera = cv.getCurrentCamera();
        return camera != nullptr && camera->getName() == Constants::SceneCamera;
    }
}
