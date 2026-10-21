#ifndef OPENMW_COMPONENTS_NIFOSG_RIGGEOMETRY_H
#define OPENMW_COMPONENTS_NIFOSG_RIGGEOMETRY_H

#include <osg/Camera>
#include <osg/Geometry>
#include <osg/Matrixf>

#include <memory>
#include <mutex>
#include <string_view>

namespace SceneUtil
{
    class Skeleton;
    class Bone;

    // TODO: This class has a lot of issues.
    // - We require too many workarounds to ensure safety.
    // - mSourceGeometry should be const, but can not be const because of a use case in shadervisitor.cpp.
    // - We create useless mGeometry clones in template RigGeometries.
    // - We do not support compileGLObjects.
    // - We duplicate some code in MorphGeometry.

    /// @brief Mesh skinning implementation.
    /// @note A RigGeometry may be attached directly to a Skeleton, or somewhere below a Skeleton.
    /// Note though that the RigGeometry ignores any transforms below the Skeleton, so the attachment point is not that
    /// important.
    /// @note The internal Geometry used for rendering is double buffered, this allows updates to be done in a thread
    /// safe way while not compromising rendering performance. This is crucial when using osg's default threading model
    /// of DrawThreadPerContext.
    class RigGeometry : public osg::Drawable
    {
    public:
        RigGeometry();
        RigGeometry(const RigGeometry& copy, const osg::CopyOp& copyop);

        META_Object(SceneUtil, RigGeometry)

        // Currently empty as this is difficult to implement. Technically we would need to compile both internal
        // geometries in separate frames but this method is only called once. Alternatively we could compile just the
        // static parts of the model.
        void compileGLObjects(osg::RenderInfo& renderInfo) const override {}

        /// QA only (OPENMW_SKIN_PREUPLOAD=1): upload every rig skinned so far at the start of the camera's draw,
        /// before its pre-render stages, instead of one by one as each rig is drawn. Does nothing when unset.
        static void installPreUpload(osg::Camera& camera);

        /// GPU skinning ([Shaders] hardware skinning): a rig with at most sMaxGpuBones bones keeps its source vertices
        /// and gets a bone palette uniform each frame instead of new vertices; the vertex shader blends at most four
        /// bones per vertex (lib/core/skinning.glsl). Set before any rig is created.
        static void setHardwareSkinning(bool enabled);
        bool usesHardwareSkinning() const;
        static constexpr unsigned int sMaxGpuBones = 64;
        static constexpr unsigned int sBoneIndexAttribute = 6;
        static constexpr unsigned int sBoneWeightAttribute = 7;

        struct BoneInfo
        {
            std::string mName;
            osg::BoundingSpheref mBoundSphere;
            osg::Matrixf mInvBindMatrix;
        };

        using BoneWeight = std::pair<size_t, float>;
        using BoneWeights = std::vector<BoneWeight>;

        void setBoneInfo(std::vector<BoneInfo>&& bones);
        // Convert influences in bone and weight list per vertex format
        void setInfluences(const std::vector<BoneWeights>& influences);

        /// Initialize this geometry from the source geometry.
        /// @note The source geometry will not be modified.
        void setSourceGeometry(osg::ref_ptr<osg::Geometry> sourceGeom);

        void setTransform(osg::Matrixf&& transform);

        void setRootBone(std::string_view name);

        osg::ref_ptr<osg::Geometry> getSourceGeometry() const;

        void accept(osg::NodeVisitor& nv) override;
        bool supports(const osg::PrimitiveFunctor&) const override { return true; }
        void accept(osg::PrimitiveFunctor&) const override;

        struct CopyBoundingBoxCallback : osg::Drawable::ComputeBoundingBoxCallback
        {
            osg::BoundingBox boundingBox;

            osg::BoundingBox computeBound(const osg::Drawable&) const override { return boundingBox; }
        };

        struct CopyBoundingSphereCallback : osg::Node::ComputeBoundingSphereCallback
        {
            osg::BoundingSphere boundingSphere;

            osg::BoundingSphere computeBound(const osg::Node&) const override { return boundingSphere; }
        };

    private:
        void cull(osg::NodeVisitor* nv);
        void updateBounds(osg::NodeVisitor* nv);

        /// Builds the drawn copies of the source geometry for the current skinning mode.
        void setupGeometry();
        unsigned int bufferCount() const;

        static constexpr unsigned int sMaxBuffers = 4;
        osg::ref_ptr<osg::Geometry> mGeometry[sMaxBuffers];

        osg::ref_ptr<osg::Geometry> mSourceGeometry;
        osg::ref_ptr<const osg::Vec4Array> mSourceTangents;
        Skeleton* mSkeleton{ nullptr };

        osg::ref_ptr<osg::RefMatrix> mSkinToSkelMatrix;

        using VertexList = std::vector<unsigned short>;
        struct InfluenceData
        {
            std::vector<BoneInfo> mBones;
            std::vector<std::pair<BoneWeights, VertexList>> mInfluences;
            osg::Matrixf mTransform;
            std::string mRootBone;

            // GPU skinning: the four strongest bones of each vertex and their renormalised weights, shared by every
            // instance of the rig and built on first use.
            osg::ref_ptr<osg::Vec4ubArray> mGpuIndices;
            osg::ref_ptr<osg::Vec4Array> mGpuWeights;
            std::mutex mGpuMutex;
        };
        std::shared_ptr<InfluenceData> mData;
        std::vector<Bone*> mNodes;

        unsigned int mLastFrameNumber{ 0 };
        // Buffer holding the latest skinning result. New results always go to the other one, so a buffer the draw
        // thread may still be reading from the previous frame is never overwritten (reused results break frame % 2).
        unsigned int mCurrentBuffer{ 0 };
        bool mBoundsFirstFrame{ true };

        // GPU skinning state: the copies share the source vertices; the last palette serves ray queries, which skin a
        // CPU copy on demand.
        bool mHardware{ false };
        std::vector<osg::Matrixf> mPalette;
        mutable osg::ref_ptr<osg::Geometry> mQueryGeometry;
        mutable unsigned int mQueryFrame{ 0 };
        static bool sHardwareSkinning;

        bool initFromParentSkeleton(osg::NodeVisitor* nv);

        void updateSkinToSkelMatrix(const osg::NodePath& nodePath);
    };

}

#endif
