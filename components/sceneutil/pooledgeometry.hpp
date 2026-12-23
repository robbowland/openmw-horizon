#ifndef OPENMW_COMPONENTS_SCENEUTIL_POOLEDGEOMETRY_H
#define OPENMW_COMPONENTS_SCENEUTIL_POOLEDGEOMETRY_H

#include <osg/Geometry>
#include <osg/buffered_value>

namespace SceneUtil
{
    class PooledMesh;

    /// A mesh that keeps its vertices and indices in large buffers shared with other meshes, so that drawing one after
    /// another needs no change of vertex array. On Apple's OpenGL that change costs the drawing thread seven times as
    /// much as the draw itself (0.65 us against 0.09).
    ///
    /// In every other way it is an osg::Geometry, and it is drawn as one when its data can't be shared: while it is
    /// dynamic or instanced, has a draw callback, or has an array that isn't given per vertex. Like an osg::Geometry it
    /// doesn't notice a change inside an array unless dirtyGLObjects is called.
    class PooledGeometry : public osg::Geometry
    {
    public:
        PooledGeometry();

        /// The copy takes a place of its own in the shared buffers when it is first compiled or drawn.
        PooledGeometry(const PooledGeometry& other, const osg::CopyOp& copyOp = osg::CopyOp::SHALLOW_COPY);

        // The class name stays osg::Geometry's, by which the optimizer and osgDB recognise a plain mesh.
        osg::Object* cloneType() const override { return new PooledGeometry; }
        osg::Object* clone(const osg::CopyOp& copyOp) const override { return new PooledGeometry(*this, copyOp); }

        void compileGLObjects(osg::RenderInfo& renderInfo) const override;
        void drawImplementation(osg::RenderInfo& renderInfo) const override;
        void dirtyGLObjects() override;
        void releaseGLObjects(osg::State* state = nullptr) const override;

    protected:
        ~PooledGeometry() override;

        osg::VertexArrayState* createVertexArrayStateImplementation(osg::RenderInfo& renderInfo) const override;

    private:
        bool enterPool(osg::State& state) const;
        void leavePool() const;

        // By graphics context. None while the mesh is drawn as an osg::Geometry.
        mutable osg::buffered_object<osg::ref_ptr<PooledMesh>> mMeshes{ 1 };
    };
}

#endif
