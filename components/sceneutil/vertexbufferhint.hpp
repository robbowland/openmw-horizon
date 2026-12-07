#ifndef OPENMW_COMPONENTS_SCENEUTIL_VERTEXBUFFERHINT_H
#define OPENMW_COMPONENTS_SCENEUTIL_VERTEXBUFFERHINT_H

#include <osg/DisplaySettings>
#include <osg/GraphicsThread>
#include <osg/State>

#include <string_view>

namespace SceneUtil
{
    // osg::State has no setters for these, and applies osg::DisplaySettings' vertex buffer hint even when the driver
    // does not support vertex array objects.
    class StateWithVertexBufferHint : public osg::State
    {
    public:
        void setVertexBufferHint(osg::DisplaySettings::VertexBufferHint hint)
        {
            _forceVertexBufferObject = hint != osg::DisplaySettings::NO_PREFERENCE;
            _forceVertexArrayObject = hint == osg::DisplaySettings::VERTEX_ARRAY_OBJECT;
        }
    };

    osg::DisplaySettings::VertexBufferHint parseVertexBufferHint(std::string_view value);

    class SetVertexBufferHintOperation : public osg::GraphicsOperation
    {
    public:
        explicit SetVertexBufferHintOperation(osg::DisplaySettings::VertexBufferHint hint);

        void operator()(osg::GraphicsContext* graphicsContext) override;

    private:
        osg::DisplaySettings::VertexBufferHint mHint;
    };
}

#endif
