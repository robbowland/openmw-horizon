#include "scriptsettings.hpp"

#include <map>
#include <sol/sol.hpp>

#include <components/debug/debuglog.hpp>
#include <components/lua/luastate.hpp>

#include "adapter.hpp"
#include "element.hpp"
#include "registerscriptsettings.hpp"

namespace LuaUi
{
    namespace
    {
        std::vector<sol::table> allPages;
        ScriptSettingsPage parse(const sol::table& options)
        {
            auto name = options.get_or("name", std::string());
            auto searchHints = options.get_or("searchHints", std::string());
            auto element = options.get_or<std::shared_ptr<LuaUi::Element>>("element", nullptr);
            if (name.empty())
                Log(Debug::Warning) << "A script settings page has an empty name";
            return { std::move(name), std::move(searchHints), std::move(element) };
        }
    }

    size_t scriptSettingsPageCount()
    {
        return allPages.size();
    }

    ScriptSettingsPage scriptSettingsPageAt(size_t index)
    {
        return parse(allPages[index]);
    }

    void registerSettingsPage(const sol::table& options)
    {
        allPages.push_back(options);
    }

    void removeSettingsPage(const sol::table& options)
    {
        std::erase_if(allPages, [options](const sol::table& it) { return it == options; });
    }

    void clearSettings()
    {
        allPages.clear();
    }

    void ensureScriptSettingsPage(size_t index)
    {
        if (index >= allPages.size())
            return;

        sol::table options = allPages[index];
        auto element = options.get_or<std::shared_ptr<Element>>("element", nullptr);
        if (!element)
        {
            // A page can be built when it is first shown: its options' render function sets its layout. The settings
            // menu builds every mod's groups this way, rather than all of them whenever the game starts or loads.
            sol::object render = options["render"];
            if (render.is<sol::function>())
            {
                try
                {
                    LuaUtil::call(render.as<sol::protected_function>());
                }
                catch (const std::exception& e)
                {
                    Log(Debug::Error) << "Failed to render a script settings page: " << e.what();
                    return;
                }
            }
            sol::object layoutObject = options["layout"];
            if (!layoutObject.is<sol::table>())
                return;
            auto layout = layoutObject.as<sol::table>();
            element = Element::make(std::move(layout), true, std::nullopt);
            element->create();
            options["element"] = std::move(element);
        }
    }

    void attachPageAt(size_t index, LuaAdapter* adapter)
    {
        adapter->detach();
        if (index < allPages.size())
        {
            ensureScriptSettingsPage(index);
            ScriptSettingsPage page = parse(allPages[index]);
            if (page.mElement.get())
                adapter->attach(page.mElement);
        }
    }
}
