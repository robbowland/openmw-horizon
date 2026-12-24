#include "bodyflesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <string_view>
#include <vector>

#include <osg/Geometry>
#include <osg/MatrixTransform>
#include <osg/NodeVisitor>

#include <components/misc/strings/algorithm.hpp>
#include <components/nifosg/nifloader.hpp>
#include <components/sceneutil/morphgeometry.hpp>
#include <components/sceneutil/riggeometry.hpp>
#include <components/sceneutil/visitor.hpp>

#include "footikcontroller.hpp"

namespace MWRender
{
    namespace
    {
        using Points = std::vector<osg::Vec3f>;

        constexpr float sHeld = 0.3f; // of a vertex, by a bone, to be its flesh
        constexpr std::size_t sFewest = 8; // vertices that make flesh
        constexpr float sBare = 3.f; // round a bone without any between two that have some
        constexpr int sDirections = 8; // across a bone, to measure in

        void append(Points& to, const Points& points, const osg::Matrix& matrix)
        {
            for (const osg::Vec3f& point : points)
                to.push_back(point * matrix);
        }

        /// The vertices that each bone carries, in its own space.
        class MeshFinder : public osg::NodeVisitor
        {
        public:
            explicit MeshFinder(const SceneUtil::NodeMap& bones)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , mBones(bones)
            {
            }

            void apply(osg::MatrixTransform& node) override
            {
                if (!Misc::StringUtils::ciEqual(node.getName(), "Weapon Bone")
                    && !Misc::StringUtils::ciEqual(node.getName(), "Shield Bone"))
                    traverse(node);
            }

            void apply(osg::Drawable& drawable) override
            {
                const osg::NodePath& path = getNodePath();
                // The boxes a skeleton was modelled with go by that name.
                if (Misc::StringUtils::ciStartsWith(drawable.getName(), "Tri Bip")
                    || std::ranges::any_of(path, [](const osg::Node* node) {
                           return node->getNodeMask() == NifOsg::Loader::getHiddenNodeMask();
                       }))
                    return;
                if (const auto* rig = dynamic_cast<const SceneUtil::RigGeometry*>(&drawable))
                {
                    for (const auto& [name, points] : rig->getVerticesByBone(sHeld))
                        if (const auto bone = mBones.find(std::string(name)); bone != mBones.end())
                            append(mFound[bone->second.get()], points, osg::Matrix());
                    return;
                }
                const osg::Geometry* geometry = drawable.asGeometry();
                osg::ref_ptr<const osg::Geometry> source;
                if (const auto* morph = dynamic_cast<const SceneUtil::MorphGeometry*>(&drawable))
                {
                    source = morph->getSourceGeometry();
                    geometry = source.get();
                }
                const auto carrier = std::find_if(path.rbegin(), path.rend(), [](osg::Node* node) {
                    return node->asTransform() != nullptr && node->asTransform()->asMatrixTransform() != nullptr;
                });
                const auto* vertices
                    = geometry ? dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray()) : nullptr;
                if (carrier != path.rend() && vertices != nullptr)
                    append(mFound[*carrier], vertices->asVector(), osg::Matrix());
            }

            std::map<const osg::Node*, Points> mFound;

        private:
            const SceneUtil::NodeMap& mBones;
        };

        /// What each joint carries, itself or by a bone that hangs from it and is no joint, like a finger.
        std::vector<Points> findFlesh(
            osg::Node& model, const SceneUtil::NodeMap& bones, std::span<const BodyJoint> joints)
        {
            MeshFinder meshes(bones);
            model.accept(meshes);
            std::map<const osg::Node*, std::size_t> indices;
            for (std::size_t i = 0; i < joints.size(); ++i)
                indices.emplace(joints[i].mNode, i);

            std::vector<Points> flesh(joints.size());
            for (const auto& [node, points] : meshes.mFound)
                for (const osg::Node* above = node; above != nullptr;
                    above = above->getNumParents() > 0 ? above->getParent(0) : nullptr)
                    if (const auto joint = indices.find(above); joint != indices.end())
                    {
                        append(flesh[joint->second], points, FootIkController::modelMatrix(node, above));
                        break;
                    }
            return flesh;
        }

        /// The place in a direction that this part of the points don't reach.
        float getReach(std::span<const osg::Vec3f> points, const osg::Vec3f& direction, float part)
        {
            std::vector<float> places;
            for (const osg::Vec3f& point : points)
                places.push_back(point * direction);
            const auto place = places.begin() + std::lround(part * (places.size() - 1));
            std::ranges::nth_element(places, place);
            return *place;
        }

        /// Half the width across the bone, where it is thinnest: a crest or a fin doesn't bear it.
        float getGirth(std::span<const osg::Vec3f> points, const osg::Vec3f& bone)
        {
            osg::Vec3f side = bone ^ (std::abs(bone.z()) < 0.9f ? osg::Vec3f(0, 0, 1) : osg::Vec3f(0, 1, 0));
            side.normalize();
            const osg::Vec3f other = bone ^ side;
            float girth = std::numeric_limits<float>::max();
            for (int i = 0; i < sDirections; ++i)
            {
                const float angle = std::numbers::pi_v<float> * i / sDirections;
                const osg::Vec3f direction = side * std::cos(angle) + other * std::sin(angle);
                girth
                    = std::min(girth, (getReach(points, direction, 0.95f) - getReach(points, direction, 0.05f)) / 2.f);
            }
            return std::max(girth, 1.f);
        }

        /// @param onwards the directions of the joints that follow
        Flesh measure(std::span<const osg::Vec3f> points, std::span<const osg::Vec3f> onwards)
        {
            if (points.size() < sFewest)
                return { sBare, std::nullopt };
            osg::Vec3f way;
            for (const osg::Vec3f& point : points)
                way += point;
            way.normalize();

            const bool isEnd = onwards.empty();
            Flesh flesh{ getGirth(points, isEnd ? way : osg::Vec3f(1, 0, 0)), std::nullopt }; // bones lie along x
            const float reach = getReach(points, way, 0.95f) - flesh.mGirth;
            const bool isBeside
                = std::ranges::none_of(onwards, [&](const osg::Vec3f& next) { return next * way > 0.5f; });
            if (reach > (isEnd ? 2.f : flesh.mGirth) && isBeside)
                flesh.mTip = way * reach;
            return flesh;
        }
    }

    BodyFlesh measureFlesh(const osg::Node& model)
    {
        osg::Node& visited = const_cast<osg::Node&>(model); // visitors take no other; these only read
        SceneUtil::NodeMap bones;
        SceneUtil::NodeMapVisitor findBones(bones);
        visited.accept(findBones);
        const std::vector<BodyJoint> joints
            = findBodyJoints(std::vector<std::pair<std::string_view, const osg::Node*>>(bones.begin(), bones.end()));
        std::vector<Points> points = findFlesh(visited, bones, joints);

        BodyFlesh flesh;
        std::vector<std::vector<osg::Vec3f>> onwards(joints.size());
        for (std::size_t i = joints.size(); i-- > 0;) // from the ends of the limbs inwards
        {
            const std::optional<std::size_t> parent = joints[i].mParent;
            const osg::Matrix toParent
                = parent ? FootIkController::modelMatrix(joints[i].mNode, joints[*parent].mNode) : osg::Matrix();
            if (onwards[i].empty() && points[i].size() < sFewest)
            {
                if (parent)
                    append(points[*parent], points[i], toParent);
                continue; // no joint of its body
            }
            flesh.emplace(joints[i].mName, measure(points[i], onwards[i]));
            if (parent)
            {
                osg::Vec3f way = toParent.getTrans();
                way.normalize();
                onwards[*parent].push_back(way);
            }
        }
        return flesh;
    }
}
