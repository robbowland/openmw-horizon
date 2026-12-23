#include <components/sceneutil/freespace.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <optional>

namespace
{
    using namespace SceneUtil;

    TEST(SceneUtilFreeSpace, should_give_the_first_stretch_that_is_long_enough)
    {
        FreeSpace space(10);
        EXPECT_EQ(space.take(3), 0);
        EXPECT_EQ(space.take(2), 3);
        EXPECT_EQ(space.take(6), std::nullopt);
        space.give(0, 3);
        EXPECT_EQ(space.take(4), 5);
        EXPECT_EQ(space.take(2), 0);
    }

    TEST(SceneUtilFreeSpace, should_join_neighbours_given_back_in_any_order)
    {
        std::array<std::size_t, 3> order{ 0, 2, 4 };
        do
        {
            FreeSpace space(6);
            for (int i = 0; i < 3; ++i)
                space.take(2);
            for (const std::size_t begin : order)
            {
                EXPECT_FALSE(space.isWhole());
                space.give(begin, 2);
            }
            EXPECT_TRUE(space.isWhole());
            EXPECT_EQ(space.take(6), 0);
        } while (std::ranges::next_permutation(order).found);
    }

    TEST(SceneUtilFreeSpace, should_take_no_room_for_a_place_without_size)
    {
        FreeSpace space(2);
        EXPECT_EQ(space.take(0), 0);
        EXPECT_EQ(space.take(1), 0);
        space.give(0, 0);
        space.give(0, 1);
        EXPECT_TRUE(space.isWhole());
    }
}
