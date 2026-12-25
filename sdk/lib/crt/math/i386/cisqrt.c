#include "ci.h"

/*
 * @implemented
 */
double	CDECL	_CIsqrt(void)
{
	FPU_DOUBLE(x);
	CI_RETURN(sqrt(x));
}
