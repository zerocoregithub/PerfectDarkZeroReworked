#pragma once
#include <cstdint>
bool PDZ_LocktopusInputActive();
void PDZ_ResetLocktopusIfInactive(uint8_t* base,uint32_t puzzle);
void PDZ_ApplyLocktopusMouse(uint8_t* base,uint32_t puzzle,double& x,double& y,double seconds);
double PDZ_ClassicTargetScale(uint8_t* base,uint32_t player,uint32_t input,double seconds,unsigned axis);
double PDZ_ClassicNpcHealthLoss(uint8_t* base,uint32_t character,double original);
void PDZ_AdjustWeaponSpread(uint8_t* base, uint32_t player, uint32_t definition, double& spread);
