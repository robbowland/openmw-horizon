#include "quadtreenode.hpp"

#include <cassert>
#include <limits>

#include <osgUtil/CullVisitor>

#include "defs.hpp"
#include "viewdata.hpp"

namespace Terrain
{

    float distance(const osg::BoundingBox& box, const osg::Vec3f& v)
    {
        if (box.contains(v))
            return 0;
        else
        {
            osg::Vec3f maxDist(0, 0, 0);
            if (v.x() < box.xMin())
                maxDist.x() = box.xMin() - v.x();
            else if (v.x() > box.xMax())
                maxDist.x() = v.x() - box.xMax();
            if (v.y() < box.yMin())
                maxDist.y() = box.yMin() - v.y();
            else if (v.y() > box.yMax())
                maxDist.y() = v.y() - box.yMax();
            if (v.z() < box.zMin())
                maxDist.z() = box.zMin() - v.z();
            else if (v.z() > box.zMax())
                maxDist.z() = v.z() - box.zMax();
            return maxDist.length();
        }
    }

    ChildDirection reflect(ChildDirection dir, Direction dir2)
    {
        assert(dir != Root);
        const int lookupTable[4][4] = {
            // NW  NE  SW  SE
            { SW, SE, NW, NE }, // N
            { NE, NW, SE, SW }, // E
            { SW, SE, NW, NE }, // S
            { NE, NW, SE, SW } // W
        };
        return (ChildDirection)lookupTable[dir2][dir];
    }

    bool adjacent(ChildDirection dir, Direction dir2)
    {
        assert(dir != Root);
        const bool lookupTable[4][4] = {
            // NW    NE    SW     SE
            { true, true, false, false }, // N
            { false, true, false, true }, // E
            { false, false, true, true }, // S
            { true, false, true, false } // W
        };
        return lookupTable[dir2][dir];
    }

    QuadTreeNode* searchNeighbour(QuadTreeNode* currentNode, Direction dir)
    {
        if (currentNode->getDirection() == Root)
            return nullptr; // Arrived at root node, the root node does not have neighbours

        QuadTreeNode* nextNode;
        if (adjacent(currentNode->getDirection(), dir))
            nextNode = searchNeighbour(currentNode->getParent(), dir);
        else
            nextNode = currentNode->getParent();

        if (!nextNode)
            return nullptr;
        nextNode->ensureChildren();
        if (nextNode->getNumChildren())
            return nextNode->getChild(reflect(currentNode->getDirection(), dir));
        else
            return nullptr;
    }

    QuadTreeNode::QuadTreeNode(QuadTreeNode* parent, ChildDirection direction, float size, const osg::Vec2f& center)
        : mParent(parent)
        , mDirection(direction)
        , mValidBounds(false)
        , mSize(size)
        , mCenter(center)
    {
    }

    QuadTreeNode::~QuadTreeNode() {}

    QuadTreeNode* QuadTreeNode::getNeighbour(Direction dir)
    {
        return searchNeighbour(this, dir);
    }

    float QuadTreeNode::distance(const osg::Vec3f& v) const
    {
        const osg::BoundingBox& box = getBoundingBox();
        return Terrain::distance(box, v);
    }

    void QuadTreeNode::traverseNodes(ViewData* vd, const osg::Vec3f& viewPoint, LodCallback* lodCallback)
    {
        if (!hasValidBounds())
            return;
        LodCallback::ReturnValue lodResult = lodCallback->isSufficientDetail(this, distance(viewPoint));
        if (lodResult == LodCallback::StopTraversal)
            return;
        if (lodResult == LodCallback::Deeper)
            ensureChildren();
        if (lodResult == LodCallback::Deeper && getNumChildren())
        {
            for (unsigned int i = 0; i < getNumChildren(); ++i)
                getChild(i)->traverseNodes(vd, viewPoint, lodCallback);
        }
        else
            vd->add(this);
    }

    void QuadTreeNode::setBoundingBox(const osg::BoundingBox& boundingBox)
    {
        mBoundingBox = boundingBox;
        mValidBounds = boundingBox.valid();
    }

    const osg::BoundingBox& QuadTreeNode::getBoundingBox() const
    {
        return mBoundingBox;
    }

    float QuadTreeNode::getSize() const
    {
        return mSize;
    }

    const osg::Vec2f& QuadTreeNode::getCenter() const
    {
        return mCenter;
    }

    osg::Vec2f getChildCenter(const QuadTreeNode& parent, ChildDirection direction, float childSize)
    {
        const float halfSize = childSize / 2.f;
        switch (direction)
        {
            case SW:
                return parent.getCenter() + osg::Vec2f(-halfSize, -halfSize);
            case SE:
                return parent.getCenter() + osg::Vec2f(halfSize, -halfSize);
            case NW:
                return parent.getCenter() + osg::Vec2f(-halfSize, halfSize);
            case NE:
                return parent.getCenter() + osg::Vec2f(halfSize, halfSize);
            default:
                return parent.getCenter();
        }
    }

    namespace
    {
        // Since the tree is used for LOD level selection instead of culling, we do not need to load the actual height
        // data here.
        osg::BoundingBox makeBoundingBox(const QuadTreeNode& node, float cellWorldSize)
        {
            constexpr float minZ = -std::numeric_limits<float>::max();
            constexpr float maxZ = std::numeric_limits<float>::max();
            const osg::Vec2f& center = node.getCenter();
            const float halfSize = node.getSize() / 2.f;
            return osg::BoundingBox(
                osg::Vec3f((center.x() - halfSize) * cellWorldSize, (center.y() - halfSize) * cellWorldSize, minZ),
                osg::Vec3f((center.x() + halfSize) * cellWorldSize, (center.y() + halfSize) * cellWorldSize, maxZ));
        }

        void addChildrenDownTo(QuadTreeNode& parent, float minSize, float cellWorldSize)
        {
            if (parent.getSize() <= minSize)
                return;
            const float size = parent.getSize() / 2.f;
            for (const ChildDirection direction : { NW, NE, SW, SE })
            {
                osg::ref_ptr<QuadTreeNode> child
                    = new QuadTreeNode(&parent, direction, size, getChildCenter(parent, direction, size));
                child->setBoundingBox(makeBoundingBox(*child, cellWorldSize));
                addChildrenDownTo(*child, minSize, cellWorldSize);
                parent.addChildNode(child);
            }
        }
    }

    CellNode::CellNode(
        QuadTreeNode* parent, ChildDirection dir, const osg::Vec2f& center, float minSize, float cellWorldSize)
        : QuadTreeNode(parent, dir, 1.f, center)
        , mMinSize(minSize)
        , mCellWorldSize(cellWorldSize)
    {
        setBoundingBox(makeBoundingBox(*this, cellWorldSize));
    }

    void CellNode::ensureChildren()
    {
        std::call_once(mChildrenBuilt, [this] { addChildrenDownTo(*this, mMinSize, mCellWorldSize); });
    }

}
