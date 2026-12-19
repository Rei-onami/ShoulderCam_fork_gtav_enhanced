#include "stdafx.h"

namespace Utility {
void Math::smoothStep( const float start, const float end, float amount, float & result ) {
    amount = ( amount > 1.0f ) ? 1.0f : ( ( amount < 0.0f ) ? 0.0f : amount );
    amount = ( amount * amount ) * ( 3.0f - ( 2.0f * amount ) );
    result = start + ( ( end - start ) * amount );
}
}
