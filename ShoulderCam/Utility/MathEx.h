#pragma once

namespace Utility {
class Math {
  public:
    // smooth ease between start and end, amount is clamped to 0..1
    static void smoothStep( const float start, const float end, float amount, float & result );
};
}
