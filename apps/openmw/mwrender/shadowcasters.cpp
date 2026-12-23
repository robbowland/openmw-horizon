#include "shadowcasters.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

#include <osg/Geometry>
#include <osg/LOD>
#include <osg/MatrixTransform>
#include <osg/TriangleIndexFunctor>
#include <osgUtil/CullVisitor>

#include <components/sceneutil/pooledgeometry.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/shadowsbin.hpp>

namespace MWRender
{
    namespace
    {
        // The sun's farther shadow map covers about 11,000 units and the nearer one 2,000: squares this large keep most
        // of a cell out of either.
        constexpr float sSquareSize = 2048.f;

        constexpr float sMinRadius = 32.f;

        struct HashPosition
        {
            std::size_t operator()(const osg::Vec3f& position) const
            {
                std::size_t hash = 0;
                for (int i = 0; i < 3; ++i)
                    hash = hash * 1000003 ^ std::hash<float>()(position[i]);
                return hash;
            }
        };

        struct Mesh
        {
            osg::ref_ptr<osg::Vec3Array> mVertices = new osg::Vec3Array;
            std::vector<unsigned int> mIndices;
            std::unordered_map<osg::Vec3f, unsigned int, HashPosition> mIndexOf;

            void add(const osg::Vec3f& position)
            {
                const auto [found, inserted] = mIndexOf.emplace(position, static_cast<unsigned int>(mVertices->size()));
                if (inserted)
                    mVertices->push_back(position);
                mIndices.push_back(found->second);
            }
        };

        /// Solid triangles by the square of ground they stand on.
        struct Meshes
        {
            float mSquareSize;
            // Smaller objects stay out, for the shadow maps where they would cover less than
            // [Shadows] shadow small feature culling pixel size: OSG can only cull them one by one.
            float mMinRadius;
            std::map<std::pair<int, int>, Mesh> mSquares;
        };

        struct AddTriangle
        {
            std::vector<osg::Vec3f> mPositions;
            Meshes* mMeshes = nullptr;

            void operator()(unsigned int a, unsigned int b, unsigned int c)
            {
                if (a == b || b == c || a == c)
                    return;
                const osg::Vec3f centre = (mPositions[a] + mPositions[b] + mPositions[c]) / 3.f;
                const float squareSize = mMeshes->mSquareSize;
                Mesh& mesh = mMeshes->mSquares[{ static_cast<int>(std::floor(centre.x() / squareSize)),
                    static_cast<int>(std::floor(centre.y() / squareSize)) }];
                for (unsigned int index : { a, b, c })
                    mesh.add(mPositions[index]);
            }
        };

        void addTriangles(const osg::Geometry& geometry, const osg::Matrixf& toObjects, Meshes& meshes)
        {
            const auto& vertices = static_cast<const osg::Vec3Array&>(*geometry.getVertexArray());
            osg::TriangleIndexFunctor<AddTriangle> triangles;
            triangles.mMeshes = &meshes;
            triangles.mPositions.reserve(vertices.size());
            for (const osg::Vec3f& vertex : vertices)
                triangles.mPositions.push_back(vertex * toObjects);
            geometry.accept(triangles);
        }

        bool isPlain(const osg::Node& node)
        {
            return node.getNodeMask() == ~0u && !node.getCullCallback() && !node.getUpdateCallback()
                && !node.getEventCallback() && (!node.getStateSet() || SceneUtil::isSolidCaster(*node.getStateSet()));
        }

        bool canMerge(const osg::Geometry& geometry, const osg::Matrixf& toObjects, float minRadius)
        {
            const osg::Array* const vertices = geometry.getVertexArray();
            return (typeid(geometry) == typeid(osg::Geometry) || typeid(geometry) == typeid(SceneUtil::PooledGeometry))
                && !geometry.getDrawCallback() && vertices != nullptr
                && vertices->getType() == osg::Array::Vec3ArrayType
                && geometry.getBound().radius() * toObjects.getScale().length() / std::sqrt(3.f) >= minRadius;
        }

        osg::ref_ptr<osg::LOD> mergeLevels(const osg::LOD& lod);

        /// Adds the node's solid triangles to the meshes and returns what is left of it: the node itself when nothing
        /// was taken, none when everything was.
        osg::ref_ptr<osg::Node> takeSolid(osg::Node& node, osg::Matrixf toObjects, Meshes& meshes)
        {
            if (!isPlain(node))
                return &node;

            if (const osg::Geometry* geometry = node.asGeometry())
            {
                if (!canMerge(*geometry, toObjects, meshes.mMinRadius))
                    return &node;
                addTriangles(*geometry, toObjects, meshes);
                return nullptr;
            }

            // Each object changes level at a distance of its own, so its levels can't join the other objects' meshes.
            if (const auto* lod = dynamic_cast<const osg::LOD*>(&node))
                return mergeLevels(*lod);

            if (const auto* transform = dynamic_cast<const osg::MatrixTransform*>(&node))
                toObjects.preMult(transform->getMatrix());
            else if (const auto* attitude = dynamic_cast<const SceneUtil::PositionAttitudeTransform*>(&node))
            {
                osg::Matrix matrix;
                attitude->computeLocalToWorldMatrix(matrix, nullptr);
                toObjects.preMult(matrix);
            }
            else if (typeid(node) != typeid(osg::Group))
                return &node;

            osg::Group& group = *node.asGroup();
            std::vector<osg::ref_ptr<osg::Node>> left;
            bool changed = false;
            for (unsigned int i = 0; i < group.getNumChildren(); ++i)
            {
                osg::ref_ptr<osg::Node> child = takeSolid(*group.getChild(i), toObjects, meshes);
                changed = changed || child != group.getChild(i);
                if (child)
                    left.push_back(std::move(child));
            }
            if (!changed)
                return &node;
            if (left.empty())
                return nullptr;

            osg::ref_ptr<osg::Group> rest = osg::clone(&group, osg::CopyOp::SHALLOW_COPY);
            rest->setUserDataContainer(nullptr);
            rest->removeChildren(0, rest->getNumChildren());
            for (const osg::ref_ptr<osg::Node>& child : left)
                rest->addChild(child);
            return rest;
        }

        osg::ref_ptr<osg::Geometry> createGeometry(const Mesh& mesh)
        {
            osg::ref_ptr<osg::Geometry> geometry = new SceneUtil::PooledGeometry;
            geometry->setUseDisplayList(false);
            geometry->setUseVertexBufferObjects(true);
            geometry->setVertexArray(mesh.mVertices);
            const auto count = static_cast<unsigned int>(mesh.mIndices.size());
            if (mesh.mVertices->size() <= 0xffff)
            {
                osg::ref_ptr<osg::DrawElementsUShort> triangles = new osg::DrawElementsUShort(GL_TRIANGLES, count);
                std::copy(mesh.mIndices.begin(), mesh.mIndices.end(), triangles->begin());
                geometry->addPrimitiveSet(triangles);
            }
            else
                geometry->addPrimitiveSet(new osg::DrawElementsUInt(GL_TRIANGLES, count, mesh.mIndices.data()));
            return geometry;
        }

        /// The objects with their solid parts merged into the meshes.
        osg::ref_ptr<osg::Group> merge(const osg::Group& objects, Meshes meshes)
        {
            osg::ref_ptr<osg::Group> merged = new osg::Group;
            for (unsigned int i = 0; i < objects.getNumChildren(); ++i)
                if (osg::ref_ptr<osg::Node> rest
                    = takeSolid(*const_cast<osg::Node*>(objects.getChild(i)), osg::Matrixf(), meshes))
                    merged->addChild(rest);
            for (const auto& [square, mesh] : meshes.mSquares)
                merged->addChild(createGeometry(mesh));
            return merged;
        }

        osg::ref_ptr<osg::LOD> mergeLevels(const osg::LOD& lod)
        {
            osg::ref_ptr<osg::LOD> merged = osg::clone(&lod, osg::CopyOp::SHALLOW_COPY);
            merged->setUserDataContainer(nullptr);
            merged->removeChildren(0, merged->getNumChildren());
            for (unsigned int i = 0; i < lod.getNumChildren(); ++i)
            {
                osg::ref_ptr<osg::Group> level = new osg::Group;
                level->addChild(const_cast<osg::Node*>(lod.getChild(i)));
                const osg::LOD::MinMaxPair& range = lod.getRangeList()[i];
                merged->addChild(
                    merge(*level, { std::numeric_limits<float>::infinity(), 0.f, {} }), range.first, range.second);
            }
            return merged;
        }
    }

    osg::ref_ptr<osg::Group> createShadowCasters(osg::Group& objects)
    {
        return merge(objects, { sSquareSize, sMinRadius, {} });
    }

    void ObjectsWithCasters::traverse(osg::NodeVisitor& nv)
    {
        if (mCasters && nv.getVisitorType() == osg::NodeVisitor::CULL_VISITOR
            && dynamic_cast<SceneUtil::ShadowsBin*>(static_cast<osgUtil::CullVisitor&>(nv).getCurrentRenderBin()))
            mCasters->accept(nv);
        else
            osg::Group::traverse(nv);
    }

    void ObjectsWithCasters::resizeGLObjectBuffers(unsigned int maxSize)
    {
        osg::Group::resizeGLObjectBuffers(maxSize);
        if (mCasters)
            mCasters->resizeGLObjectBuffers(maxSize);
    }

    void ObjectsWithCasters::releaseGLObjects(osg::State* state) const
    {
        osg::Group::releaseGLObjects(state);
        if (mCasters)
            mCasters->releaseGLObjects(state);
    }
}
