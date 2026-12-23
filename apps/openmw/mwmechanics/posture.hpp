#ifndef GAME_MWMECHANICS_POSTURE_H
#define GAME_MWMECHANICS_POSTURE_H

namespace MWMechanics
{
    /// How low a person holds the body, from tallest to lowest.
    enum class Posture
    {
        Standing,
        Crouching,
        Ducking,
        Crawling
    };

    /// The height of the collision body as a share of its standing height.
    constexpr float heightRatio(Posture posture)
    {
        switch (posture)
        {
            case Posture::Crouching:
                return 96.f / 130.f;
            case Posture::Ducking:
                return 84.f / 130.f;
            case Posture::Crawling:
                return 60.f / 130.f;
            default:
                return 1.f;
        }
    }
}

#endif
