#include "transparentpass.hpp"

#include <chrono>
#include <cstdlib>
#include <set>
#include <sstream>

#include "water.hpp"

#include <osg/AlphaFunc>
#include <osg/BlendFunc>
#include <osg/Geometry>
#include <osg/Texture2D>
#include <osg/Texture2DArray>
#include <osg/UserDataContainer>

#include <osgUtil/RenderStage>

#include <components/debug/debuglog.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/material.hpp>
#include <components/shader/shadermanager.hpp>
#include <components/stereo/multiview.hpp>
#include <components/stereo/stereomanager.hpp>

#include "vismask.hpp"

namespace MWRender
{
    namespace
    {
        // QA only (OPENMW_POSTPASS_SLOW_LOG=1): names post-pass draws that take over a millisecond on the CPU, once per
        // drawable, with the state they draw with.
        void logSlowLeaf(const osgUtil::RenderLeaf& leaf, const osgUtil::RenderLeaf* previous,
            std::chrono::steady_clock::duration took)
        {
            static std::set<const osg::Drawable*> logged;
            const auto ms = std::chrono::duration<double, std::milli>(took).count();
            const osg::Drawable* drawable = leaf._drawable.get();
            if (ms < 1.0 || logged.size() > 200 || !logged.insert(drawable).second)
                return;
            std::ostringstream out;
            out << "POSTPASS_SLOW " << ms << "ms drawable=" << drawable->getName() << " class=" << drawable->className();
            for (const osg::Node* node = drawable->getNumParents() ? drawable->getParent(0) : nullptr; node != nullptr;
                 node = node->getNumParents() ? node->getParent(0) : nullptr)
            {
                out << " < " << node->className() << ":" << node->getName();
                if (node->getUserDataContainer())
                    for (unsigned int i = 0; i < node->getUserDataContainer()->getNumUserObjects(); ++i)
                        out << "{" << node->getUserDataContainer()->getUserObject(i)->className() << "}";
            }
            if (const auto* geometry = drawable->asGeometry())
            {
                out << " attribs=";
                for (unsigned int i = 0; i < geometry->getNumVertexAttribArrays(); ++i)
                    if (const osg::Array* array = geometry->getVertexAttribArray(i))
                        out << i << ":" << array->className() << "/" << array->getNumElements() << " ";
                out << "texcoords=" << geometry->getNumTexCoordArrays() << " verts="
                    << (geometry->getVertexArray() ? geometry->getVertexArray()->getNumElements() : 0);
            }
            for (const osgUtil::StateGraph* graph = leaf._parent; graph != nullptr; graph = graph->_parent)
            {
                const osg::StateSet* ss = graph->getStateSet();
                if (ss == nullptr)
                    continue;
                out << " | ss";
                for (const auto& [name, uniform] : ss->getUniformList())
                    out << " u:" << name;
                for (unsigned int unit = 0; unit < ss->getTextureAttributeList().size(); ++unit)
                    if (const osg::StateAttribute* texture = ss->getTextureAttribute(unit, osg::StateAttribute::TEXTURE))
                        out << " t" << unit << ":" << texture->className() << ":" << texture->getName();
                for (const auto& [type, attribute] : ss->getAttributeList())
                    out << " a:" << attribute.first->className();
            }
            out << " previous=" << (previous && previous->_drawable ? previous->_drawable->getName() : std::string("-"));
            Log(Debug::Info) << out.str();
        }
    }

    TransparentDepthBinCallback::TransparentDepthBinCallback(
        Shader::ShaderManager& shaderManager, bool postPass, bool waterDepthPostpass)
        : mStateSet(new osg::StateSet)
        , mPostPass(postPass)
        , mWaterDepthPostpass(waterDepthPostpass)
    {
        osg::ref_ptr<osg::Image> image = new osg::Image;
        image->allocateImage(1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE);
        image->setColor(osg::Vec4(1, 1, 1, 1), 0, 0);

        osg::ref_ptr<osg::Texture2D> dummyTexture = new osg::Texture2D(image);
        dummyTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        dummyTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);

        constexpr osg::StateAttribute::OverrideValue modeOff = osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE;
        constexpr osg::StateAttribute::OverrideValue modeOn = osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE;

        mStateSet->setTextureAttribute(0, dummyTexture);

        Shader::ShaderManager::DefineMap defines;
        Stereo::shaderStereoDefines(defines);

        mStateSet->setAttributeAndModes(new osg::BlendFunc, modeOff);
        mStateSet->setAttributeAndModes(shaderManager.getProgram("depthclipped", defines), modeOn);
        mStateSet->addUniform(new osg::Uniform("skinned", false));
        mStateSet->setAttributeAndModes(new SceneUtil::AutoDepth, modeOn);
    }

    void TransparentDepthBinCallback::releaseGLObjects(osg::State* state) const
    {
        for (std::size_t frameId = 0; frameId < mFbo.size(); ++frameId)
        {
            osg::releaseGLObjects(mFbo[frameId], state);
            osg::releaseGLObjects(mMsaaFbo[frameId], state);
            osg::releaseGLObjects(mOpaqueFbo[frameId], state);
            if (mMultiviewResolve[frameId])
                mMultiviewResolve[frameId]->releaseGLObjects(state);
        }
        osg::releaseGLObjects(mStateSet, state);
    }

    void TransparentDepthBinCallback::drawImplementation(
        osgUtil::RenderBin* bin, osg::RenderInfo& renderInfo, osgUtil::RenderLeaf*& previous)
    {
        osg::State& state = *renderInfo.getState();

        bool validFbo = false;
        unsigned int frameId = state.getFrameStamp()->getFrameNumber() % 2;

        const auto& fbo = mFbo[frameId];
        const auto& msaaFbo = mMsaaFbo[frameId];
        const auto& opaqueFbo = mOpaqueFbo[frameId];

        if (bin->getStage()->getMultisampleResolveFramebufferObject()
            && bin->getStage()->getMultisampleResolveFramebufferObject() == fbo)
            validFbo = true;
        else if (bin->getStage()->getFrameBufferObject()
            && (bin->getStage()->getFrameBufferObject() == fbo || bin->getStage()->getFrameBufferObject() == msaaFbo))
            validFbo = true;

        if (!validFbo)
        {
            bin->drawImplementation(renderInfo, previous);
            return;
        }

        msaaFbo ? msaaFbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER)
                : fbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER);

        // draws scene into primary attachments
        bin->drawImplementation(renderInfo, previous);

        if (!mPostPass)
            return;

        opaqueFbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER);

        // draw transparent post-pass to populate a postprocess friendly depth texture with alpha-clipped geometry

        unsigned int numToPop = previous ? osgUtil::StateGraph::numToPop(previous->_parent) : 0;
        if (numToPop > 1)
            numToPop--;
        unsigned int insertStateSetPosition = state.getStateSetStackSize() - numToPop;

        state.insertStateSet(insertStateSetPosition, mStateSet);
        for (auto rit = bin->getRenderLeafList().begin(); rit != bin->getRenderLeafList().end(); rit++)
        {
            osgUtil::RenderLeaf* rl = *rit;
            const osg::StateSet* ss = rl->_parent->getStateSet();

            if (rl->_drawable->getNodeMask() == Mask_ParticleSystem)
                continue;

            // The water shader has already consumed opaque depth. Legacy effects
            // may now receive the visible surface instead of the submerged terrain.
            if (!mWaterDepthPostpass && mWater && rl->_drawable.get() == mWater->getDrawable())
                continue;

            if (ss->getAttribute(osg::StateAttribute::MATERIAL))
            {
                const SceneUtil::Material* mat
                    = static_cast<const SceneUtil::Material*>(ss->getAttribute(osg::StateAttribute::MATERIAL));
                if (mat->getDiffuse().a() < 0.5)
                    continue;
            }

            static const bool slowLog = std::getenv("OPENMW_POSTPASS_SLOW_LOG") != nullptr;
            const auto renderStart = slowLog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
            rl->render(renderInfo, previous);
            if (slowLog)
                logSlowLeaf(*rl, previous, std::chrono::steady_clock::now() - renderStart);
            previous = rl;
        }
        state.removeStateSet(insertStateSetPosition);

        msaaFbo ? msaaFbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER)
                : fbo->apply(state, osg::FrameBufferObject::DRAW_FRAMEBUFFER);
        state.checkGLErrors("after TransparentDepthBinCallback::drawImplementation");
    }
}
