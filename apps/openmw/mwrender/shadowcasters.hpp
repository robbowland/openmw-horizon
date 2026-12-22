#ifndef OPENMW_MWRENDER_SHADOWCASTERS_H
#define OPENMW_MWRENDER_SHADOWCASTERS_H

#include <osg/Group>
#include <osg/ref_ptr>

namespace MWRender
{
    /// A copy of the static objects' graph for the shadow passes. A solid object casts the same shadow whatever its
    /// material, so the solid ones become a few meshes of positions alone, one for each square of the ground (or for each
    /// level of an object with levels of detail), instead of a draw call for each material of each object. The others
    /// (see-through, animated, tiny) stay as they are.
    osg::ref_ptr<osg::Group> createShadowCasters(osg::Group& objects);

    /// Static objects that shadow passes draw as their casters.
    class ObjectsWithCasters : public osg::Group
    {
    public:
        void setCasters(osg::ref_ptr<osg::Group> casters) { mCasters = std::move(casters); }

        void traverse(osg::NodeVisitor& nv) override;
        void resizeGLObjectBuffers(unsigned int maxSize) override;
        void releaseGLObjects(osg::State* state) const override;

    private:
        osg::ref_ptr<osg::Group> mCasters;
    };
}

#endif
