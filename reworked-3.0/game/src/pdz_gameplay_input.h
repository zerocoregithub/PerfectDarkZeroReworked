#pragma once
#include <cstdint>
void PDZ_QueueCameraClick(unsigned command);
void PDZ_RouteGameplayInput(uint8_t* base,uint32_t state,uint32_t user,uint32_t result);

double PDZ_WalkRetention(uint8_t* base,uint32_t actor,uint32_t call,double value,double dt,double v,double divisor,double x,double y);

void PDZ_ZoomStep(uint8_t*,uint32_t,double,bool);

bool PDZ_HideFists(uint8_t*,uint32_t);
void PDZ_HideFistItem(uint8_t*,uint32_t,uint32_t,uint32_t);
bool PDZ_WheelZoom(int delta);
