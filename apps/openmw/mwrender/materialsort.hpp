#ifndef OPENMW_MWRENDER_MATERIALSORT_H
#define OPENMW_MWRENDER_MATERIALSORT_H

#include <osg/ref_ptr>
#include <osgUtil/RenderBin>

#include <components/sceneutil/nodecallback.hpp>

namespace osgUtil
{
    class CullVisitor;
}

namespace MWRender
{
    /// Cull callback for the scene's root: each view draws the opaque objects that share a shader and a diffuse texture
    /// one after another. OSG leaves them in the order it found them, but each change of texture makes the driver set up
    /// again every texture the shader reads, which costs more than the rest of a draw call.
    /// Only the objects without a render bin of their own are sorted: the others' order can show (sky, terrain layers,
    /// blending).
    class SortByMaterial : public SceneUtil::NodeCallback<SortByMaterial, osg::Node*, osgUtil::CullVisitor*>
    {
    public:
        SortByMaterial();

        void operator()(osg::Node* node, osgUtil::CullVisitor* cv);

    private:
        osg::ref_ptr<osgUtil::RenderBin::SortCallback> mSort;
    };
}

#endif
