#ifndef OPENMW_MWRENDER_DISTORTION_H
#define OPENMW_MWRENDER_DISTORTION_H

#include <array>

#include <osgUtil/RenderBin>

namespace osg
{
    class FrameBufferObject;
}

namespace MWRender
{
    class DistortionCallback : public osgUtil::RenderBin::DrawCallback
    {
    public:
        void drawImplementation(
            osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, osgUtil::RenderLeaf*& previous) override;

        void setFBO(const osg::ref_ptr<osg::FrameBufferObject>& fbo, size_t frameId)
        {
            if (mFBO[frameId].get() != fbo.get())
                mClear[frameId] = false;
            mFBO[frameId] = fbo;
        }
        void setOriginalFBO(const osg::ref_ptr<osg::FrameBufferObject>& fbo, size_t frameId)
        {
            mOriginalFBO[frameId] = fbo;
        }

        /// Whether nothing distorts the frame just drawn, so that its texture still holds the clear colour.
        bool isClear(size_t frameId) const { return mClear[frameId]; }

    private:
        std::array<osg::observer_ptr<osg::FrameBufferObject>, 2> mFBO;
        std::array<osg::observer_ptr<osg::FrameBufferObject>, 2> mOriginalFBO;
        std::array<bool, 2> mClear{};
    };
}

#endif
