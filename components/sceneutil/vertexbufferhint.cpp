#include "vertexbufferhint.hpp"

#include <osg/GLExtensions>
#include <osg/GraphicsContext>

#include <components/debug/debuglog.hpp>

namespace SceneUtil
{
    osg::DisplaySettings::VertexBufferHint parseVertexBufferHint(std::string_view value)
    {
        if (value == "vertex buffer objects")
            return osg::DisplaySettings::VERTEX_BUFFER_OBJECT;
        if (value == "vertex array objects")
            return osg::DisplaySettings::VERTEX_ARRAY_OBJECT;
        return osg::DisplaySettings::NO_PREFERENCE;
    }

    SetVertexBufferHintOperation::SetVertexBufferHintOperation(osg::DisplaySettings::VertexBufferHint hint)
        : GraphicsOperation("SetVertexBufferHintOperation", false)
        , mHint(hint)
    {
    }

    void SetVertexBufferHintOperation::operator()(osg::GraphicsContext* graphicsContext)
    {
        if (mHint == osg::DisplaySettings::NO_PREFERENCE
            || osg::DisplaySettings::instance()->getVertexBufferHint() != osg::DisplaySettings::NO_PREFERENCE)
            return;

        auto* state = dynamic_cast<StateWithVertexBufferHint*>(graphicsContext->getState());
        if (state == nullptr)
        {
            Log(Debug::Warning) << "Warning: unable to set the vertex buffer hint for this graphics context";
            return;
        }

        osg::DisplaySettings::VertexBufferHint hint = mHint;
        if (hint == osg::DisplaySettings::VERTEX_ARRAY_OBJECT
            && !osg::GLExtensions::Get(state->getContextID(), true)->isVAOSupported)
        {
            Log(Debug::Warning) << "Warning: the graphics driver does not support vertex array objects, using vertex "
                                   "buffer objects instead";
            hint = osg::DisplaySettings::VERTEX_BUFFER_OBJECT;
        }
        state->setVertexBufferHint(hint);
    }
}
