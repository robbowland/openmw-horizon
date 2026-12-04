#include "facemorphs.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

#include <components/misc/strings/lower.hpp>
#include <components/nifosg/controller.hpp>
#include <components/sceneutil/controller.hpp>
#include <components/sceneutil/textkeymap.hpp>

namespace MWRender
{
    namespace
    {
        struct Range
        {
            float mStart;
            float mStop;
            std::size_t mRole;
        };

        // each morph target takes the role of the text-key range it moves most in (the mean of its keyed weight there):
        // some heads' mouths peak just past `talk: stop`, and one head's eyelids flick open for an instant in its talk
        class BindVisitor : public SceneUtil::ControllerVisitor
        {
        public:
            BindVisitor(std::shared_ptr<const std::vector<float>> weights, const std::vector<Range>& ranges)
                : mWeights(std::move(weights))
                , mRanges(ranges)
            {
            }

            void visit(osg::Node&, SceneUtil::Controller& ctrl) override
            {
                auto* morpher = dynamic_cast<NifOsg::GeomMorpherController*>(&ctrl);
                if (morpher == nullptr)
                    return;
                std::vector<std::optional<std::size_t>> channels;
                std::vector<float> most;
                for (const Range& range : mRanges)
                {
                    const std::vector<float> means = morpher->getMeanWeights(range.mStart, range.mStop);
                    channels.resize(means.size());
                    most.resize(means.size(), 0.f);
                    for (std::size_t i = 0; i < means.size(); ++i)
                    {
                        if (means[i] > most[i])
                        {
                            most[i] = means[i];
                            channels[i] = range.mRole;
                        }
                    }
                }
                morpher->setAddedWeights(mWeights, std::move(channels));
            }

        private:
            std::shared_ptr<const std::vector<float>> mWeights;
            const std::vector<Range>& mRanges;
        };
    }

    void FaceMorphs::set(std::string_view role, float weight, float seconds)
    {
        Role& entry = mRoles[findRole(Misc::StringUtils::lowerCase(role))];
        entry.mTarget = std::clamp(weight, 0.f, 1.f);
        entry.mSeconds = std::max(seconds, 0.f);
    }

    void FaceMorphs::update(float dt)
    {
        for (std::size_t i = 0; i < mRoles.size(); ++i)
        {
            // eased toward the target, about `seconds` to get there (as animation.setBoneTurn); snapped once close,
            // so the head stops reshaping
            const Role& role = mRoles[i];
            float& weight = (*mWeights)[i];
            weight += (role.mTarget - weight) * (1.f - std::exp(-dt / std::max(role.mSeconds / 3.f, 1e-3f)));
            if (std::abs(role.mTarget - weight) < 1e-3f)
                weight = role.mTarget;
        }
    }

    void FaceMorphs::bind(osg::Node& head, const SceneUtil::TextKeyMap& keys)
    {
        std::vector<Range> ranges;
        for (const std::string& group : keys.getGroups())
        {
            const auto find = [&](const std::string& text) {
                return std::find_if(keys.begin(), keys.end(), [&](const auto& key) { return key.second == text; });
            };
            const auto start = find(group + ": start");
            const auto stop = find(group + ": stop");
            if (start != keys.end() && stop != keys.end())
                ranges.push_back({ start->first, stop->first, findRole(group) });
        }
        BindVisitor visitor(mWeights, ranges);
        head.accept(visitor);
    }

    std::size_t FaceMorphs::findRole(std::string_view name)
    {
        const auto found
            = std::find_if(mRoles.begin(), mRoles.end(), [&](const Role& role) { return role.mName == name; });
        if (found != mRoles.end())
            return static_cast<std::size_t>(found - mRoles.begin());
        mRoles.push_back({ std::string(name) });
        mWeights->push_back(0.f);
        return mRoles.size() - 1;
    }
}
