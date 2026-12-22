#include "perinstanceattributes.hpp"

#include <osg/GLExtensions>
#include <osg/State>

#include <utility>

namespace SceneUtil
{
    PerInstanceAttributesDrawCallback::PerInstanceAttributesDrawCallback(std::vector<unsigned int> attributeIndices)
        : mAttributeIndices(std::move(attributeIndices))
    {
    }

    void PerInstanceAttributesDrawCallback::drawImplementation(
        osg::RenderInfo& renderInfo, const osg::Drawable* drawable) const
    {
        osg::State& state = *renderInfo.getState();
        const osg::GLExtensions* extensions = state.get<osg::GLExtensions>();
        if (!extensions->glVertexAttribDivisor)
        {
            drawable->drawImplementation(renderInfo);
            return;
        }

        if (!state.useVertexArrayObject(drawable->getUseVertexArrayObject()))
        {
            for (unsigned int index : mAttributeIndices)
                extensions->glVertexAttribDivisor(index, 1);
            drawable->drawImplementation(renderInfo);
            for (unsigned int index : mAttributeIndices)
                extensions->glVertexAttribDivisor(index, 0);
            return;
        }

        const unsigned int contextID = state.getContextID();
        if (mDivisorsSetOn.size() <= contextID)
            mDivisorsSetOn.resize(contextID + 1);
        const osg::VertexArrayState* vas = state.getCurrentVertexArrayState();
        if (mDivisorsSetOn[contextID] != vas)
        {
            for (unsigned int index : mAttributeIndices)
                extensions->glVertexAttribDivisor(index, 1);
            mDivisorsSetOn[contextID] = vas;
        }

        drawable->drawImplementation(renderInfo);
    }
}
