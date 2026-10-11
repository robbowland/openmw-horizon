#ifndef OPENMW_MWRENDER_MAINCAMERAHIDE_H
#define OPENMW_MWRENDER_MAINCAMERAHIDE_H

#include <osgUtil/CullVisitor>

#include <components/sceneutil/nodecallback.hpp>

#include "detailclip.hpp"

#include <atomic>

namespace MWRender
{
    /// Skips its node in the main scene camera while hidden; shadow, reflection and other cameras still draw it.
    class MainCameraHide : public SceneUtil::NodeCallback<MainCameraHide, osg::Node*, osgUtil::CullVisitor*>
    {
    public:
        void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
        {
            if (mHidden.load(std::memory_order_relaxed) && DetailClip::isMainCamera(*cv))
                return;
            traverse(node, cv);
        }

        void setHidden(bool hidden) { mHidden.store(hidden, std::memory_order_relaxed); }

    private:
        std::atomic<bool> mHidden{ false };
    };
}

#endif
