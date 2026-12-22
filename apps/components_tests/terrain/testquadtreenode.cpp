#include <components/terrain/quadtreenode.hpp>
#include <components/terrain/viewdata.hpp>

#include <gtest/gtest.h>

namespace
{
    using namespace Terrain;

    constexpr float cellSize = 8192.f;
    constexpr float minSize = 1 / 8.f;

    /// Looks deeper only where the viewer stands.
    struct DeeperUnderViewer : LodCallback
    {
        ReturnValue isSufficientDetail(QuadTreeNode* /*node*/, float dist) override
        {
            return dist == 0.f ? Deeper : StopTraversalAndUse;
        }
    };

    /// Two by two cells, the north-eastern without terrain.
    struct QuadTreeNodeTest : testing::Test
    {
        osg::ref_ptr<QuadTreeNode> mRoot = new QuadTreeNode(nullptr, Root, 2.f, osg::Vec2f(1.f, 1.f));

        void SetUp() override
        {
            osg::BoundingBox box;
            for (const ChildDirection direction : { NW, NE, SW, SE })
            {
                const osg::Vec2f center = getChildCenter(*mRoot, direction, 1.f);
                osg::ref_ptr<QuadTreeNode> cell = direction == NE
                    ? new QuadTreeNode(mRoot, direction, 1.f, center)
                    : new CellNode(mRoot, direction, center, minSize, cellSize);
                box.expandBy(cell->getBoundingBox());
                mRoot->addChildNode(cell);
            }
            mRoot->setBoundingBox(box);
        }
    };

    TEST_F(QuadTreeNodeTest, traversalBuildsOnlyTheCellUnderTheViewerDownToTheSmallestSize)
    {
        ViewData view;
        DeeperUnderViewer deeper;
        mRoot->traverseNodes(&view, osg::Vec3f(0.01f, 0.01f, 0.f) * cellSize, &deeper);

        EXPECT_EQ(mRoot->getChild(SW)->getNumChildren(), 4);
        EXPECT_EQ(mRoot->getChild(NW)->getNumChildren(), 0);
        EXPECT_EQ(mRoot->getChild(SE)->getNumChildren(), 0);
        // the two other cells with terrain, three quarters at each level, and the smallest node under the viewer
        ASSERT_EQ(view.getNumEntries(), 2 + 3 * 3 + 1);
        float smallest = 1.f;
        for (unsigned i = 0; i < view.getNumEntries(); ++i)
            smallest = std::min(smallest, view.getEntry(i).mNode->getSize());
        EXPECT_EQ(smallest, minSize);
    }

    TEST_F(QuadTreeNodeTest, neighbourIsTheNodeOfTheSameSizeAcrossTheCellBorder)
    {
        QuadTreeNode* node = mRoot->getChild(SW);
        while (node->getSize() > minSize)
        {
            node->ensureChildren();
            node = node->getChild(NE);
        }

        const QuadTreeNode* east = node->getNeighbour(East);
        ASSERT_NE(east, nullptr);
        EXPECT_EQ(east->getSize(), minSize);
        EXPECT_EQ(east->getCenter(), node->getCenter() + osg::Vec2f(minSize, 0.f));
        const QuadTreeNode* north = node->getNeighbour(North);
        ASSERT_NE(north, nullptr);
        EXPECT_EQ(north->getCenter(), node->getCenter() + osg::Vec2f(0.f, minSize));
    }

    TEST_F(QuadTreeNodeTest, nodeInsideACellHasNoNeighbourInACellWithoutTerrain)
    {
        QuadTreeNode* cell = mRoot->getChild(NW);
        cell->ensureChildren();
        EXPECT_EQ(cell->getChild(NE)->getNeighbour(East), nullptr);
    }
}
