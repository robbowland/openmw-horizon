#include "pooledgeometry.hpp"

#include <algorithm>
#include <compare>
#include <cstddef>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include <osg/ContextData>
#include <osg/GLExtensions>
#include <osg/GLObjects>
#include <osg/State>
#include <osg/VertexArrayState>

#include <components/sceneutil/freespace.hpp>

namespace SceneUtil
{
    namespace
    {
        // A page has room for as many vertices as the pages before it hold together, within these limits: a layout that
        // few meshes have takes little memory, and a common one needs few pages.
        constexpr std::size_t sMinPageVertices = 1 << 14;
        constexpr std::size_t sMaxPageVertices = 1 << 18;
        constexpr std::size_t sPageIndexBytesPerVertex = 16;

        // How many frames later a place is used again. The chip has passed the last draw that read it by then: it runs
        // up to 3 frames behind the drawing thread, and Apple's driver never lets more than 32 batches of commands
        // wait.
        constexpr std::size_t sFramesUntilReuse = 32;

        // APPLE_flush_buffer_range
        constexpr GLenum sBufferSerializedModify = 0x8A12;
        using BufferParameteri = void(GL_APIENTRY*)(GLenum, GLenum, GLint);

        struct Attribute
        {
            enum class Target
            {
                Position,
                Normal,
                Colour,
                TexCoord,
                Generic,
            };

            Target mTarget;
            unsigned int mUnit;
            GLint mComponents;
            GLenum mType;
            bool mNormalized;
            std::size_t mBytes;
            // The array it reads, by its number among the mesh's arrays: several texture units often share one.
            std::size_t mArray;

            auto operator<=>(const Attribute&) const = default;
        };

        /// How a mesh lays out its vertices. Meshes can share a vertex array only when this is the same.
        using VertexFormat = std::vector<Attribute>;

        struct Vertices
        {
            VertexFormat mFormat;
            std::vector<const osg::Array*> mArrays;

            void add(Attribute::Target target, unsigned int unit, const osg::Array* array)
            {
                if (array == nullptr)
                    return;
                const auto known = std::find(mArrays.begin(), mArrays.end(), array);
                mFormat.push_back({ target, unit, static_cast<GLint>(array->getDataSize()), array->getDataType(),
                    array->getNormalize(), array->getElementSize(),
                    static_cast<std::size_t>(known - mArrays.begin()) });
                if (known == mArrays.end())
                    mArrays.push_back(array);
            }

            std::size_t size() const { return mArrays.front()->getNumElements(); }
        };

        Vertices getVertices(const osg::Geometry& geometry)
        {
            Vertices vertices;
            vertices.add(Attribute::Target::Position, 0, geometry.getVertexArray());
            vertices.add(Attribute::Target::Normal, 0, geometry.getNormalArray());
            vertices.add(Attribute::Target::Colour, 0, geometry.getColorArray());
            for (unsigned int i = 0; i < geometry.getNumTexCoordArrays(); ++i)
                vertices.add(Attribute::Target::TexCoord, i, geometry.getTexCoordArray(i));
            for (unsigned int i = 0; i < geometry.getNumVertexAttribArrays(); ++i)
                vertices.add(Attribute::Target::Generic, i, geometry.getVertexAttribArray(i));
            return vertices;
        }

        bool isSupported(const osg::GLExtensions& gl)
        {
            return gl.glDrawElementsBaseVertex != nullptr;
        }

        bool isPerVertex(const Vertices& vertices)
        {
            return std::ranges::all_of(vertices.mArrays, [&](const osg::Array* array) {
                return array->getBinding() == osg::Array::BIND_PER_VERTEX && array->getNumElements() == vertices.size();
            });
        }

        bool isIndexed(const osg::PrimitiveSet& primitives)
        {
            return primitives.getNumInstances() == 0
                && (primitives.getType() == osg::PrimitiveSet::DrawElementsUShortPrimitiveType
                    || primitives.getType() == osg::PrimitiveSet::DrawElementsUIntPrimitiveType);
        }

        bool canShare(const osg::Geometry& geometry)
        {
            return geometry.getDataVariance() != osg::Object::DYNAMIC && geometry.getDrawCallback() == nullptr
                && geometry.getVertexArray() != nullptr && geometry.getVertexArray()->getNumElements() != 0
                && geometry.getSecondaryColorArray() == nullptr && geometry.getFogCoordArray() == nullptr
                && std::ranges::all_of(
                    geometry.getPrimitiveSetList(), [](const auto& primitives) { return isIndexed(*primitives); })
                && isPerVertex(getVertices(geometry));
        }

        // Keeps every index of either size aligned.
        std::size_t getIndexBytes(const osg::PrimitiveSet& primitives)
        {
            return (primitives.getTotalDataSize() + 3) / 4 * 4;
        }

        void readAttribute(const Attribute& attribute, std::size_t offset, osg::State& state, osg::GLExtensions& gl)
        {
            const void* const data = reinterpret_cast<const void*>(offset);
            switch (attribute.mTarget)
            {
                case Attribute::Target::Position:
                    glEnableClientState(GL_VERTEX_ARRAY);
                    glVertexPointer(attribute.mComponents, attribute.mType, 0, data);
                    break;
                case Attribute::Target::Normal:
                    glEnableClientState(GL_NORMAL_ARRAY);
                    glNormalPointer(attribute.mType, 0, data);
                    break;
                case Attribute::Target::Colour:
                    glEnableClientState(GL_COLOR_ARRAY);
                    glColorPointer(attribute.mComponents, attribute.mType, 0, data);
                    break;
                case Attribute::Target::TexCoord:
                    state.setClientActiveTextureUnit(attribute.mUnit);
                    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
                    glTexCoordPointer(attribute.mComponents, attribute.mType, 0, data);
                    break;
                case Attribute::Target::Generic:
                    gl.glEnableVertexAttribArray(attribute.mUnit);
                    gl.glVertexAttribPointer(
                        attribute.mUnit, attribute.mComponents, attribute.mType, attribute.mNormalized, 0, data);
                    break;
            }
        }

        struct Place
        {
            std::size_t mFirstVertex;
            std::size_t mVertices;
            std::size_t mFirstIndexByte;
            std::size_t mIndexBytes;
        };

        /// A buffer of vertices and one of indices, with the vertex array that reads them. Each of the vertices' arrays
        /// has a stretch of the buffer to itself, as in an osg::Geometry's own buffer, so that the shadow maps' draws
        /// read positions alone.
        class Page : public osg::Referenced
        {
        public:
            Page(const VertexFormat& format, std::size_t vertices, std::size_t indexBytes, osg::State& state)
                : mVertexArray(new osg::VertexArrayState(&state))
                , mFreeVertices(vertices)
                , mFreeIndexBytes(indexBytes)
            {
                std::size_t size = 0;
                std::vector<std::size_t> offsets;
                for (const Attribute& attribute : format)
                {
                    if (attribute.mArray == mStreams.size())
                    {
                        mStreams.push_back({ size, attribute.mBytes });
                        size += vertices * attribute.mBytes;
                    }
                    offsets.push_back(mStreams[attribute.mArray].mOffset);
                }

                osg::GLExtensions& gl = *mVertexArray->_ext;
                gl.glGenBuffers(1, &mVertexBuffer);
                gl.glGenBuffers(1, &mIndexBuffer);
                mVertexArray->generateVertexArrayObject();
                state.bindVertexArrayObject(mVertexArray);
                create(GL_ARRAY_BUFFER_ARB, mVertexBuffer, size);
                for (std::size_t i = 0; i < format.size(); ++i)
                    readAttribute(format[i], offsets[i], state, gl);
                create(GL_ELEMENT_ARRAY_BUFFER_ARB, mIndexBuffer, indexBytes);
                state.unbindVertexArrayObject();
            }

            osg::VertexArrayState* getVertexArray() const { return mVertexArray; }
            std::size_t getVertexCapacity() const { return mFreeVertices.getSize(); }

            std::optional<Place> take(std::size_t vertices, std::size_t indexBytes)
            {
                const std::optional<std::size_t> firstVertex = mFreeVertices.take(vertices);
                if (!firstVertex)
                    return std::nullopt;
                const std::optional<std::size_t> firstIndexByte = mFreeIndexBytes.take(indexBytes);
                if (!firstIndexByte)
                {
                    mFreeVertices.give(*firstVertex, vertices);
                    return std::nullopt;
                }
                return Place{ *firstVertex, vertices, *firstIndexByte, indexBytes };
            }

            void give(const Place& place)
            {
                mFreeVertices.give(place.mFirstVertex, place.mVertices);
                mFreeIndexBytes.give(place.mFirstIndexByte, place.mIndexBytes);
            }

            bool isEmpty() const { return mFreeVertices.isWhole() && mFreeIndexBytes.isWhole(); }

            void write(const Place& place, const Vertices& vertices, const osg::Geometry::PrimitiveSetList& primitives)
            {
                osg::GLExtensions& gl = *mVertexArray->_ext;
                gl.glBindBuffer(GL_ARRAY_BUFFER_ARB, mVertexBuffer);
                for (std::size_t i = 0; i < mStreams.size(); ++i)
                    gl.glBufferSubData(GL_ARRAY_BUFFER_ARB,
                        mStreams[i].mOffset + place.mFirstVertex * mStreams[i].mBytes,
                        place.mVertices * mStreams[i].mBytes, vertices.mArrays[i]->getDataPointer());

                // Not bound as an element buffer, which would change the vertex array that is bound.
                gl.glBindBuffer(GL_ARRAY_BUFFER_ARB, mIndexBuffer);
                std::size_t offset = place.mFirstIndexByte;
                for (const osg::ref_ptr<osg::PrimitiveSet>& set : primitives)
                {
                    gl.glBufferSubData(GL_ARRAY_BUFFER_ARB, offset, set->getTotalDataSize(), set->getDataPointer());
                    offset += getIndexBytes(*set);
                }
                gl.glBindBuffer(GL_ARRAY_BUFFER_ARB, 0);
            }

            void deleteGLObjects()
            {
                mVertexArray->_state->resetCurrentVertexArrayStateOnMatch(mVertexArray);
                mVertexArray->deleteVertexArrayObject();
                mVertexArray->_ext->glDeleteBuffers(1, &mVertexBuffer);
                mVertexArray->_ext->glDeleteBuffers(1, &mIndexBuffer);
            }

        private:
            struct Stream
            {
                std::size_t mOffset;
                std::size_t mBytes;
            };

            void create(GLenum target, GLuint buffer, std::size_t size) const
            {
                static const auto parameteri
                    = reinterpret_cast<BufferParameteri>(osg::getGLExtensionFuncPtr("glBufferParameteriAPPLE"));
                mVertexArray->_ext->glBindBuffer(target, buffer);
                // The pool writes only where no draw reads any more (sFramesUntilReuse), so Apple's driver needn't wait
                // for that, which takes 0.1 ms for a small mesh.
                if (parameteri)
                    parameteri(target, sBufferSerializedModify, GL_FALSE);
                mVertexArray->_ext->glBufferData(target, size, nullptr, GL_STATIC_DRAW);
            }

            osg::ref_ptr<osg::VertexArrayState> mVertexArray;
            GLuint mVertexBuffer = 0;
            GLuint mIndexBuffer = 0;
            std::vector<Stream> mStreams;
            FreeSpace mFreeVertices;
            FreeSpace mFreeIndexBytes;
        };

        /// The shared buffers of a graphics context.
        class MeshPool : public osg::GraphicsObjectManager
        {
        public:
            explicit MeshPool(unsigned int contextId)
                : osg::GraphicsObjectManager("MeshPool", contextId)
            {
            }

            std::pair<osg::ref_ptr<Page>, Place> add(const osg::Geometry& geometry, osg::State& state)
            {
                const Vertices vertices = getVertices(geometry);
                std::size_t indexBytes = 0;
                for (const osg::ref_ptr<osg::PrimitiveSet>& set : geometry.getPrimitiveSetList())
                    indexBytes += getIndexBytes(*set);

                // The state remembers which buffer it bound, and writing leaves none bound.
                state.unbindVertexBufferObject();
                auto taken = take(vertices.mFormat, vertices.size(), indexBytes, state);
                taken.first->write(taken.second, vertices, geometry.getPrimitiveSetList());
                return taken;
            }

            /// Called from any thread.
            void giveBack(osg::ref_ptr<Page> page, const Place& place)
            {
                const std::lock_guard lock(mGivenBackMutex);
                mGivenBack.emplace_back(std::move(page), place);
            }

            /// Called by the drawing thread as each frame begins.
            void newFrame(osg::FrameStamp* /*frameStamp*/) override
            {
                {
                    const std::lock_guard lock(mGivenBackMutex);
                    mWaiting.push_back(std::exchange(mGivenBack, {}));
                }
                if (mWaiting.size() <= sFramesUntilReuse)
                    return;
                for (const auto& [page, place] : mWaiting.front())
                    page->give(place);
                mWaiting.pop_front();
                deleteEmptyPages();
            }

            void flushDeletedGLObjects(double /*currentTime*/, double& /*availableTime*/) override {}
            void flushAllDeletedGLObjects() override {}

            void deleteAllGLObjects() override
            {
                for (const auto& [format, pages] : mPages)
                    for (const osg::ref_ptr<Page>& page : pages)
                        page->deleteGLObjects();
                discardAllGLObjects();
            }

            void discardAllGLObjects() override
            {
                mPages.clear();
                mWaiting.clear();
            }

        private:
            using Places = std::vector<std::pair<osg::ref_ptr<Page>, Place>>;

            std::pair<osg::ref_ptr<Page>, Place> take(
                const VertexFormat& format, std::size_t vertices, std::size_t indexBytes, osg::State& state)
            {
                std::vector<osg::ref_ptr<Page>>& pages = mPages[format];
                for (const osg::ref_ptr<Page>& page : pages)
                    if (const std::optional<Place> place = page->take(vertices, indexBytes))
                        return { page, *place };
                std::size_t known = 0;
                for (const osg::ref_ptr<Page>& page : pages)
                    known += page->getVertexCapacity();
                const std::size_t size = std::max(vertices, std::clamp(known, sMinPageVertices, sMaxPageVertices));
                pages.push_back(new Page(format, size, std::max(indexBytes, size * sPageIndexBytesPerVertex), state));
                return { pages.back(), *pages.back()->take(vertices, indexBytes) };
            }

            void deleteEmptyPages()
            {
                for (auto& [format, pages] : mPages)
                    std::erase_if(pages, [](const osg::ref_ptr<Page>& page) {
                        if (page->isEmpty())
                            page->deleteGLObjects();
                        return page->isEmpty();
                    });
            }

            std::map<VertexFormat, std::vector<osg::ref_ptr<Page>>> mPages;
            // The places given back in each of the last frames, the oldest first.
            std::deque<Places> mWaiting;
            std::mutex mGivenBackMutex;
            Places mGivenBack;
        };
    }

    /// A mesh's place in the shared buffers, which it gives back when nothing refers to it any more.
    class PooledMesh : public osg::Referenced
    {
    public:
        PooledMesh(const osg::Geometry& geometry, osg::State& state)
            : mPool(osg::get<MeshPool>(state.getContextID()))
        {
            std::tie(mPage, mPlace) = mPool->add(geometry, state);
            std::size_t offset = mPlace.mFirstIndexByte;
            for (const osg::ref_ptr<osg::PrimitiveSet>& set : geometry.getPrimitiveSetList())
            {
                const GLenum type = set->getType() == osg::PrimitiveSet::DrawElementsUIntPrimitiveType
                    ? GL_UNSIGNED_INT
                    : GL_UNSIGNED_SHORT;
                mDraws.push_back({ set->getMode(), static_cast<GLsizei>(set->getNumIndices()), type,
                    reinterpret_cast<const void*>(offset) });
                offset += getIndexBytes(*set);
            }
        }

        osg::VertexArrayState* getVertexArray() const { return mPage->getVertexArray(); }

        void draw(const osg::GLExtensions& gl) const
        {
            for (const Draw& draw : mDraws)
                gl.glDrawElementsBaseVertex(
                    draw.mMode, draw.mCount, draw.mType, draw.mIndices, static_cast<GLint>(mPlace.mFirstVertex));
        }

    protected:
        ~PooledMesh() override { mPool->giveBack(mPage, mPlace); }

    private:
        struct Draw
        {
            GLenum mMode;
            GLsizei mCount;
            GLenum mType;
            const void* mIndices;
        };

        osg::ref_ptr<MeshPool> mPool;
        osg::ref_ptr<Page> mPage;
        Place mPlace;
        std::vector<Draw> mDraws;
    };

    PooledGeometry::PooledGeometry()
        : mMeshes(1)
    {
    }

    PooledGeometry::PooledGeometry(const PooledGeometry& other, const osg::CopyOp& copyOp)
        : osg::Geometry(other, copyOp)
        , mMeshes(1)
    {
    }

    PooledGeometry::~PooledGeometry()
    {
        leavePool();
    }

    void PooledGeometry::compileGLObjects(osg::RenderInfo& renderInfo) const
    {
        const osg::State& state = *renderInfo.getState();
        osg::ref_ptr<osg::VertexArrayState>& vertexArray = _vertexArrayStateList[state.getContextID()];
        if (!vertexArray && state.useVertexArrayObject(getUseVertexArrayObject()))
            vertexArray = createVertexArrayState(renderInfo);
        if (!mMeshes[state.getContextID()])
            osg::Geometry::compileGLObjects(renderInfo);
    }

    void PooledGeometry::drawImplementation(osg::RenderInfo& renderInfo) const
    {
        if (const PooledMesh* mesh = mMeshes[renderInfo.getContextID()])
            mesh->draw(*renderInfo.getState()->get<osg::GLExtensions>());
        else
            osg::Geometry::drawImplementation(renderInfo);
    }

    void PooledGeometry::dirtyGLObjects()
    {
        leavePool();
        osg::Geometry::dirtyGLObjects();
    }

    void PooledGeometry::releaseGLObjects(osg::State* state) const
    {
        leavePool();
        osg::Geometry::releaseGLObjects(state);
    }

    // A mesh enters the pool here and nowhere else, together with the vertex array that reads its place. Drawn with one
    // of its own, it would look for its indices in its own, smaller buffer and read past the end.
    osg::VertexArrayState* PooledGeometry::createVertexArrayStateImplementation(osg::RenderInfo& renderInfo) const
    {
        osg::State& state = *renderInfo.getState();
        if (!isSupported(*state.get<osg::GLExtensions>()) || !canShare(*this))
            return osg::Geometry::createVertexArrayStateImplementation(renderInfo);
        osg::ref_ptr<PooledMesh>& mesh = mMeshes[state.getContextID()];
        mesh = new PooledMesh(*this, state);
        return mesh->getVertexArray();
    }

    void PooledGeometry::leavePool() const
    {
        for (unsigned int i = 0; i < mMeshes.size(); ++i)
        {
            if (!mMeshes[i])
                continue;
            // The base class would delete the vertex array along with this mesh, though other meshes use it too.
            _vertexArrayStateList[i] = nullptr;
            mMeshes[i] = nullptr;
        }
    }
}
