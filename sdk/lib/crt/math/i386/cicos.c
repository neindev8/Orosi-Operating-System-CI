#include "ci.h"

/*
 * @implemented
 */
double	CDECL	_CIcos(void)
{
	FPU_DOUBLE(x);
	CI_RETURN(cos(x));
}
