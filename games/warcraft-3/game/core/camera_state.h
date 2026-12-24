#ifndef CAMERA_STATE_H
#define CAMERA_STATE_H

#include "../g_local.h"
#include "jass/jass.h"

float G_CameraPitchToAuthored(float value);
float G_CameraYawToAuthored(float value, float pitch);
float *G_CameraLocalAngle(vec3_t *local, CAMERAFIELD field);
float *G_CameraPlainField(camerasetup_t *camera, CAMERAFIELD field);
float G_GetCameraStateField(camerasetup_t const *camera, CAMERAFIELD field);
bool G_SetCameraStateField(camerasetup_t *camera, CAMERAFIELD field, float value);
camerasetup_t G_CameraFieldsAt(clientCamera_t const *camera, uint32_t now);
void G_StartCameraClock(clientCamera_t *camera, uint32_t now, uint32_t duration);
void G_StartCameraField(clientCamera_t *camera, CAMERAFIELD field, uint32_t now, uint32_t duration);

#endif
