/* SPDX-License-Identifier: MIT
 * Beacon: the one GLU call GLTeapot uses, for a cross build without GLU. */
#ifndef BEACON_GLU_SHIM_H
#define BEACON_GLU_SHIM_H
#include <GL/gl.h>
#include <math.h>
static inline void gluPerspective(GLdouble fovy, GLdouble aspect, GLdouble zNear, GLdouble zFar)
{
	GLdouble ymax = zNear * tan(fovy * M_PI / 360.0);
	glFrustum(-ymax * aspect, ymax * aspect, -ymax, ymax, zNear, zFar);
}
#endif
