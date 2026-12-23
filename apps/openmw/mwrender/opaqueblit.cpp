#include "opaqueblit.hpp"

#include <osgUtil/RenderStage>

#include <components/stereo/multiview.hpp>
#include <components/stereo/stereomanager.hpp>

#include "renderbin.hpp"
#include "waterawaretransparentbin.hpp"

namespace
{
    /// The buffers of the opaque scene's copy that the transparent objects read before they copy the scene again.
    GLbitfield findBuffersRead(const osgUtil::RenderBin& bin)
    {
        const osgUtil::RenderBin::RenderBinList& bins = bin.getStage()->getRenderBinList();
        const auto transparent = bins.find(MWRender::RenderBin_DepthSorted);
        if (transparent != bins.end())
            if (const auto* waterAware
                = dynamic_cast<const MWRender::WaterAwareTransparentBin*>(transparent->second.get()))
                return waterAware->getBuffersReadBeforeWaterCopy();
        return ~GLbitfield(0);
    }
}

namespace MWRender
{
    void OpaqueColorBinCallback::drawImplementation(
        osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, osgUtil::RenderLeaf*& previous)
    {
        const GLbitfield buffers
            = bin->getBinNum() == RenderBin_OpaqueResolve ? findBuffersRead(*bin) : ~GLbitfield(0);
        if (buffers != 0)
            resolve(bin, renderInfo, buffers);
        bin->drawImplementation(renderInfo, previous);
    }

    void OpaqueColorBinCallback::releaseGLObjects(osg::State* state) const
    {
        for (std::size_t frameId = 0; frameId < mMultiviewResolve.size(); ++frameId)
        {
            osg::releaseGLObjects(mFbo[frameId], state);
            osg::releaseGLObjects(mMsaaFbo[frameId], state);
            osg::releaseGLObjects(mOpaqueFbo[frameId], state);
            if (mMultiviewResolve[frameId])
                mMultiviewResolve[frameId]->releaseGLObjects(state);
        }
    }

    void OpaqueColorBinCallback::resolve(osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, GLbitfield buffers)
    {
        osg::State& state = *renderInfo.getState();
        osg::GLExtensions* ext = state.get<osg::GLExtensions>();
        const unsigned int frameId = state.getFrameStamp()->getFrameNumber() % 2;
        const auto& fbo = mFbo[frameId];
        const auto& msaaFbo = mMsaaFbo[frameId];
        const auto& opaqueFbo = mOpaqueFbo[frameId];

        if (!bin->getStage()->getFrameBufferObject()
            || (bin->getStage()->getFrameBufferObject() != fbo && bin->getStage()->getFrameBufferObject() != msaaFbo))
            return;

        const osg::Texture* colorTex
            = opaqueFbo->getAttachment(osg::FrameBufferObject::BufferComponent::COLOR_BUFFER0).getTexture();
        if (Stereo::getMultiview())
        {
            if (!mMultiviewResolve[frameId])
                mMultiviewResolve[frameId] = std::make_unique<Stereo::MultiviewFramebufferResolve>(
                    msaaFbo ? msaaFbo : fbo, opaqueFbo, mMask);
            else
            {
                mMultiviewResolve[frameId]->setResolveFbo(opaqueFbo);
                mMultiviewResolve[frameId]->setMsaaFbo(msaaFbo ? msaaFbo : fbo);
            }
            mMultiviewResolve[frameId]->resolveImplementation(state);
        }
        else
        {
            (msaaFbo ? msaaFbo : fbo)->apply(state, osg::FrameBufferObject::READ_FRAMEBUFFER);
            opaqueFbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER);
            glReadBuffer(GL_COLOR_ATTACHMENT0_EXT);
            ext->glBlitFramebuffer(0, 0, colorTex->getTextureWidth(), colorTex->getTextureHeight(), 0, 0,
                colorTex->getTextureWidth(), colorTex->getTextureHeight(), mMask & buffers, GL_NEAREST);
        }

        (msaaFbo ? msaaFbo : fbo)->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER);
    }
}
