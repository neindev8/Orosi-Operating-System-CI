#include "ci.h"

/*
 * @implemented
 */
double	CDECL	_CIsin(void)
{
	FPU_DOUBLE(x);
	CI_RETURN(sin(x));
}
