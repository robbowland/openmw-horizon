#ifndef OPENMW_MWRENDER_DRAWCENSUS_H
#define OPENMW_MWRENDER_DRAWCENSUS_H

namespace osgUtil
{
    class RenderStage;
}

namespace MWRender
{
    /// Diagnostic (OPENMW_DRAW_CENSUS=1): logs how many draw calls the stage and each pass before it (shadow maps,
    /// reflections) make for each kind of object. Call once the stage has been sorted.
    void logDrawCensus(const osgUtil::RenderStage& stage);
}

#endif
