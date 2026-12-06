#include "material.hpp"

#include <osg/BlendFunc>
#include <osg/Capability>
#include <osg/ColorMask>
#include <osg/Depth>
#include <osg/Fog>
#include <osg/Texture2D>

#include <components/resource/scenemanager.hpp>
#include <components/sceneutil/depth.hpp>
#include <components/sceneutil/texmat.hpp>
#include <components/sceneutil/util.hpp>
#include <components/shader/shadermanager.hpp>
#include <components/stereo/stereomanager.hpp>

#include <mutex>

namespace
{
    class BlendmapTexMat
    {
    public:
        static const osg::ref_ptr<osg::Uniform>& value(const int blendmapScale)
        {
            static BlendmapTexMat instance;
            return instance.get(static_cast<float>(blendmapScale));
        }

        const osg::ref_ptr<osg::Uniform>& get(const float blendmapScale)
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            auto texMat = mTexMatMap.find(blendmapScale);
            if (texMat == mTexMatMap.end())
            {
                osg::Matrixf matrix;
                float scale = (blendmapScale / (blendmapScale + 1.f));
                matrix.preMultTranslate(osg::Vec3f(0.5f, 0.5f, 0.f));
                matrix.preMultScale(osg::Vec3f(scale, scale, 1.f));
                matrix.preMultTranslate(osg::Vec3f(-0.5f, -0.5f, 0.f));
                // We need to nudge the blendmap to look like vanilla.
                // This causes visible seams unless the blendmap's resolution is doubled, but Vanilla also doubles the
                // blendmap, apparently.
                matrix.preMultTranslate(osg::Vec3f(1.0f / blendmapScale / 4.0f, -1.0f / blendmapScale / 4.0f, 0.f));

                texMat = mTexMatMap.emplace(blendmapScale, SceneUtil::createTexMatUniform(1, matrix)).first;
            }
            return texMat->second;
        }

    private:
        std::mutex mMutex;
        std::map<float, osg::ref_ptr<osg::Uniform>> mTexMatMap;
    };

    class LayerTexMat
    {
    public:
        static const osg::ref_ptr<osg::Uniform>& value(const float layerTileSize)
        {
            static LayerTexMat instance;
            return instance.get(layerTileSize);
        }

        const osg::ref_ptr<osg::Uniform>& get(const float layerTileSize)
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            auto texMat = mTexMatMap.find(layerTileSize);
            if (texMat == mTexMatMap.end())
            {
                texMat = mTexMatMap
                             .insert(std::make_pair(layerTileSize,
                                 SceneUtil::createTexMatUniform(
                                     0, osg::Matrix::scale(osg::Vec3f(layerTileSize, layerTileSize, 1.f)))))
                             .first;
            }
            return texMat->second;
        }

    private:
        std::mutex mMutex;
        std::map<float, osg::ref_ptr<osg::Uniform>> mTexMatMap;
    };

    class EqualDepth
    {
    public:
        static const osg::ref_ptr<osg::Depth>& value()
        {
            static EqualDepth instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::Depth> mValue;

        EqualDepth()
            : mValue(new SceneUtil::AutoDepth)
        {
            mValue->setFunction(osg::Depth::EQUAL);
        }
    };

    class LequalDepth
    {
    public:
        static const osg::ref_ptr<osg::Depth>& value()
        {
            static LequalDepth instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::Depth> mValue;

        LequalDepth()
            : mValue(new SceneUtil::AutoDepth(osg::Depth::LEQUAL))
        {
        }
    };

    // local (horizon142): the blended land's pushed-back depth pass (ObjectBlendDepthBin)
    class ObjectBlendDepthPass
    {
    public:
        static const osg::ref_ptr<osg::StateSet>& value()
        {
            static ObjectBlendDepthPass instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::StateSet> mValue;

        ObjectBlendDepthPass()
            : mValue(new osg::StateSet)
        {
            // Projected as terrain.vert does (the scene's projectionMatrix, not OSG's gl_ProjectionMatrix), then
            // each fragment's depth pushed back ObjectBlendDepth in view z, the distance the fade measures
            // (terrain.frag): a push per vertex is exact only at the vertices, and wrong where a triangle crosses
            // the near plane. Plus eight depth steps (a 24-bit or standard float depth step is z * z / (near * 2^24)
            // view units: 20 at 18000 units with near 1; storing a depth and converting it to view z, here and in
            // the fade, each lose about one), so the fade never finds the land less than ObjectBlendDepth over
            // the copied depth: a little short and the land turned grainy and see-through in the distance.
            // With antialiasing the one depth a fragment writes goes to each sample it covers, so the push starts
            // from the farthest sample's depth, not the pixel centre's: depth is linear across a triangle on screen,
            // so no sample lies more than half the pixel's depth slope past the centre. From the centre, where the
            // land faces nearly edge-on (its horizon, small steps) a sample's own land failed the depth test against
            // the pushed depth, and so did everything behind it: the clear colour showed as white dots.
            const std::string vertex = "#version 120\n"
                                       "uniform mat4 projectionMatrix;\n"
                                       "void main()\n"
                                       "{\n"
                                       "    vec4 viewPos = gl_ModelViewMatrix * gl_Vertex;\n"
                                       "    gl_ClipVertex = viewPos;\n"
                                       "    gl_Position = projectionMatrix * viewPos;\n"
                                       "}\n";
            const bool reversed = SceneUtil::AutoDepth::isReversed();
            const std::string fragment = std::string("#version 120\n"
                                                     "uniform float near;\n"
                                                     "uniform float far;\n"
                                                     "void main()\n"
                                                     "{\n"
                                                     "    float depth = ")
                + (reversed ? "1.0 - gl_FragCoord.z" : "gl_FragCoord.z")
                + ";\n"
                  "    depth = min(depth + 0.5 * fwidth(depth), 1.0);\n"
                  "    float viewZ = (near * far) / ((far - near) * depth - far);\n"
                  "    viewZ -= "
                + std::to_string(Terrain::ObjectBlendDepth)
                + " + 8.0 * viewZ * viewZ / (near * 16777216.0);\n"
                  "    depth = far * (1.0 + near / viewZ) / (far - near);\n"
                  "    gl_FragDepth = "
                + (reversed ? "1.0 - depth" : "depth")
                + ";\n"
                  "}\n";
            osg::ref_ptr<osg::Program> program = new osg::Program;
            program->setName("TerrainBlendDepth");
            program->addShader(new osg::Shader(osg::Shader::VERTEX, vertex));
            program->addShader(new osg::Shader(osg::Shader::FRAGMENT, fragment));
            const unsigned int on = osg::StateAttribute::ON;
            mValue->setAttributeAndModes(program, on);
            mValue->setAttributeAndModes(new osg::ColorMask(false, false, false, false), on);
            mValue->setAttributeAndModes(LequalDepth::value(), on);
            mValue->setMode(GL_BLEND, osg::StateAttribute::OFF);
            mValue->setRenderBinDetails(Terrain::ObjectBlendDepthBin, "RenderBin");
            mValue->setNestRenderBins(false);
        }
    };

    class BlendFuncFirst
    {
    public:
        static const osg::ref_ptr<osg::BlendFunc>& value()
        {
            static BlendFuncFirst instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::BlendFunc> mValue;

        BlendFuncFirst()
            : mValue(new osg::BlendFunc(osg::BlendFunc::SRC_ALPHA, osg::BlendFunc::ZERO))
        {
        }
    };

    class BlendFunc
    {
    public:
        static const osg::ref_ptr<osg::BlendFunc>& value()
        {
            static BlendFunc instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::BlendFunc> mValue;

        BlendFunc()
            : mValue(new osg::BlendFunc(osg::BlendFunc::SRC_ALPHA, osg::BlendFunc::ONE))
        {
        }
    };

    // Terrain blending: the first layer blends premultiplied over the objects already drawn (the shader scales its
    // colour by its layer weight and by how far the land covers what is under it); the later layers add as before.
    class BlendFuncOver
    {
    public:
        static const osg::ref_ptr<osg::BlendFunc>& value()
        {
            static BlendFuncOver instance;
            return instance.mValue;
        }

    private:
        osg::ref_ptr<osg::BlendFunc> mValue;

        BlendFuncOver()
            : mValue(new osg::BlendFunc(osg::BlendFunc::ONE, osg::BlendFunc::ONE_MINUS_SRC_ALPHA))
        {
        }
    };

    class UniformCollection
    {
    public:
        static const UniformCollection& value()
        {
            static UniformCollection instance;
            return instance;
        }

        osg::ref_ptr<osg::Uniform> mDiffuseMap;
        osg::ref_ptr<osg::Uniform> mBlendMap;
        osg::ref_ptr<osg::Uniform> mNormalMap;
        osg::ref_ptr<osg::Uniform> mColorMode;
        osg::ref_ptr<osg::Uniform> mFirstLayer;
        osg::ref_ptr<osg::Uniform> mLaterLayer;

        UniformCollection()
            : mDiffuseMap(new osg::Uniform("diffuseMap", 0))
            , mBlendMap(new osg::Uniform("blendMap", 1))
            , mNormalMap(new osg::Uniform("normalMap", 2))
            , mColorMode(new osg::Uniform("colorMode", 2))
            , mFirstLayer(new osg::Uniform("terrainFirstLayer", true))
            , mLaterLayer(new osg::Uniform("terrainFirstLayer", false))
        {
        }
    };
}

namespace Terrain
{
    std::vector<osg::ref_ptr<osg::StateSet>> createPasses(Resource::SceneManager* sceneManager,
        const std::vector<TextureLayer>& layers, const std::vector<osg::ref_ptr<osg::Texture2D>>& blendmaps,
        int blendmapScale, float layerTileSize, bool isComposite, bool esm4terrain, bool objectBlend)
    {
        auto& shaderManager = sceneManager->getShaderManager();
        std::vector<osg::ref_ptr<osg::StateSet>> passes;

        unsigned int blendmapIndex = 0;
        for (std::vector<TextureLayer>::const_iterator it = layers.begin(); it != layers.end(); ++it)
        {
            bool firstLayer = (it == layers.begin());

            osg::ref_ptr<osg::StateSet> stateset(new osg::StateSet);

            if (!blendmaps.empty() || objectBlend)
            {
                stateset->setMode(GL_BLEND, osg::StateAttribute::ON);
                // This pass needs normals-buffer blending.
                stateset->setAttribute(new osg::Enablei(GL_BLEND, 1));
                if (objectBlend)
                {
                    // In the stage's own bins, after the depth copy in RenderBin_TerrainDepth; nested in an ancestor's
                    // bin they would draw before it
                    stateset->setRenderBinDetails(firstLayer ? ObjectBlendFirstBin : ObjectBlendLayerBin, "RenderBin");
                    stateset->setNestRenderBins(false);
                }
                else
                    stateset->setRenderBinDetails(firstLayer ? 0 : 1, "RenderBin");
                if (!firstLayer)
                {
                    stateset->setAttributeAndModes(BlendFunc::value(), osg::StateAttribute::ON);
                    stateset->setAttributeAndModes(EqualDepth::value(), osg::StateAttribute::ON);
                }
                else
                {
                    stateset->setAttributeAndModes(
                        objectBlend ? BlendFuncOver::value() : BlendFuncFirst::value(), osg::StateAttribute::ON);
                    stateset->setAttributeAndModes(LequalDepth::value(), osg::StateAttribute::ON);
                }
            }
            if (objectBlend)
            {
                stateset->addUniform(
                    firstLayer ? UniformCollection::value().mFirstLayer : UniformCollection::value().mLaterLayer);
                stateset->addUniform(new osg::Uniform("opaqueDepthTex",
                    shaderManager.reserveGlobalTextureUnits(Shader::ShaderManager::Slot::OpaqueDepthTexture)));
            }

            stateset->setTextureAttribute(0, it->mDiffuseMap);
            stateset->addUniform(UniformCollection::value().mDiffuseMap);

            if (layerTileSize != 1.f)
                stateset->addUniform(LayerTexMat::value(layerTileSize));

            if (!blendmaps.empty())
            {
                osg::ref_ptr<osg::Texture2D> blendmap = blendmaps.at(blendmapIndex++);

                stateset->setTextureAttribute(1, blendmap.get());
                if (!esm4terrain)
                    stateset->addUniform(BlendmapTexMat::value(blendmapScale));
                stateset->addUniform(UniformCollection::value().mBlendMap);
            }
            if (isComposite)
            {
                stateset->setAttributeAndModes(
                    shaderManager.getProgram("terrain_composite", { { "blendMap", !blendmaps.empty() ? "1" : "0" } }));
            }
            else
            {
                bool parallax = it->mNormalMap && it->mParallax;
                bool reconstructNormalZ = false;

                if (it->mNormalMap)
                {
                    stateset->setTextureAttribute(2, it->mNormalMap);
                    stateset->addUniform(UniformCollection::value().mNormalMap);

                    // Special handling for red-green normal maps (e.g. BC5 or R8G8).
                    const osg::Image* image = it->mNormalMap->getImage(0);
                    if (image)
                    {
                        switch (SceneUtil::computeUnsizedPixelFormat(image->getPixelFormat()))
                        {
                            case GL_RG:
                            case GL_RG_INTEGER:
                            {
                                reconstructNormalZ = true;
                                parallax = false;
                            }
                        }
                    }
                }

                Shader::ShaderManager::DefineMap defineMap;
                defineMap["normalMap"] = (it->mNormalMap) ? "1" : "0";
                defineMap["blendMap"] = (!blendmaps.empty()) ? "1" : "0";
                defineMap["specularMap"] = it->mSpecular ? "1" : "0";
                defineMap["parallax"] = parallax ? "1" : "0";
                defineMap["reconstructNormalZ"] = reconstructNormalZ ? "1" : "0";
                defineMap["objectBlend"] = objectBlend ? "1" : "0";
                Stereo::shaderStereoDefines(defineMap);

                stateset->setAttributeAndModes(shaderManager.getProgram("terrain", defineMap));
                stateset->addUniform(UniformCollection::value().mColorMode);
            }

            passes.push_back(stateset);
        }
        if (objectBlend)
            passes.insert(passes.begin(), ObjectBlendDepthPass::value());
        return passes;
    }

}
