#ifndef OPENMW_MWRENDER_PAGEDREF_H
#define OPENMW_MWRENDER_PAGEDREF_H

#include <tuple>

#include <components/esm/exteriorcelllocation.hpp>
#include <components/esm3/refnum.hpp>

namespace MWRender
{
    /// local (horizon140, from OpenMWSE 771d103dbc): one paged exterior reference, by its number and its cell. A
    /// plugin can reuse a reference number in two exterior cells (17 in this pack: TR_Mainland, BoV, a Banners of the
    /// Imperial Forts patch); keyed by the number alone, a paging chunk holding both cells drew only one of them.
    struct PagedRefKey
    {
        ESM::RefNum mRefNum;
        ESM::ExteriorCellLocation mCell;

        friend bool operator==(const PagedRefKey&, const PagedRefKey&) = default;
        friend bool operator<(const PagedRefKey& lhs, const PagedRefKey& rhs)
        {
            return std::tie(lhs.mRefNum, lhs.mCell) < std::tie(rhs.mRefNum, rhs.mCell);
        }
    };
}

#endif
