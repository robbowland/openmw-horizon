#include "distantlights.hpp"

#include <algorithm>
#include <map>
#include <mutex>

#include <osg/BlendFunc>
#include <osg/Depth>
#include <osg/Geometry>
#include <osg/PointSprite>
#include <osg/Program>
#include <osg/Shader>

#include <components/settings/values.hpp>

#include "vismask.hpp"
#include "windowlights.hpp"

namespace MWRender
{
    namespace
    {
        // A soft dot a few pixels across, sized by its world size and distance; lit from dusk to dawn, a window until
        // its bedtime. gl_FragData[1] (normals, where bound) is left as it is: zero, blended in additively.
        constexpr const char* sVertexShader = R"GLSL(
#version 120
uniform float distantLightsHour;
uniform float distantLightsStrength;
varying vec4 passColour;
void main()
{
    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;
    gl_Position = gl_ProjectionMatrix * viewPos;
    float hour = distantLightsHour;
    float dark = hour < 12.0 ? 1.0 - smoothstep(5.0, 6.5, hour) : smoothstep(19.0, 20.5, hour);
    float night = hour < 12.0 ? hour + 24.0 : hour;
    float lit = (night < gl_MultiTexCoord0.y || night >= gl_MultiTexCoord0.z) ? 1.0 : 0.0;
    float pixels = gl_MultiTexCoord0.x * gl_ProjectionMatrix[1][1] * 600.0 / max(-viewPos.z, 1.0);
    gl_PointSize = clamp(pixels, 2.0, 10.0);
    // smaller than two pixels: dimmer, not gone
    passColour = vec4(gl_Color.rgb * distantLightsStrength, dark * lit * clamp(pixels / 2.0, 0.25, 1.0));
}
)GLSL";

        constexpr const char* sFragmentShader = R"GLSL(
#version 120
varying vec4 passColour;
void main()
{
    vec2 offset = gl_PointCoord * 2.0 - 1.0;
    float r2 = dot(offset, offset);
    if (r2 > 1.0 || passColour.a <= 0.0)
        discard;
    gl_FragData[0] = vec4(passColour.rgb * passColour.a * exp(-3.0 * r2), 0.0);
    gl_FragData[1] = vec4(0.0);
}
)GLSL";

        constexpr float sLampSizeShare = 0.15f;
        constexpr float sLampMinSize = 30.f;
        constexpr float sLampMaxSize = 120.f;
        constexpr float sWindowMinSize = 60.f;
        constexpr float sWindowMaxSize = 300.f;
        // the glow a little outside the glass, away from the object's centre (in front of the wall it sits in)
        constexpr float sWindowOutside = 12.f;

        osg::ref_ptr<osg::Uniform> sHour = new osg::Uniform("distantLightsHour", 12.f);

        osg::ref_ptr<osg::StateSet> createStateSet()
        {
            osg::ref_ptr<osg::StateSet> stateset = new osg::StateSet;
            osg::ref_ptr<osg::Program> program = new osg::Program;
            program->addShader(new osg::Shader(osg::Shader::VERTEX, sVertexShader));
            program->addShader(new osg::Shader(osg::Shader::FRAGMENT, sFragmentShader));
            stateset->setAttributeAndModes(program, osg::StateAttribute::ON | osg::StateAttribute::PROTECTED);
            stateset->addUniform(sHour);
            stateset->addUniform(new osg::Uniform("distantLightsStrength", Settings::shaders().mDistantLights.get()));
            stateset->setAttributeAndModes(new osg::BlendFunc(GL_ONE, GL_ONE), osg::StateAttribute::ON);
            stateset->setAttributeAndModes(new osg::Depth(osg::Depth::LEQUAL, 0.0, 1.0, false), osg::StateAttribute::ON);
            stateset->setTextureAttributeAndModes(0, new osg::PointSprite, osg::StateAttribute::ON);
            stateset->setMode(GL_VERTEX_PROGRAM_POINT_SIZE, osg::StateAttribute::ON);
            stateset->setMode(GL_LIGHTING, osg::StateAttribute::OFF);
            stateset->setRenderingHint(osg::StateSet::TRANSPARENT_BIN);
            return stateset;
        }

        std::mutex sWindowCacheMutex;
        std::map<VFS::Path::Normalized, std::vector<DistantLights::Point>> sWindowCache;
    }

    bool DistantLights::enabled()
    {
        return Settings::shaders().mDistantLights > 0.f;
    }

    std::vector<DistantLights::Point> DistantLights::windowPoints(
        const VFS::Path::Normalized& model, const osg::Node& objectTemplate)
    {
        std::lock_guard lock(sWindowCacheMutex);
        if (auto found = sWindowCache.find(model); found != sWindowCache.end())
            return found->second;
        std::vector<Point> points;
        // the visitors only read the template
        const WindowLights::NightPanes panes = WindowLights::findNightPanes(const_cast<osg::Node&>(objectTemplate));
        if (panes.mObject.valid())
        {
            const osg::Vec3f centre = panes.mObject.center();
            for (const osg::BoundingBox& group : panes.mGroups)
            {
                osg::Vec3f outward = group.center() - centre;
                outward.z() = 0.f;
                if (outward.length2() > 1.f)
                    outward.normalize();
                const osg::Vec3f extent = group._max - group._min;
                Point point;
                point.mPosition = group.center() + outward * sWindowOutside;
                point.mColour = panes.mColour;
                point.mSize
                    = std::clamp(std::max({ extent.x(), extent.y(), extent.z() }), sWindowMinSize, sWindowMaxSize);
                points.push_back(point);
            }
        }
        sWindowCache.emplace(model, points);
        return points;
    }

    osg::ref_ptr<osg::Node> DistantLights::createNode(const std::vector<Point>& points)
    {
        static const osg::ref_ptr<osg::StateSet> stateset = createStateSet();
        osg::ref_ptr<osg::Vec3Array> vertices = new osg::Vec3Array;
        osg::ref_ptr<osg::Vec4Array> colours = new osg::Vec4Array(osg::Array::BIND_PER_VERTEX);
        osg::ref_ptr<osg::Vec3Array> hours = new osg::Vec3Array(osg::Array::BIND_PER_VERTEX);
        for (const Point& point : points)
        {
            vertices->push_back(point.mPosition);
            colours->push_back(osg::Vec4f(point.mColour, 1.f));
            hours->push_back(osg::Vec3f(point.mSize, point.mBedtime, point.mRising));
        }
        osg::ref_ptr<osg::Geometry> geometry = new osg::Geometry;
        geometry->setName("DistantLights");
        geometry->setUseDisplayList(false);
        geometry->setUseVertexBufferObjects(true);
        geometry->setVertexArray(vertices);
        geometry->setColorArray(colours);
        geometry->setTexCoordArray(0, hours);
        geometry->addPrimitiveSet(new osg::DrawArrays(GL_POINTS, 0, static_cast<GLsizei>(vertices->size())));
        geometry->setStateSet(stateset);
        geometry->setDataVariance(osg::Object::STATIC);
        // not in the shadow maps; seen by the main view and the water's reflection
        geometry->setNodeMask(Mask_Effect);
        return geometry;
    }

    void DistantLights::update(float hour)
    {
        sHour->set(hour);
    }
}
