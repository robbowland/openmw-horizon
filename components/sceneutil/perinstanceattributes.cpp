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

        for (unsigned int index : mAttributeIndices)
            extensions->glVertexAttribDivisor(index, 1);

        drawable->drawImplementation(renderInfo);

        if (state.useVertexArrayObject(drawable->getUseVertexArrayObject()))
            return;

        for (unsigned int index : mAttributeIndices)
            extensions->glVertexAttribDivisor(index, 0);
    }
}
