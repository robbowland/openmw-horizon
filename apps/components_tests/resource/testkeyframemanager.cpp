#include <components/resource/keyframemanager.hpp>
#include <components/testing/util.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    template <class T>
    std::string bytes(T value)
    {
        return std::string(reinterpret_cast<const char*>(&value), sizeof(value));
    }

    std::string sized(std::string_view value)
    {
        return bytes(static_cast<std::uint32_t>(value.size())) + std::string(value);
    }

    constexpr std::int32_t none = -1;

    std::string makeKf(std::uint32_t recordsCount)
    {
        const std::string sequence
            = sized("NiSequenceStreamHelper") + sized("") + bytes(std::int32_t{ 1 }) + bytes(none);
        const std::string textKeys = sized("NiTextKeyExtraData") + bytes(none) + bytes(std::uint32_t{ 0 })
            + bytes(std::uint32_t{ 2 }) + bytes(0.f) + sized("Idle: Start") + bytes(1.f) + sized("Idle: Stop");
        return "NetImmerse File Format, Version 4.0.0.2\n" + bytes(std::uint32_t{ 0x04000002 }) + bytes(recordsCount)
            + sequence + textKeys;
    }

    std::string makeController()
    {
        return sized("NiKeyframeController") + bytes(none) + bytes(std::uint16_t{ 0 }) + bytes(1.f) + bytes(0.f)
            + bytes(0.f) + bytes(1.f) + bytes(none) + bytes(none);
    }

    TEST(ResourceKeyframeManagerTest, getTextKeysReadsNoFurtherThanTheFirstController)
    {
        TestingOpenMW::VFSTestFile file(makeKf(4) + makeController() + "keys that make no sense");
        constexpr VFS::Path::NormalizedView path("animations/test.kf");
        const auto vfs = TestingOpenMW::createTestVFS({ { path, &file } });
        Resource::KeyframeManager manager(vfs.get(), nullptr, 0, nullptr);

        const auto textKeys = manager.getTextKeys(path);
        EXPECT_TRUE(textKeys->hasGroupStart("idle"));
        EXPECT_EQ(manager.getTextKeys(path), textKeys);
        EXPECT_THROW(manager.get(path), std::runtime_error);
    }

    TEST(ResourceKeyframeManagerTest, getTextKeysIsEmptyForAFileWithNothingToPlay)
    {
        TestingOpenMW::VFSTestFile file(makeKf(2) + bytes(std::uint32_t{ 0 }));
        constexpr VFS::Path::NormalizedView path("animations/test.kf");
        const auto vfs = TestingOpenMW::createTestVFS({ { path, &file } });

        EXPECT_TRUE(Resource::KeyframeManager(vfs.get(), nullptr, 0, nullptr).getTextKeys(path)->empty());
    }
}
