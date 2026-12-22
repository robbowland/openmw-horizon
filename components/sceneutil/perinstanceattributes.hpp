#ifndef OPENMW_COMPONENTS_SCENEUTIL_PERINSTANCEATTRIBUTES_H
#define OPENMW_COMPONENTS_SCENEUTIL_PERINSTANCEATTRIBUTES_H

#include <osg/Drawable>
#include <osg/VertexArrayState>
#include <osg/ref_ptr>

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
        // The vertex array object keeps the divisors, so they only need setting once for each one. Owned, so that a new
        // state can't get the address of a released one.
        mutable std::vector<osg::ref_ptr<const osg::VertexArrayState>> mDivisorsSetOn;
    };
}

#endif
