#ifndef OPENMW_MWRENDER_OPAQUEBLIT_H
#define OPENMW_MWRENDER_OPAQUEBLIT_H

#include <array>
#include <memory>

#include <osg/FrameBufferObject>
#include <osgUtil/RenderBin>

namespace Stereo
{
    class MultiviewFramebufferResolve;
}

namespace MWRender
{
    class OpaqueColorBinCallback : public osgUtil::RenderBin::DrawCallback
    {
    public:
        void drawImplementation(osgUtil::RenderBin*, osg::RenderInfo&, osgUtil::RenderLeaf*&) override;
        void resolve(osgUtil::RenderBin*, osg::RenderInfo&, GLbitfield buffers = ~GLbitfield(0));

        void releaseGLObjects(osg::State* state) const;

        osg::ref_ptr<osg::FrameBufferObject> mFbo[2];
        osg::ref_ptr<osg::FrameBufferObject> mMsaaFbo[2];
        osg::ref_ptr<osg::FrameBufferObject> mOpaqueFbo[2];
        GLbitfield mMask = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT; // the buffers copied, at most
        std::array<std::unique_ptr<Stereo::MultiviewFramebufferResolve>, 2> mMultiviewResolve;
    };
}

#endif
