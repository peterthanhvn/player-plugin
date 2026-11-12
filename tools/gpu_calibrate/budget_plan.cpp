#include "budget_plan.h"

namespace gvb {

Spot pickSpot(const std::vector<Monitor> &monitors, unsigned luidLow, int luidHigh, Placement p) {
    for (const Monitor &m : monitors) {
        const bool own = m.luidLow == luidLow && m.luidHigh == luidHigh;
        if (own == (p == Placement::Own)) {
            Spot s;
            s.found = true;
            s.x = m.x;
            s.y = m.y;
            return s;
        }
    }
    return Spot{};
}

}  // namespace gvb
