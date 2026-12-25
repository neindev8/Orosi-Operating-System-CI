#include "ci.h"

#if defined(_MSC_VER) && !defined(__clang__)
#pragma function(tan)
#endif

/*
 * @implemented
 */
double	CDECL	_CItan(void)
{
	FPU_DOUBLE(x);
	CI_RETURN(tan(x));
}
