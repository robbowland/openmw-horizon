#ifndef OPENMW_COMPONENTS_SCENEUTIL_PERINSTANCEATTRIBUTES_H
#define OPENMW_COMPONENTS_SCENEUTIL_PERINSTANCEATTRIBUTES_H

#include <osg/Drawable>

#include <vector>

namespace SceneUtil
{
    // The divisor is vertex array object state, so an osg::VertexAttribDivisor in a state set would set it on whichever
    // vertex array object happens to be bound when the state set is applied, not on the drawable's own.
    class PerInstanceAttributesDrawCallback : public osg::Drawable::DrawCallback
    {
    public:
        explicit PerInstanceAttributesDrawCallback(std::vector<unsigned int> attributeIndices);

        void drawImplementation(osg::RenderInfo& renderInfo, const osg::Drawable* drawable) const override;

    private:
        std::vector<unsigned int> mAttributeIndices;
    };
}

#endif
