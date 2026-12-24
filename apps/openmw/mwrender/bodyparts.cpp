#include "bodyparts.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string>

#include <osg/Node>
#include <osg/Transform>

#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/util.hpp>

namespace MWRender
{
    namespace
    {
        // From the bone to the skin of a person, by the end of the bone's name.
        constexpr std::array<std::pair<std::string_view, float>, 14> sGirths{ {
            { "Head", 8.f },
            { "Neck", 6.f },
            { "Spine", 11.f },
            { "Spine1", 12.f },
            { "Spine2", 13.f },
            { "Pelvis", 11.f },
            { "Clavicle", 8.f },
            { "UpperArm", 5.5f },
            { "Forearm", 4.5f },
            { "Hand", 5.f },
            { "Thigh", 8.f },
            { "Calf", 6.f },
            { "Foot", 5.f },
            { "Toe0", 3.5f },
        } };
        // The length of the thigh that belongs to them.
        constexpr float sThighLength = 32.4f;

        struct Joint
        {
            std::string_view mName;
            osg::Vec3f mPosition;
        };

        bool contains(std::string_view name, std::string_view part)
        {
            return Misc::StringUtils::ciFind(name, part) != std::string_view::npos;
        }

        bool isBiped(std::string_view name)
        {
            return contains(name, "Bip01");
        }

        /// Whether flesh hangs on it: not a mesh, a finger, or the root that a biped's pelvis shares its place with.
        bool isJoint(std::string_view name, bool biped)
        {
            if (biped)
                return isBiped(name) && !Misc::StringUtils::ciEndsWith(name, "Bip01") && !contains(name, "Finger")
                    && !contains(name, "Footsteps") && !contains(name, "Nub");
            constexpr std::array<std::string_view, 7> others{ "Tri ", "Bounding Box", "Shadow", "Emitter", "Spray",
                "Steam", ".nif" };
            return std::ranges::none_of(others, [&](std::string_view other) { return contains(name, other); });
        }

        /// A bone that a mod hangs on every skeleton holds a sheath, a pack or a ring, or only guides an animation.
        bool isAddedByMod(const osg::Node& node)
        {
            return SceneUtil::hasUserDescription(&node, "CustomBone")
                || (node.getNumParents() != 0 && isAddedByMod(*node.getParent(0)));
        }

        float getGirth(std::string_view bone, float length, float size)
        {
            for (const auto& [name, girth] : sGirths)
                if (isBiped(bone) && Misc::StringUtils::ciEndsWith(bone, name))
                    return girth * size;
            return std::clamp(0.3f * length, 3.f, 15.f);
        }
    }

    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes)
    {
        const bool biped = std::ranges::any_of(nodes, [](const auto& node) { return isBiped(node.first); });
        std::map<const osg::Node*, Joint> joints;
        for (const auto& [name, node] : nodes)
            if (isJoint(name, biped) && !isAddedByMod(*node))
                joints.emplace(
                    node, Joint{ name, osg::computeLocalToWorld(node->getParentalNodePaths()[0]).getTrans() });

        const auto getParent = [&](const osg::Node* node) {
            return node->getNumParents() == 0 ? joints.end() : joints.find(node->getParent(0));
        };

        float size = 1.f;
        for (const auto& [node, joint] : joints)
            if (const auto thigh = getParent(node);
                Misc::StringUtils::ciEqual(joint.mName, "Bip01 L Calf") && thigh != joints.end())
                size = (joint.mPosition - thigh->second.mPosition).length() / sThighLength;

        std::vector<MWMechanics::BodyPart> parts;
        std::set<const osg::Node*> inner;
        for (const auto& [node, joint] : joints)
        {
            const auto parent = getParent(node);
            if (parent == joints.end())
                continue;
            const auto& [bone, start] = parent->second;
            parts.push_back({ std::string(bone), start, joint.mPosition,
                getGirth(bone, (joint.mPosition - start).length(), size) });
            inner.insert(parent->first);
        }
        // The end of a limb goes on a little: a head, a hand, a claw.
        for (const auto& [node, joint] : joints)
        {
            const auto parent = getParent(node);
            if (parent == joints.end() || inner.contains(node))
                continue;
            osg::Vec3f onwards = joint.mPosition - parent->second.mPosition;
            const float girth = getGirth(joint.mName, onwards.normalize(), size);
            parts.push_back({ std::string(joint.mName), joint.mPosition, joint.mPosition + onwards * girth, girth });
        }
        return parts;
    }
}
